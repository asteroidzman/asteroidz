#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "render/vulkan/scene/avk_coverage.h"
#include "render/vulkan/scene/avk_scene.h"

/* Coverage is pure region algebra: no device. One row per recorded bug, then
 * the property every row is an instance of -- culling changes no pixel. */

static const struct avk_box bounds = { 0, 0, 64, 48 };
static struct avk_image argb = { .has_alpha = true };
static struct avk_image xrgb = { .has_alpha = false };

static struct avk_cmd rect(int x, int y, int w, int h) {
	return (struct avk_cmd){ .type = AVK_CMD_RECT, .dst = { x, y, w, h },
		.opacity = 1.0f, .color = { 1, 1, 1, 1 } };
}

static struct avk_cmd texture(struct avk_image *image, int x, int y, int w,
		int h) {
	struct avk_cmd c = rect(x, y, w, h);
	c.type = AVK_CMD_TEXTURE;
	c.image = image;
	return c;
}

static bool covers(const struct avk_cmd *c, int x, int y) {
	pixman_region32_t op;
	if (!avk_coverage_opaque(c, &bounds, &op)) {
		return false;
	}
	bool in = pixman_region32_contains_point(&op, x, y, NULL);
	pixman_region32_fini(&op);
	return in;
}

static bool covers_none(const struct avk_cmd *c) {
	pixman_region32_t op;
	if (!avk_coverage_opaque(c, &bounds, &op)) {
		return true;
	}
	pixman_region32_fini(&op);
	return false;
}

static void rows(void) {
	/* An opaque solid rect covers itself, within bounds -- less a pixel at
	 * each corner even unrounded, the antialiasing margin of the inset. */
	struct avk_cmd c = rect(-8, 10, 30, 20);
	assert(covers(&c, 0, 10) && covers(&c, 21, 28) && !covers(&c, 21, 29));
	assert(!covers(&c, 22, 10) && !covers(&c, 0, 30));

	/* Translucency in any of its three spellings covers nothing. */
	c = rect(0, 0, 20, 20); c.color[3] = 0.99f;
	assert(covers_none(&c));
	c = rect(0, 0, 20, 20); c.opacity = 0.99f;
	assert(covers_none(&c));
	c = rect(0, 0, 20, 20); c.gradient.type = AVK_GRADIENT_LINEAR;
	assert(covers_none(&c));

	/* A rotated quad's dst is its bounding box, bigger than the quad. */
	c = texture(&xrgb, 0, 0, 20, 20); c.type = AVK_CMD_TEXTURE_QUAD;
	assert(covers_none(&c));

	/* An annulus has a hole in the middle. */
	c = rect(0, 0, 20, 20); c.has_inner = true;
	assert(covers_none(&c));

	/* A shadow is a falloff; a blur result may carry an edge of its own. */
	c = rect(0, 0, 20, 20); c.type = AVK_CMD_SHADOW;
	assert(covers_none(&c));
	c = rect(0, 0, 20, 20); c.type = AVK_CMD_BLUR;
	assert(covers_none(&c));

	/* 2b2e3e1e: an ARGB surface covers what the client says it covers, and
	 * nothing when it says nothing. */
	c = texture(&argb, 0, 0, 40, 40);
	assert(covers_none(&c));
	c.has_opaque = true;
	pixman_region32_init_rect(&c.opaque, 5, 5, 10, 10);
	assert(covers(&c, 5, 5) && covers(&c, 14, 14));
	assert(!covers(&c, 4, 5) && !covers(&c, 15, 14) && !covers(&c, 30, 30));

	/* 7b045fb3: and that claim still passes through the command's clip. A
	 * clipped surface claiming its unclipped opaque region erased whatever was
	 * behind it -- Firefox stopped drawing pages. */
	c.has_clip = true;
	pixman_region32_init_rect(&c.clip, 0, 0, 40, 8);
	assert(covers(&c, 5, 7) && !covers(&c, 5, 8));
	pixman_region32_fini(&c.clip);
	pixman_region32_fini(&c.opaque);

	/* Rounded corners: the inset is the largest radius plus a pixel, at every
	 * corner. */
	c = rect(0, 0, 40, 30);
	c.corners[2] = 9.2f;
	assert(!covers(&c, 0, 0) && !covers(&c, 10, 10) && !covers(&c, 39, 0));
	assert(covers(&c, 11, 0) && covers(&c, 0, 11) && covers(&c, 11, 11));
	assert(!covers(&c, 29, 29) && covers(&c, 28, 29));

	/* Smaller than its own corners in one axis: nothing survives. */
	c = rect(0, 0, 40, 22); c.corners[0] = 10.0f;
	assert(covers_none(&c));

	/* The inset is the two-band interior it replaced, rectangle for
	 * rectangle. */
	for (int r = 0; r < 12; r++) {
		pixman_region32_t bands, vertical, cut;
		pixman_region32_init_rect(&bands, 3, 4 + r, 30, 26 - 2 * r);
		pixman_region32_init_rect(&vertical, 3 + r, 4, 30 - 2 * r, 26);
		pixman_region32_union(&bands, &bands, &vertical);
		pixman_region32_init_rect(&cut, 3, 4, 30, 26);
		avk_coverage_cut_corners(&cut, 3, 4, 30, 26, r, r, r, r);
		assert(pixman_region32_equal(&bands, &cut));
		pixman_region32_fini(&bands);
		pixman_region32_fini(&vertical);
		pixman_region32_fini(&cut);
	}
}

