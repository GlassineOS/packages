/* SPDX-License-Identifier: AGPL-3.0-only
 * Shows KOReader's page buffer in SDL's Wayland window through shared memory.
 *
 * SDL 3 draws in a Wayland window through OpenGL only. Without a graphics chip Mesa does
 * that on the processor: 1.7 s of work for each page turn on the Reader (i.MX6SL,
 * 792 MHz), where laying out the page takes 0.05 s. Here the page is copied once, and only
 * the part that changed, which is all that is damaged.
 *
 * SDL keeps the window: its surface, size, focus and input. The page is a subsurface
 * of our own over the whole of it, which takes no input. SDL damages the whole of its surface
 * at each of its frame callbacks, and the next commit of it carries that: ours would, so we
 * don't commit SDL's surface for pages, only when the size changes. Without wl_subcompositor
 * the page goes on SDL's surface, and the compositor often gets the whole window.
 *
 * SDL's surface is then hidden under the page, and a compositor tells a hidden surface nothing
 * of a new fractional scale. The page's surface is told, so the scale is read from it.
 *
 * On e-ink it also says what each commit is (glassine_ink_surface_v1.set_content), for the
 * panel's choice of refresh. That goes before SDL's own commits too, where OpenGL draws.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "glassine-ink-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "wayland-pixels-copy.h"

#define BUFFERS 3

struct rect { int x0, y0, x1, y1; };
struct buffer { struct wl_buffer *wl; uint32_t *px; int busy; struct rect stale; };

static struct wl_display *display;
static struct wl_event_queue *queue;
static struct wl_surface *surface;     /* SDL's */
static struct wl_compositor *compositor;
static struct wl_subcompositor *subcompositor;
static struct wp_viewporter *viewporter;
static struct wl_surface *page;        /* ours, over SDL's; NULL: draw on SDL's */
static struct wl_subsurface *subsurface;
static struct wp_viewport *viewport;
static struct wp_fractional_scale_manager_v1 *scales;
static struct wp_fractional_scale_v1 *fractional;
static uint32_t scale120;              /* the page's, in 120ths; 0: not said */
static struct wl_buffer *backing;      /* white, what SDL's surface holds under the page */
static int sdl_viewport, backing_w, backing_h;
static struct wl_shm *shm;
static struct glassine_ink_manager_v1 *manager;
static struct glassine_ink_surface_v1 *ink;
static int want_hints;
static struct buffer buffers[BUFFERS];
static int width, height, win_width, win_height, last;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	(void)d;
	if (!shm && !__builtin_strcmp(iface, wl_shm_interface.name))
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!compositor && !__builtin_strcmp(iface, wl_compositor_interface.name))
		compositor = wl_registry_bind(r, name, &wl_compositor_interface, version < 4 ? version : 4);
	else if (!subcompositor && !__builtin_strcmp(iface, wl_subcompositor_interface.name))
		subcompositor = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
	else if (!viewporter && !__builtin_strcmp(iface, wp_viewporter_interface.name))
		viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
	else if (!scales && !__builtin_strcmp(iface, wp_fractional_scale_manager_v1_interface.name))
		scales = wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1);
	/* set_content is there since version 4 */
	else if (want_hints && !manager && version >= GLASSINE_INK_SURFACE_V1_SET_CONTENT_SINCE_VERSION
			&& !__builtin_strcmp(iface, glassine_ink_manager_v1_interface.name))
		manager = wl_registry_bind(r, name, &glassine_ink_manager_v1_interface, version < 5 ? version : 5);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener registry_listener = { global, global_remove };

static void release(void *d, struct wl_buffer *b) { (void)b; ((struct buffer *)d)->busy = 0; }
static const struct wl_buffer_listener buffer_listener = { release };

static struct rect join(struct rect a, struct rect b)
{
	if (a.x0 >= a.x1 || a.y0 >= a.y1) return b;
	if (b.x0 >= b.x1 || b.y0 >= b.y1) return a;
	return (struct rect){ a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0,
		a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1 };
}

static void drop_buffers(void)
{
	for (int i = 0; i < BUFFERS; i++) {
		if (buffers[i].wl) wl_buffer_destroy(buffers[i].wl);
		if (buffers[i].px) munmap(buffers[i].px, (size_t)width * height * 4);
		buffers[i] = (struct buffer){ 0 };
	}
}

/* A buffer of w x h XRGB pixels, mapped at *px. */
static struct wl_buffer *shm_buffer(int w, int h, uint32_t **px)
{
	size_t size = (size_t)w * h * 4;
	/* sealable: the panel daemon refuses a buffer it can't seal against shrinking */
	int fd = memfd_create("koreader-page", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (fd < 0) return NULL;
	void *map = ftruncate(fd, size) ? MAP_FAILED : mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) { close(fd); return NULL; }
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	struct wl_buffer *wl = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	*px = map;
	return wl;
}

