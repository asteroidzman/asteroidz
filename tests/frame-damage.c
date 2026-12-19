#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "render/az_frame_damage.h"

/* Frame damage is pure region algebra: one row per recorded bug, then the
 * definition of `reach` checked pixel by pixel. */

enum { W = 40, H = 30 };

static void split(const pixman_region32_t *damage, int halo,
		pixman_region32_t *direct, pixman_region32_t *reach) {
	pixman_region32_init(direct);
	pixman_region32_init(reach);
	az_frame_damage_split(damage, W, H, halo, direct, reach);
}

static bool is_rect(pixman_region32_t *r, int x, int y, int w, int h) {
	pixman_region32_t want;
	pixman_region32_init_rect(&want, x, y, w, h);
	bool eq = pixman_region32_equal(r, &want);
	pixman_region32_fini(&want);
	return eq;
}

static void rows(void) {
	pixman_region32_t damage, direct, reach;

	/* Inside the attachment: the damage is the damage, and a halo adds
	 * nothing. */
	pixman_region32_init_rect(&damage, 5, 5, 10, 10);
	split(&damage, 8, &direct, &reach);
	assert(is_rect(&direct, 5, 5, 10, 10));
	assert(!pixman_region32_not_empty(&reach));
	pixman_region32_fini(&damage);
	pixman_region32_fini(&direct);
	pixman_region32_fini(&reach);

	/* 2026-08-12: a window changing just past the edge, on the neighbouring
	 * output, under a blur that reaches it. Recorded raw, the ring discarded
	 * it at rotate and the strip along the edge stayed stale. Its in-bounds
	 * consequence is what must come out. */
	pixman_region32_init_rect(&damage, -5, 10, 4, 6);
	split(&damage, 8, &direct, &reach);
	assert(!pixman_region32_not_empty(&direct));
	assert(is_rect(&reach, 0, 2, 7, 22));
	pixman_region32_fini(&damage);
	pixman_region32_fini(&direct);
	pixman_region32_fini(&reach);

	/* The far edge, as a 180-degree output sees its neighbour. */
	pixman_region32_init_rect(&damage, W + 2, 0, 3, 3);
	split(&damage, 4, &direct, &reach);
	assert(is_rect(&reach, W - 2, 0, 2, 7));
	pixman_region32_fini(&damage);
	pixman_region32_fini(&direct);
	pixman_region32_fini(&reach);

	/* Beyond the halo, or with no halo, there is nothing to redraw. */
	pixman_region32_init_rect(&damage, -30, 0, 5, 5);
	split(&damage, 8, &direct, &reach);
	assert(!pixman_region32_not_empty(&reach));
	pixman_region32_fini(&direct);
	pixman_region32_fini(&reach);
	pixman_region32_union_rect(&damage, &damage, -3, 0, 2, 2);
	split(&damage, 0, &direct, &reach);
	assert(!pixman_region32_not_empty(&reach));
	pixman_region32_fini(&damage);
	pixman_region32_fini(&direct);
	pixman_region32_fini(&reach);

	/* No damage is no damage. Asked through not_empty, never extents: the
	 * extents of an empty region are a leftover box, and an extents test once
	 * passed on nothing at all. */
	pixman_region32_init(&damage);
	split(&damage, 8, &direct, &reach);
	assert(!pixman_region32_not_empty(&direct));
	assert(!pixman_region32_not_empty(&reach));
	pixman_region32_fini(&damage);
	pixman_region32_fini(&direct);
	pixman_region32_fini(&reach);
}

/* ── THE DEFINITION, PIXEL BY PIXEL ─────────────────────────────────────── */

static bool in(pixman_region32_t *r, int x, int y) {
	return pixman_region32_contains_point(r, x, y, NULL);
}

static void reach_is_its_definition(void) {
	srand(1);
	for (int n = 0; n < 2000; n++) {
		const int halo = rand() % 7;
		pixman_region32_t damage, direct, reach;
		pixman_region32_init(&damage);
		for (int k = rand() % 4; k >= 0; k--) {
			pixman_region32_union_rect(&damage, &damage, rand() % 70 - 15,
				rand() % 60 - 15, 1 + rand() % 12, 1 + rand() % 12);
		}
		split(&damage, halo, &direct, &reach);
		for (int y = -20; y < H + 20; y++) {
			for (int x = -20; x < W + 20; x++) {
				const bool att = x >= 0 && y >= 0 && x < W && y < H;
				/* Inside the attachment, and nothing else. */
				assert(in(&direct, x, y) == (att && in(&damage, x, y)));
				if (!att) {
					assert(!in(&reach, x, y));
					continue;
				}
				/* Reachable: some damaged pixel outside the attachment lies
				 * within `halo` of it on both axes. */
				bool reachable = false;
				for (int dy = -halo; dy <= halo && !reachable; dy++) {
					for (int dx = -halo; dx <= halo; dx++) {
						int sx = x + dx, sy = y + dy;
						if ((sx < 0 || sy < 0 || sx >= W || sy >= H)
								&& in(&damage, sx, sy)) {
							reachable = true;
							break;
						}
					}
				}
				if (in(&reach, x, y) != reachable) {
					fprintf(stderr, "case %d halo %d: pixel %d,%d reach=%d "
						"want %d\n", n, halo, x, y, in(&reach, x, y),
						reachable);
					abort();
				}
			}
		}
		pixman_region32_fini(&damage);
		pixman_region32_fini(&direct);
		pixman_region32_fini(&reach);
	}
}

int main(void) {
	rows();
	reach_is_its_definition();
	printf("frame-damage: ok\n");
	return 0;
}