/* ── UPLOAD VISIBILITY ──────────────────────────────────────────────────── */

static const struct avk_cmd *seen_cmd;
static bool seen;

static void note(void *user, const struct avk_cmd *cmd,
		const pixman_region32_t *visible) {
	if (cmd == seen_cmd) {
		seen = true;
	}
}

static void visibility(void) {
	struct avk_cmd cmds[3] = {
		texture(&xrgb, 2, 2, 30, 30),
		rect(0, 0, 0, 0),
		rect(0, 0, 64, 48),
	};
	cmds[1].type = AVK_CMD_BLUR;
	struct avk_scene scene = { .cmds = cmds, .len = 3 };

	/* Under an opaque rect with nothing between: never sampled. */
	seen_cmd = &cmds[0];
	seen = false;
	cmds[1] = rect(0, 0, 0, 0);
	avk_coverage_visibility(&scene, &bounds, note, NULL);
	assert(!seen);

	/* A blur between them replays everything below it into its capture, so
	 * the texture IS sampled, whatever covers the blur. */
	cmds[1].type = AVK_CMD_BLUR;
	seen = false;
	avk_coverage_visibility(&scene, &bounds, note, NULL);
	assert(seen);
}

/* ── SEGMENTS ───────────────────────────────────────────────────────────── */

static void segments(void) {
	/* A prefix capture is [0, 1): the window drawn after the blur node must not
	 * cull the backdrop the blur reads. */
	struct avk_cmd cmds[2] = { rect(0, 0, 64, 48), rect(0, 0, 64, 48) };
	struct avk_scene scene = { .cmds = cmds, .len = 2 };
	pixman_region32_t damage, regions[1], occluded;
	pixman_region32_init_rect(&damage, 0, 0, 64, 48);
	pixman_region32_init(&regions[0]);
	pixman_region32_init(&occluded);
	avk_coverage_draw_regions(&scene, 0, 1, &damage, &bounds, regions,
		&occluded);
	assert(pixman_region32_contains_point(&regions[0], 10, 10, NULL));
	pixman_region32_fini(&regions[0]);
	pixman_region32_fini(&occluded);
	pixman_region32_fini(&damage);
}

/* ── THE PROPERTY: CULLING CHANGES NO PIXEL ─────────────────────────────── */

/*
 * Whether `c` certainly writes pixel (x, y) opaquely, decided from what the
 * draw does rather than from the rule under test: the shape's signed distance
 * at the pixel centre, which must be at least half a pixel inside it.
 */
static bool truly_opaque(const struct avk_cmd *c, int x, int y) {
	if (c->opacity < 1.0f || c->has_inner) {
		return false;
	}
	if (c->type == AVK_CMD_RECT) {
		if (c->color[3] < 1.0f || c->gradient.type != AVK_GRADIENT_NONE) {
			return false;
		}
	} else if (c->type == AVK_CMD_TEXTURE) {
		if (c->image->has_alpha && (!c->has_opaque
				|| !pixman_region32_contains_point(
					(pixman_region32_t *)&c->opaque, x, y, NULL))) {
			return false;
		}
	} else {
		return false;
	}
	if (c->has_clip && !pixman_region32_contains_point(
			(pixman_region32_t *)&c->clip, x, y, NULL)) {
		return false;
	}
	/* Every corner at the largest radius: a shape inside the real one, so
	 * this can only call fewer pixels opaque. */
	float r = 0;
	for (int i = 0; i < 4; i++) {
		r = fmaxf(r, c->corners[i]);
	}
	const float hw = c->dst.width / 2.0f, hh = c->dst.height / 2.0f;
	const float qx = fabsf(x + 0.5f - (c->dst.x + hw)) - (hw - r);
	const float qy = fabsf(y + 0.5f - (c->dst.y + hh)) - (hh - r);
	const float sdf = hypotf(fmaxf(qx, 0), fmaxf(qy, 0))
		+ fminf(fmaxf(qx, qy), 0) - r;
	return sdf <= -0.499f;
}

