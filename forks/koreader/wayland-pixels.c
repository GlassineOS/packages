/* SPDX-License-Identifier: AGPL-3.0-only
 * Shows KOReader's page buffer in SDL's Wayland window through shared memory.
 *
 * SDL 3 draws in a Wayland window through OpenGL only. Without a graphics chip Mesa does
 * that on the processor: 1.7 s of work for each page turn on the Reader (i.MX6SL,
 * 792 MHz), where laying out the page takes 0.05 s. Here the page is copied once, and only
 * the part that changed: the compositor, and the e-ink panel behind it, get that part too.
 *
 * SDL keeps the window: its size, scale, focus and input. This adds buffers to its surface.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#define BUFFERS 3

struct rect { int x0, y0, x1, y1; };
struct buffer { struct wl_buffer *wl; uint32_t *px; int busy; struct rect stale; };

static struct wl_display *display;
static struct wl_event_queue *queue;
static struct wl_surface *surface;
static struct wl_shm *shm;
static struct buffer buffers[BUFFERS];
static int width, height, last;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	(void)d; (void)version;
	if (!shm && !__builtin_strcmp(iface, wl_shm_interface.name))
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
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
	int fd = memfd_create("koreader-page", MFD_CLOEXEC);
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

/* 1: ready. 0: the caller draws the old way. */
int wayland_pixels_open(void *wl_display, void *wl_surface)
{
	if (!wl_display || !wl_surface) return 0;
	display = wl_display;
	surface = wl_surface;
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
	return shm != NULL;
}

/* The page, w x h, as bytes R G B x; the changed part x y rw rh. */
int wayland_pixels_show(const uint8_t *page, int stride, int w, int h, int x, int y, int rw, int rh)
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

	for (int j = b->stale.y0; j < b->stale.y1; j++) {
		const uint8_t *restrict s = page + (size_t)j * stride + (size_t)b->stale.x0 * 4;
		uint8_t *restrict d = (uint8_t *)(b->px + (size_t)j * w + b->stale.x0);
		for (int n = b->stale.x1 - b->stale.x0, i = 0; i < n; i++) {
			uint8_t red = s[4 * i], green = s[4 * i + 1], blue = s[4 * i + 2];
			d[4 * i] = blue; d[4 * i + 1] = green; d[4 * i + 2] = red; d[4 * i + 3] = 0xff;
		}
	}
	b->stale = (struct rect){ 0, 0, 0, 0 };
	b->busy = 1;
	wl_surface_attach(surface, b->wl, 0, 0);
	if (wl_proxy_get_version((struct wl_proxy *)surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
		wl_surface_damage_buffer(surface, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
	else
		wl_surface_damage(surface, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_commit(surface);
	wl_display_flush(display);
	return 1;
}

void wayland_pixels_close(void)
{
	if (!shm) return;
	drop_buffers();
	wl_shm_destroy(shm);
	shm = NULL;
	wl_event_queue_destroy(queue);
}
