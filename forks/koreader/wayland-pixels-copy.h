/* SPDX-License-Identifier: AGPL-3.0-only
 * A run of KOReader's pixels into a wl_shm XRGB8888 one. Included by wayland-pixels.c and by
 * the benchmark in bench/, so that what is measured is what runs.
 */
#include <stdint.h>

enum { PIXELS_RGBX, PIXELS_GREY }; /* bytes R G B x, or one byte of grey */

/* n pixels from s to d, in bytes: the compiler vectorises both loops (NEON, SSE2). */
static inline void pixels_copy(uint8_t *restrict d, const uint8_t *restrict s, int n, int format)
{
	if (format == PIXELS_GREY) {
		for (int i = 0; i < n; i++) {
			uint8_t grey = s[i];
			d[4 * i] = grey; d[4 * i + 1] = grey; d[4 * i + 2] = grey; d[4 * i + 3] = 0xff;
		}
	} else {
		for (int i = 0; i < n; i++) {
			uint8_t red = s[4 * i], green = s[4 * i + 1], blue = s[4 * i + 2];
			d[4 * i] = blue; d[4 * i + 1] = green; d[4 * i + 2] = red; d[4 * i + 3] = 0xff;
		}
	}
}