static int rnd(int n) {
	return rand() % n;
}

static struct avk_cmd random_cmd(void) {
	struct avk_cmd c = rnd(2)
		? rect(rnd(60) - 8, rnd(44) - 8, 4 + rnd(40), 4 + rnd(32))
		: texture(rnd(2) ? &argb : &xrgb, rnd(60) - 8, rnd(44) - 8,
			4 + rnd(40), 4 + rnd(32));
	switch (rnd(8)) {
	case 0: c.opacity = 0.5f; break;
	case 1: c.color[3] = 0.5f; break;
	case 2: c.type = AVK_CMD_TEXTURE_QUAD; c.image = &xrgb; break;
	case 3: c.type = AVK_CMD_SHADOW; break;
	case 4: c.has_inner = true; break;
	default: break;
	}
	if (rnd(3) == 0) {
		c.corners[rnd(4)] = (float)rnd(12) + 0.4f;
	}
	if (rnd(2)) {
		c.has_clip = true;
		pixman_region32_init_rect(&c.clip, c.dst.x + rnd(8), c.dst.y + rnd(8),
			c.dst.width / 2 + rnd(20), c.dst.height / 2 + rnd(20));
	}
	if (c.image == &argb && rnd(3)) {
		c.has_opaque = true;
		pixman_region32_init_rect(&c.opaque, c.dst.x - 4 + rnd(8),
			c.dst.y - 4 + rnd(8), c.dst.width, c.dst.height);
	}
	return c;
}

static void culling_changes_no_pixel(void) {
	enum { N = 10 };
	srand(1);
	for (int scene_no = 0; scene_no < 3000; scene_no++) {
		struct avk_cmd cmds[N];
		for (int i = 0; i < N; i++) {
			cmds[i] = random_cmd();
		}
		struct avk_scene scene = { .cmds = cmds, .len = N };
		pixman_region32_t damage, culled[N], occluded;
		pixman_region32_init_rect(&damage, rnd(16), rnd(16), 48, 32);
		pixman_region32_init(&occluded);
		for (int i = 0; i < N; i++) {
			pixman_region32_init(&culled[i]);
		}
		avk_coverage_draw_regions(&scene, 0, N, &damage, &bounds, culled,
			&occluded);

		for (int y = 0; y < bounds.height; y++) {
			for (int x = 0; x < bounds.width; x++) {
				/* The pixel's colour is fixed by the draws from the last opaque
				 * write up: those must be the same draws in both frames. */
				int last = -1;
				for (int i = 0; i < N; i++) {
					pixman_region32_t full;
					avk_coverage_cmd_region(&cmds[i], &damage, &bounds, false,
						&full);
					bool drawn = pixman_region32_contains_point(&full, x, y,
						NULL);
					pixman_region32_fini(&full);
					if (drawn && truly_opaque(&cmds[i], x, y)) {
						last = i;
					}
				}
				for (int i = last < 0 ? 0 : last; i < N; i++) {
					pixman_region32_t full;
					avk_coverage_cmd_region(&cmds[i], &damage, &bounds, false,
						&full);
					bool unculled = pixman_region32_contains_point(&full, x, y,
						NULL);
					pixman_region32_fini(&full);
					bool kept = pixman_region32_contains_point(&culled[i], x, y,
						NULL);
					if (unculled != kept) {
						fprintf(stderr, "scene %d: command %d %s pixel %d,%d\n",
							scene_no, i, kept ? "gained" : "lost", x, y);
						abort();
					}
				}
			}
		}
		for (int i = 0; i < N; i++) {
			pixman_region32_fini(&culled[i]);
			if (cmds[i].has_clip) {
				pixman_region32_fini(&cmds[i].clip);
			}
			if (cmds[i].has_opaque) {
				pixman_region32_fini(&cmds[i].opaque);
			}
		}
		pixman_region32_fini(&occluded);
		pixman_region32_fini(&damage);
	}
}

int main(void) {
	rows();
	visibility();
	segments();
	culling_changes_no_pixel();
	printf("coverage: ok\n");
	return 0;
}
