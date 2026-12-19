#ifndef AZ_FRAME_DAMAGE_H
#define AZ_FRAME_DAMAGE_H

/*
 * ── FRAME DAMAGE: WHAT A CHANGE MEANS FOR AN OUTPUT'S PIXELS ────────────────
 *
 * Pure region algebra, pixman only, shared by the scene graph (which records
 * damage) and the renderer (which widens it through blurs). Every recorded
 * damage bug lived in one of these steps and was found somewhere else.
 */

#include <pixman.h>
#include <stdint.h>

/* Dilate every rectangle of `src` by a per-edge distance, into an already
 * initialised `dst`, which may not alias `src`. A damage region rounded
 * inward is a stale pixel, so callers round their distances outward. */
static inline void az_damage_expand(pixman_region32_t *dst,
		const pixman_region32_t *src, int32_t left, int32_t top,
		int32_t right, int32_t bottom) {
	int count = 0;
	const pixman_box32_t *rects = pixman_region32_rectangles(
		(pixman_region32_t *)src, &count);
	pixman_region32_clear(dst);
	for (int i = 0; i < count; i++) {
		pixman_region32_union_rect(dst, dst, rects[i].x1 - left,
			rects[i].y1 - top,
			(unsigned)(rects[i].x2 - rects[i].x1 + left + right),
			(unsigned)(rects[i].y2 - rects[i].y1 + top + bottom));
	}
}

/*
 * One damage report, in output-buffer coordinates, split into what the output
 * must redraw because of it. Both results are inside the att_width by
 * att_height attachment, because the damage ring discards anything outside
 * it at rotate -- and an output that schedules a frame for damage the ring
 * then drops renders a frame with nothing in it.
 *
 *   direct  the damage itself, clipped to the attachment.
 *   reach   with a blur of support `halo`, the output's own pixels whose blur
 *           can change because something within `halo` OUTSIDE the
 *           attachment did -- a window on the neighbouring output. The
 *           consequence of the change, recorded instead of the change.
 *
 * `direct` and `reach` must be initialised; both are overwritten.
 */
static inline void az_frame_damage_split(const pixman_region32_t *damage,
		int att_width, int att_height, int halo,
		pixman_region32_t *direct, pixman_region32_t *reach) {
	pixman_region32_intersect_rect(direct, (pixman_region32_t *)damage, 0, 0,
		(unsigned)att_width, (unsigned)att_height);
	pixman_region32_clear(reach);
	if (halo <= 0) {
		return;
	}
	pixman_region32_t outside;
	pixman_region32_init(&outside);
	pixman_region32_intersect_rect(&outside, (pixman_region32_t *)damage,
		-halo, -halo, (unsigned)(att_width + 2 * halo),
		(unsigned)(att_height + 2 * halo));
	pixman_region32_subtract(&outside, &outside, direct);
	az_damage_expand(reach, &outside, halo, halo, halo, halo);
	pixman_region32_intersect_rect(reach, reach, 0, 0, (unsigned)att_width,
		(unsigned)att_height);
	pixman_region32_fini(&outside);
}

#endif /* AZ_FRAME_DAMAGE_H */