static int make_buffer(struct buffer *b)
{
	b->wl = shm_buffer(width, height, &b->px);
	if (!b->wl) return 0;
	b->busy = 0;
	b->stale = (struct rect){ 0, 0, width, height };
	wl_buffer_add_listener(b->wl, &buffer_listener, b);
	return 1;
}

static void damage(struct wl_surface *s, int x, int y, int w, int h)
{
	if (wl_proxy_get_version((struct wl_proxy *)s) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
		wl_surface_damage_buffer(s, x, y, w, h);
	else
		wl_surface_damage(s, 0, 0, INT32_MAX, INT32_MAX);
}

static void preferred_scale(void *d, struct wp_fractional_scale_v1 *f, uint32_t scale) { (void)d; (void)f; scale120 = scale; }
static const struct wp_fractional_scale_v1_listener scale_listener = { preferred_scale };

/* The page's surface: over the whole of SDL's, committing on its own, taking no input, so
 * that touch, pen and pointer stay with SDL's. */
static void make_page(void)
{
	if (!compositor || !subcompositor) return;
	page = wl_compositor_create_surface(compositor);
	subsurface = wl_subcompositor_get_subsurface(subcompositor, page, surface);
	wl_subsurface_set_desync(subsurface);
	struct wl_region *none = wl_compositor_create_region(compositor);
	wl_surface_set_input_region(page, none);
	wl_region_destroy(none);
	if (viewporter) viewport = wp_viewporter_get_viewport(viewporter, page);
	/* (without a viewport SDL's scale stays: it counts in whole numbers then) */
	if (viewport && scales) {
		fractional = wp_fractional_scale_manager_v1_get_fractional_scale(scales, page);
		wp_fractional_scale_v1_add_listener(fractional, &scale_listener, NULL);
	}
}

/* The window's scale in 120ths as the page's surface was last told it, 0 if it wasn't. */
int wayland_pixels_scale(void)
{
	if (!display || !fractional) return 0;
	wl_display_dispatch_queue_pending(display, queue);
	return scale120;
}

/* The page's place on the screen for a new size: one pixel of it to one of the output, as
 * SDL's own viewport does it for its surface. */
static void fit_page(void)
{
	struct wl_region *all = wl_compositor_create_region(compositor);
	wl_region_add(all, 0, 0, win_width, win_height);
	wl_surface_set_opaque_region(page, all);
	wl_region_destroy(all);
	if (viewport)
		wp_viewport_set_destination(viewport, win_width, win_height);
	else if (wl_proxy_get_version((struct wl_proxy *)page) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
		wl_surface_set_buffer_scale(page, width / win_width > 1 ? width / win_width : 1);
}

/* SDL's surface has to hold a buffer for the window to be there, and has to be committed for
 * a new size to take effect (its viewport's size, the configure SDL acknowledged). With a
 * viewport of SDL's one white pixel fills any window; else it is as large as the page. */
static void commit_window(void)
{
	int w = sdl_viewport ? 1 : width, h = sdl_viewport ? 1 : height;
	if (!backing || w != backing_w || h != backing_h) {
		uint32_t *px;
		struct wl_buffer *wl = shm_buffer(w, h, &px);
		if (!wl) return;
		__builtin_memset(px, 0xff, (size_t)w * h * 4);
		munmap(px, (size_t)w * h * 4);
		if (backing) wl_buffer_destroy(backing);
		backing = wl;
		backing_w = w;
		backing_h = h;
		wl_surface_attach(surface, backing, 0, 0);
		damage(surface, 0, 0, w, h);
	}
	wl_surface_commit(surface);
}

/* What the next commit of a surface is, as glassine-ink-v1 numbers it: none 0, page 1,
 * motion 2, flash 3, ui 4. At version 4 a flash is a page and ui is not known. The pen's
 * areas are left alone: its default stays. */
static void say(struct wl_surface *on, int content)
{
	if (!manager) return;
	if (glassine_ink_manager_v1_get_version(manager) < GLASSINE_INK_SURFACE_V1_CONTENT_FLASH_SINCE_VERSION) {
		if (content == GLASSINE_INK_SURFACE_V1_CONTENT_FLASH) content = GLASSINE_INK_SURFACE_V1_CONTENT_PAGE;
		if (content == GLASSINE_INK_SURFACE_V1_CONTENT_UI) content = GLASSINE_INK_SURFACE_V1_CONTENT_NONE;
	}
	if (content == GLASSINE_INK_SURFACE_V1_CONTENT_NONE) return;
	/* one for the window, on the surface the pages go to */
	if (!ink) ink = glassine_ink_manager_v1_get_ink_surface(manager, on);
	glassine_ink_surface_v1_set_content(ink, content);
}

/* For SDL's own commits, where OpenGL draws. */
void wayland_pixels_hint(int content)
{
	if (display) say(surface, content);
}

/* Bit 1: pages can be shown through shared memory. Bit 2: commits can be said (only asked for
 * with hints). Once for the window. viewport: SDL has one on its surface. */
int wayland_pixels_open(void *wl_display, void *wl_surface, void *wp_viewport, int hints)
{
	if (!wl_display || !wl_surface || display) return 0;
	display = wl_display;
	surface = wl_surface;
	sdl_viewport = wp_viewport != NULL;
	want_hints = hints;
	/* a queue of its own: SDL reads the same connection */
	queue = wl_display_create_queue(display);
	struct wl_display *wrapped = wl_proxy_create_wrapper(display);
	if (!queue || !wrapped) return 0;
	wl_proxy_set_queue((struct wl_proxy *)wrapped, queue);
	struct wl_registry *registry = wl_display_get_registry(wrapped);
	wl_proxy_wrapper_destroy(wrapped);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip_queue(display, queue);
	wl_registry_destroy(registry);
	return (shm ? 1 : 0) | (manager ? 2 : 0);
}

/* The page, w x h pixels in a window of win_w x win_h (SDL's units), in format (PIXELS_RGBX
 * or PIXELS_GREY); the changed part x y rw rh, and what it is (say). */
int wayland_pixels_show(const uint8_t *pixels, int stride, int w, int h, int win_w, int win_h,
		int x, int y, int rw, int rh, int format, int content)
{
	if (!shm || w <= 0 || h <= 0 || win_w <= 0 || win_h <= 0) return 0;
	if (!page) make_page();
	int resized = w != width || h != height || win_w != win_width || win_h != win_height;
	if (w != width || h != height) {
		drop_buffers();
		width = w;
		height = h;
	}
	if (resized) x = y = 0, rw = w, rh = h;
	struct rect r = { x < 0 ? 0 : x, y < 0 ? 0 : y, x + rw > w ? w : x + rw, y + rh > h ? h : y + rh };
	if (r.x0 >= r.x1 || r.y0 >= r.y1) return 1;
	for (int i = 0; i < BUFFERS; i++) buffers[i].stale = join(buffers[i].stale, r);

	struct buffer *b = NULL;
	wl_display_dispatch_queue_pending(display, queue);
	for (int tries = 0; !b && tries < 20; tries++) {
		for (int i = 0; !b && i < BUFFERS; i++) {
			struct buffer *c = &buffers[(last + 1 + i) % BUFFERS];
			if (!c->busy && (c->wl || make_buffer(c))) b = c;
		}
		if (!b && wl_display_roundtrip_queue(display, queue) < 0) return 0;
		if (!b) usleep(5000);
	}
	if (!b) b = &buffers[(last + 1) % BUFFERS]; /* a torn picture rather than none */
	if (!b->wl) return 0;
	last = b - buffers;

	size_t bytes = format == PIXELS_GREY ? 1 : 4;
	for (int j = b->stale.y0; j < b->stale.y1; j++)
		pixels_copy((uint8_t *)(b->px + (size_t)j * w + b->stale.x0),
			pixels + (size_t)j * stride + (size_t)b->stale.x0 * bytes,
			b->stale.x1 - b->stale.x0, format);
	b->stale = (struct rect){ 0, 0, 0, 0 };
	b->busy = 1;
	struct wl_surface *target = page ? page : surface;
	win_width = win_w;
	win_height = win_h;
	if (resized && page) fit_page();
	wl_surface_attach(target, b->wl, 0, 0);
	damage(target, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
	say(target, content);
	wl_surface_commit(target);
	/* after the page, so that the window never shows a new size without its page */
	if (resized && page) commit_window();
	wl_display_flush(display);
	return 1;
}

void wayland_pixels_close(void)
{
	if (!display) return;
	if (ink) glassine_ink_surface_v1_destroy(ink);
	if (fractional) wp_fractional_scale_v1_destroy(fractional);
	if (viewport) wp_viewport_destroy(viewport);
	if (subsurface) wl_subsurface_destroy(subsurface);
	if (page) wl_surface_destroy(page);
	if (backing) wl_buffer_destroy(backing);
	if (manager) glassine_ink_manager_v1_destroy(manager);
	drop_buffers();
	if (scales) wp_fractional_scale_manager_v1_destroy(scales);
	if (viewporter) wp_viewporter_destroy(viewporter);
	if (subcompositor) wl_subcompositor_destroy(subcompositor);
	if (compositor) wl_compositor_destroy(compositor);
	if (shm) wl_shm_destroy(shm);
	wl_display_flush(display);
	if (queue) wl_event_queue_destroy(queue);
	ink = NULL;
	viewport = NULL;
	fractional = NULL;
	scales = NULL;
	scale120 = 0;
	subsurface = NULL;
	page = NULL;
	backing = NULL;
	manager = NULL;
	viewporter = NULL;
	subcompositor = NULL;
	compositor = NULL;
	shm = NULL;
	queue = NULL;
	width = height = win_width = win_height = 0;
	display = NULL;
}
