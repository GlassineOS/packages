/* SPDX-License-Identifier: AGPL-3.0-only
 * How long wayland-pixels.c's copy of a page takes: RGB32 (R G B x) to XRGB and grey to XRGB,
 * a whole page and a rectangle of 300x100 pixels, for two panel sizes. Not installed.
 *
 *   cc -O3 -I.. -o pixels-bench pixels-bench.c && ./pixels-bench [runs]
 *   cross: aarch64-linux-gnu-gcc -O3 -march=armv8-a -static -I.. ...
 *          arm-linux-gnueabihf-gcc -O3 -march=armv7-a -mtune=cortex-a9 -mfpu=neon
 *                                  -mfloat-abi=hard -static -I.. ...
 *
 * Build it with the flags of the package (APKBUILD). The numbers are of the machine it runs on:
 * one machine's say nothing about another's.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "wayland-pixels-copy.h"

static uint64_t now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static int less(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

/* the rectangle rw x rh at 100,100 of a w x h page, as wayland_pixels_show does it */
static void copy(uint8_t *d, const uint8_t *s, int w, int x, int y, int rw, int rh, int format)
{
	size_t bytes = format == PIXELS_GREY ? 1 : 4;
	for (int j = y; j < y + rh; j++)
		pixels_copy(d + ((size_t)j * w + x) * 4, s + ((size_t)j * w + x) * bytes, rw, format);
}

int main(int argc, char **argv)
{
	int runs = argc > 1 ? atoi(argv[1]) : 201;
	static const int sizes[][2] = { { 1072, 1448 }, { 1404, 1872 } };
	uint64_t *times = runs > 0 ? malloc(runs * sizeof *times) : NULL;
	if (!times) return 2;
	printf("median of %d runs, microseconds\n%-10s %-9s %10s %10s\n", runs, "page", "copied", "RGB32", "grey");
	for (size_t p = 0; p < sizeof sizes / sizeof *sizes; p++) {
		int w = sizes[p][0], h = sizes[p][1];
		size_t n = (size_t)w * h;
		uint8_t *s = malloc(n * 4), *d = malloc(n * 4);
		if (!s || !d) return 2;
		for (size_t i = 0; i < n * 4; i++) s[i] = (uint8_t)(i * 31);
		memset(d, 0, n * 4); /* the pages are there before the first run */
		for (int part = 0; part < 2; part++) {
			double median[2];
			for (int format = PIXELS_RGBX; format <= PIXELS_GREY; format++) {
				for (int r = 0; r < runs; r++) {
					uint64_t t = now();
					if (part) copy(d, s, w, 100, 100, 300, 100, format);
					else copy(d, s, w, 0, 0, w, h, format);
					times[r] = now() - t;
					/* the result is used, so the copy is made */
					__asm__ volatile("" : : "r"(d) : "memory");
				}
				qsort(times, runs, sizeof *times, less);
				median[format] = times[runs / 2] / 1000.0;
			}
			char page[24];
			snprintf(page, sizeof page, "%dx%d", w, h);
			printf("%-10s %-9s %10.1f %10.1f\n", page, part ? "300x100" : "all", median[0], median[1]);
		}
		free(s);
		free(d);
	}
	free(times);
	return 0;
}
