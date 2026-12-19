#include <math.h>

#include "avk_coverage.h"
#include "avk_scene.h"

/* The rectangles a command may actually touch: its own clip, intersected with
 * the frame's damage. Returned as a region the caller iterates -- one draw per
 * rectangle, which is what keeps damage meaningful rather than collapsing it
 * to a bounding box that covers the whole screen the moment two corners of the
 * display update. */
/*
 * All of this is in SCENE coordinates. The segment's own extent is expressed
 * there too -- as `bounds` -- so a regional target clips exactly as the output
 * does, and the only place the two spaces meet is the scissor translation at
 * the draw.
 */
void avk_coverage_cmd_region(const struct avk_cmd *cmd,
		const pixman_region32_t *damage, const struct avk_box *bounds,
		bool ignore_clip, pixman_region32_t *out) {
	pixman_region32_init_rect(out, bounds->x, bounds->y,
		(unsigned)bounds->width, (unsigned)bounds->height);
	pixman_region32_intersect_rect(out, out, cmd->dst.x, cmd->dst.y,
		(unsigned)cmd->dst.width, (unsigned)cmd->dst.height);
	if (cmd->has_clip && !ignore_clip) {
		pixman_region32_intersect(out, out, (pixman_region32_t *)&cmd->clip);
	}
	if (damage != NULL) {
		pixman_region32_intersect(out, out, (pixman_region32_t *)damage);
	}
}

/*
 * ── OCCLUSION ───────────────────────────────────────────────────────────────
 *
 * What a command definitely covers, so that everything below it in the same
 * segment can stop drawing there.
 *
 * WHY THIS IS WORTH THE CODE. The AVK walker builds commands bottom to top and
 * the renderer draws them in that order, which is a painter's algorithm and is
 * correct without any occlusion information at all -- and that is exactly what
 * the first cut said, in a comment, deliberately. The M4H draw ledger then
 * priced it. An ordinary full-damage frame draws the scene's background clear
 * over the whole output, then the background rect over the whole output, then
 * an opaque wallpaper over the whole output: three full-screen fills of which
 * two cannot be seen. Measured on the fixture below, suppressing just those two
 * draws is 14.4% of the frame, and the same two layers are replayed into every
 * blur prefix capture as well -- 265 of 534 Mpx in the output pass and 260 of
 * 470 Mpx in the captures.
 *
 * CONSERVATIVE IN ONE DIRECTION ONLY. Every rule here may UNDER-report what is
 * covered and may never over-report it: a missed occluder costs a fill that was
 * already being paid, an imagined one erases a pixel that should have been
 * drawn. So opacity below 1, an alpha-bearing image, a gradient, a shadow, a
 * blur result and an annulus are all treated as transparent without further
 * thought.
 *
 * ROUNDED CORNERS are the one case worth doing properly rather than excluding,
 * because the live desktop rounds every window and excluding them would leave
 * the maximised-window case -- the common one -- unculled. A rounded rectangle
 * contains itself minus an r-by-r square at each corner: a subset of the shape
 * (the squares are mostly inside it), so it is safe by construction, and
 * pixman represents it exactly. avk_coverage_cut_corners() is that rule, and
 * the scene graph's own visibility uses it too.
 */
