/* SPDX-License-Identifier: AGPL-3.0-only
 * Shows KOReader's page buffer in SDL's Wayland window through shared memory.
 *
 * SDL 3 draws in a Wayland window through OpenGL only. Without a graphics chip Mesa does
 * that on the processor: 1.7 s of work for each page turn on the Reader (i.MX6SL,
 * 792 MHz), where laying out the page takes 0.05 s. Here the page is copied once, and only
 * the part that changed, which is all that is damaged here. (SDL 3 damages the whole window at
 * each of its frame callbacks, on this surface: the next commit carries that too.)
 *
 * SDL keeps the window: its size, scale, focus and input. This adds buffers to its surface.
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
#include "wayland-pixels-copy.h"

#define BUFFERS 3

struct rect { int x0, y0, x1, y1; };
struct buffer { struct wl_buffer *wl; uint32_t *px; int busy; struct rect stale; };

static struct wl_display *display;
static struct wl_event_queue *queue;
static struct wl_surface *surface;
static struct wl_shm *shm;
static struct glassine_ink_manager_v1 *manager;
static struct glassine_ink_surface_v1 *ink;
static int want_hints;
static struct buffer buffers[BUFFERS];
static int width, height, last;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	(void)d;
	if (!shm && !__builtin_strcmp(iface, wl_shm_interface.name))
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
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

static int make_buffer(struct buffer *b)
{
	size_t size = (size_t)width * height * 4;
	/* sealable: the panel daemon refuses a buffer it can't seal against shrinking */
	int fd = memfd_create("koreader-page", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (fd < 0) return 0;
	void *px = ftruncate(fd, size) ? MAP_FAILED : mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (px == MAP_FAILED) { close(fd); return 0; }
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	b->wl = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	b->px = px;
	b->busy = 0;
	b->stale = (struct rect){ 0, 0, width, height };
	wl_buffer_add_listener(b->wl, &buffer_listener, b);
	return 1;
}

/* What the next commit of the surface is, as glassine-ink-v1 numbers it: none 0, page 1,
 * motion 2, flash 3, ui 4. At version 4 a flash is a page and ui is not known. */
void wayland_pixels_hint(int content)
{
	if (!ink) return;
	if (glassine_ink_surface_v1_get_version(ink) < GLASSINE_INK_SURFACE_V1_CONTENT_FLASH_SINCE_VERSION) {
		if (content == GLASSINE_INK_SURFACE_V1_CONTENT_FLASH) content = GLASSINE_INK_SURFACE_V1_CONTENT_PAGE;
		if (content == GLASSINE_INK_SURFACE_V1_CONTENT_UI) content = GLASSINE_INK_SURFACE_V1_CONTENT_NONE;
	}
	if (content != GLASSINE_INK_SURFACE_V1_CONTENT_NONE) glassine_ink_surface_v1_set_content(ink, content);
}

/* Bit 1: pages can be shown through shared memory. Bit 2: commits can be said (only asked for
 * with hints). Once for the window. The pen's areas are left alone: its default stays. */
int wayland_pixels_open(void *wl_display, void *wl_surface, int hints)
{
	if (!wl_display || !wl_surface || display) return 0;
	display = wl_display;
	surface = wl_surface;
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
	if (manager) ink = glassine_ink_manager_v1_get_ink_surface(manager, surface);
	return (shm ? 1 : 0) | (ink ? 2 : 0);
}

/* The page, w x h, in format (PIXELS_RGBX or PIXELS_GREY); the changed part x y rw rh, and
 * what it is (wayland_pixels_hint). */
int wayland_pixels_show(const uint8_t *page, int stride, int w, int h, int x, int y, int rw, int rh,
		int format, int content)
{
	if (!shm || w <= 0 || h <= 0) return 0;
	if (w != width || h != height) {
		drop_buffers();
		width = w;
		height = h;
	}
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
			page + (size_t)j * stride + (size_t)b->stale.x0 * bytes,
			b->stale.x1 - b->stale.x0, format);
	b->stale = (struct rect){ 0, 0, 0, 0 };
	b->busy = 1;
	wl_surface_attach(surface, b->wl, 0, 0);
	if (wl_proxy_get_version((struct wl_proxy *)surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
		wl_surface_damage_buffer(surface, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
	else
		wl_surface_damage(surface, 0, 0, INT32_MAX, INT32_MAX);
	wayland_pixels_hint(content);
	wl_surface_commit(surface);
	wl_display_flush(display);
	return 1;
}

void wayland_pixels_close(void)
{
	if (!display) return;
	if (ink) glassine_ink_surface_v1_destroy(ink);
	if (manager) glassine_ink_manager_v1_destroy(manager);
	drop_buffers();
	if (shm) wl_shm_destroy(shm);
	wl_display_flush(display);
	if (queue) wl_event_queue_destroy(queue);
	ink = NULL;
	manager = NULL;
	shm = NULL;
	queue = NULL;
	display = NULL;
}
