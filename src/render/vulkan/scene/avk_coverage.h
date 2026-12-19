#ifndef AVK_COVERAGE_H
#define AVK_COVERAGE_H

/*
 * ── COVERAGE: WHAT A COMMAND DRAWS, AND WHAT IT HIDES ───────────────────────
 *
 * Pure region algebra over the command list: no device, no renderer. Three
 * passes ask it the same question -- what is covered -- and they must never
 * disagree, because a disagreement shows up as a pixel erased by an occluder
 * that does not paint it. That once made Firefox stop drawing pages.
 *
 * Everything is in SCENE coordinates, the same space as cmd->dst.
 */

#include <pixman.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct avk_box;
struct avk_cmd;
struct avk_scene;

/*
 * The area inside a rounded rectangle that is certainly inside it: `r` minus
 * a square of each corner's radius. Subtracts from `r` in place, so the
 * caller decides what the rectangle was. The one inset rule: the command rule
 * below and the scene graph's visibility both use it, with different radii.
 */
static inline void avk_coverage_cut_corners(pixman_region32_t *r,
		int32_t x, int32_t y, int32_t width, int32_t height,
		int32_t top_left, int32_t top_right, int32_t bottom_right,
		int32_t bottom_left) {
	pixman_region32_t corners;
	pixman_region32_init(&corners);
	if (top_left) {
		pixman_region32_union_rect(&corners, &corners, x, y,
			top_left, top_left);
	}
	if (top_right) {
		pixman_region32_union_rect(&corners, &corners,
			x + (width - top_right), y, top_right, top_right);
	}
	if (bottom_left) {
		pixman_region32_union_rect(&corners, &corners,
			x, y + (height - bottom_left), bottom_left, bottom_left);
	}
	if (bottom_right) {
		pixman_region32_union_rect(&corners, &corners,
			x + (width - bottom_right), y + (height - bottom_right),
			bottom_right, bottom_right);
	}
	pixman_region32_subtract(r, r, &corners);
	pixman_region32_fini(&corners);
}

/* The pixels a command may touch: its destination within `bounds`, narrowed
 * by its own clip unless `ignore_clip`, and by `damage` when not NULL.
 * Initialises `out`. */
void avk_coverage_cmd_region(const struct avk_cmd *cmd,
	const pixman_region32_t *damage, const struct avk_box *bounds,
	bool ignore_clip, pixman_region32_t *out);

/*
 * What a command certainly covers with opaque pixels, within `bounds`.
 * May under-report and never over-report. Returns false when it covers
 * nothing, and then `out` needs no fini; otherwise the caller finishes it.
 */
bool avk_coverage_opaque(const struct avk_cmd *cmd,
	const struct avk_box *bounds, pixman_region32_t *out);

/*
 * The draw regions of one segment, the commands [begin, end): regions[k] gets
 * command begin+k's region within `damage`, minus everything opaque above it
 * in the segment. Each regions[k] must be initialised; `occluded` must be
 * initialised and is left holding the union of the segment's occluders.
 *
 * Culling may change no pixel: the frame drawn from these regions is the
 * frame drawn from the unculled ones.
 */
void avk_coverage_draw_regions(const struct avk_scene *scene, size_t begin,
	size_t end, const pixman_region32_t *damage, const struct avk_box *bounds,
	pixman_region32_t *regions, pixman_region32_t *occluded);

/*
 * ── WHICH TEXELS OF EACH IMAGE THIS FRAME WILL ACTUALLY SAMPLE ──────────────
 *
 * The same top-down opaque accumulation the draw uses, run over the whole
 * command list and reported instead of drawn. The compositor asks so it can
 * stop COPYING what nothing samples: a client's decoration frame can be tens of
 * megabytes of wl_shm with an opaque subsurface over all but its border, and
 * the copy of the covered part is pure cost.
 *
 * DIFFERENCES FROM THE DRAW'S OWN PASS, each deliberate:
 *
 *   no damage clip   the question is "can this ever be sampled this frame",
 *                    not "does it need redrawing"; a command outside the
 *                    damage still holds pixels the next frame may show.
 *   no segments      a blur replays the prefix behind it, so everything below
 *                    a blur is drawn again into its capture and cannot be
 *                    treated as covered. The accumulator is CLEARED at each
 *                    blur going down, which over-reports visibility -- the
 *                    only safe direction, since under-reporting means not
 *                    copying a pixel that is then shown.
 *
 * Reports AVK_CMD_TEXTURE and AVK_CMD_TEXTURE_QUAD commands with a non-empty
 * region, in the same coordinates as cmd->dst.
 */
typedef void (*avk_visibility_fn)(void *user, const struct avk_cmd *cmd,
	const pixman_region32_t *visible);

void avk_coverage_visibility(const struct avk_scene *scene,
	const struct avk_box *bounds, avk_visibility_fn fn, void *user);

#endif /* AVK_COVERAGE_H */