bool avk_coverage_opaque(const struct avk_cmd *cmd,
		const struct avk_box *bounds, pixman_region32_t *out) {
	const pixman_region32_t *client_opaque = NULL;

	if (cmd->opacity < 1.0f) {
		return false;
	}
	switch (cmd->type) {
	case AVK_CMD_TEXTURE:
		if (cmd->image == NULL) {
			return false;
		}
		/*
		 * has_alpha is the FORMAT's answer, and for an ARGB surface it is the
		 * wrong question: the channel exists, and the client has told us where
		 * it does not use it. wl_surface.set_opaque_region is that statement,
		 * and a client which makes it -- Firefox over its whole window, every
		 * toolkit that rounds its own corners -- was occluding nothing here,
		 * so everything beneath was drawn. Blur included.
		 *
		 * Rounding is the one case the region cannot answer for: the corners
		 * are cut by the shader after the fact, so a region that covers them
		 * would claim pixels the draw does not write.
		 */
		if (cmd->image->has_alpha) {
			if (!cmd->has_opaque) {
				return false;
			}
			/*
			 * CARRIED TO THE TAIL, NOT RETURNED WITH.
			 *
			 * The tail is not decoration: it rejects an annulus, shrinks by
			 * the corner radius and intersects with cmd->clip. Returning here
			 * skipped all three, so a CLIPPED command claimed to cover area it
			 * does not paint -- and asteroidz clips client surfaces constantly
			 * (every animation tick, every tag slide, scroller overflow).
			 * What the over-claim erased was everything behind it: Firefox
			 * stopped drawing pages, and the compositor got very fast doing
			 * it.
			 *
			 * Rounding needs no test of its own for the same reason. The tail
			 * insets by the radius, which is the exact answer where a boolean
			 * was the conservative one.
			 */
			client_opaque = &cmd->opaque;
		}
		break;
	case AVK_CMD_RECT:
		if (cmd->color[3] < 1.0f ||
				cmd->gradient.type != AVK_GRADIENT_NONE) {
			return false;
		}
		break;
	case AVK_CMD_TEXTURE_QUAD:
		/*
		 * NEVER AN OCCLUDER, even fully opaque with an opaque source.
		 *
		 * Occlusion is expressed as axis-aligned rectangles, and a rotated
		 * quad's `dst` is its BOUNDING BOX -- strictly larger than the quad
		 * and containing pixels it does not cover. Reporting that box as
		 * covered would delete things behind the corners that are genuinely
		 * visible. The exact region is a rotated quadrilateral, which the
		 * region algebra cannot represent, so the honest answer is none.
		 *
		 * Listed rather than left to `default` because the cost of getting
		 * this wrong is invisible in a still frame and obvious in motion.
		 */
		return false;
	default:
		/* A shadow is a falloff and a blur result may carry a soft edge or an
		 * alpha of its own. Neither can be an occluder. */
		return false;
	}
	if (cmd->has_inner) {
		/* An annulus has a hole in the middle, and the hole is the part that
		 * would otherwise look like the biggest occluder in the frame. */
		return false;
	}

	int32_t r = 0;
	for (int i = 0; i < 4; i++) {
		int32_t ri = (int32_t)ceilf(cmd->corners[i]);
		if (ri > r) {
			r = ri;
		}
	}
	/* One pixel beyond the radius, for the antialiased band. The band is
	 * outside the shape everywhere the SDF is positive, but a pixel of margin
	 * costs a pixel and buying certainty with it is the right trade. */
	r += 1;

	pixman_region32_init(out);
	if (cmd->dst.width <= 2 * r || cmd->dst.height <= 2 * r) {
		/* Smaller than its own corners in one axis: nothing survives the
		 * inset, and a negative extent would be a region bug rather than an
		 * empty one. */
		return false;
	}
	pixman_region32_fini(out);
	pixman_region32_init_rect(out, cmd->dst.x, cmd->dst.y,
		(unsigned)cmd->dst.width, (unsigned)cmd->dst.height);
	avk_coverage_cut_corners(out, cmd->dst.x, cmd->dst.y, cmd->dst.width,
		cmd->dst.height, r, r, r, r);

	if (client_opaque != NULL) {
		/* The client's own statement about itself, narrowed by everything the
		 * compositor knows and never widening any of it. */
		pixman_region32_intersect(out, out,
			(pixman_region32_t *)client_opaque);
	}
	if (cmd->has_clip) {
		pixman_region32_intersect(out, out, (pixman_region32_t *)&cmd->clip);
	}
	pixman_region32_intersect_rect(out, out, bounds->x, bounds->y,
		(unsigned)bounds->width, (unsigned)bounds->height);
	return pixman_region32_not_empty(out);
}

/*
 * ── PASS ONE: TOP DOWN, WORKING OUT WHAT IS HIDDEN ──────────────────────────
 *
 * Every command's draw region, computed in REVERSE scene order with an
 * accumulating opaque region subtracted from each. The draws themselves still
 * happen bottom to top -- only the regions are decided here, because "what
 * covers me" is only knowable from above.
 *
 * PER SEGMENT, over [begin, end) and nothing else. A prefix capture contains
 * the scene BEHIND a blur node, and culling it against a window drawn after
 * that node would erase backdrop the blur is entitled to read. The range is
 * the segment's own, so that cannot happen by construction rather than by
 * remembering to check.
 */
void avk_coverage_draw_regions(const struct avk_scene *scene, size_t begin,
		size_t end, const pixman_region32_t *damage,
		const struct avk_box *bounds, pixman_region32_t *regions,
		pixman_region32_t *occluded) {
	for (size_t i = end; i-- > begin; ) {
		const struct avk_cmd *cmd = &scene->cmds[i];
		pixman_region32_t *r = &regions[i - begin];
		avk_coverage_cmd_region(cmd, damage, bounds, false, r);
		pixman_region32_subtract(r, r, occluded);
		pixman_region32_t op;
		if (avk_coverage_opaque(cmd, bounds, &op)) {
			pixman_region32_union(occluded, occluded, &op);
			pixman_region32_fini(&op);
		}
	}
}

/* See avk_coverage.h for how this differs from the draw's own pass. */
void avk_coverage_visibility(const struct avk_scene *scene, const struct avk_box *bounds,
		avk_visibility_fn fn, void *user) {
	if (scene == NULL || fn == NULL || bounds == NULL || scene->len == 0) {
		return;
	}
	pixman_region32_t occluded;
	pixman_region32_init(&occluded);
	for (size_t i = scene->len; i-- > 0; ) {
		const struct avk_cmd *cmd = &scene->cmds[i];
		if (cmd->type == AVK_CMD_BLUR) {
			/*
			 * A blur replays every command BELOW it into its own capture, so
			 * whatever covers it up here does not cover them down there. The
			 * accumulator is cleared rather than saved and restored: this pass
			 * may over-report visibility and may never under-report it.
			 */
			pixman_region32_clear(&occluded);
			continue;
		}
		if (cmd->image != NULL && (cmd->type == AVK_CMD_TEXTURE
				|| cmd->type == AVK_CMD_TEXTURE_QUAD)) {
			pixman_region32_t r;
			avk_coverage_cmd_region(cmd, NULL, bounds, false, &r);
			pixman_region32_subtract(&r, &r, &occluded);
			if (pixman_region32_not_empty(&r)) {
				fn(user, cmd, &r);
			}
			pixman_region32_fini(&r);
		}
		pixman_region32_t op;
		if (avk_coverage_opaque(cmd, bounds, &op)) {
			pixman_region32_union(&occluded, &occluded, &op);
			pixman_region32_fini(&op);
		}
	}
	pixman_region32_fini(&occluded);
}
