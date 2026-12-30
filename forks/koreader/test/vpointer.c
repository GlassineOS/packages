/* SPDX-License-Identifier: GPL-2.0-or-later
 * A pointer for the tests under headless sway (zwlr_virtual_pointer_v1): taps and drags.
 * Lines on stdin: "move X Y" (pixels of a WIDTH x HEIGHT screen, the arguments), "down", "up",
 * "sleep MS". The pointer lives as long as stdin is open.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

static struct zwlr_virtual_pointer_manager_v1 *manager;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	(void)d; (void)version;
	if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name))
		manager = wl_registry_bind(r, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
}
static void removed(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener listener = { global, removed };

static uint32_t ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
	struct wl_display *display = wl_display_connect(NULL);
	if (argc < 3 || !display) return 2;
	uint32_t w = atoi(argv[1]), h = atoi(argv[2]), x, y;
	wl_registry_add_listener(wl_display_get_registry(display), &listener, NULL);
	wl_display_roundtrip(display);
	if (!manager) return 2;
	struct zwlr_virtual_pointer_v1 *p = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(manager, NULL);
	char line[64];
	while (fgets(line, sizeof line, stdin)) {
		if (sscanf(line, "move %u %u", &x, &y) == 2)
			zwlr_virtual_pointer_v1_motion_absolute(p, ms(), x, y, w, h);
		else if (!strncmp(line, "down", 4))
			zwlr_virtual_pointer_v1_button(p, ms(), 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
		else if (!strncmp(line, "up", 2))
			zwlr_virtual_pointer_v1_button(p, ms(), 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
		else if (sscanf(line, "sleep %u", &x) == 1) {
			usleep(x * 1000);
			continue;
		}
		zwlr_virtual_pointer_v1_frame(p);
		wl_display_roundtrip(display);
	}
	return 0;
}
