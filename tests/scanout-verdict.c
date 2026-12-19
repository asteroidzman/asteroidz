#include <assert.h>
#include <stdio.h>
#include "render/az_scanout_verdict.h"

/* Every scanout refusal as a table row, and the order they are asked in. */

static struct az_scanout_facts eligible(void) {
	return (struct az_scanout_facts){
		.has_candidate = true,
		.opacity = 1.0f,
		.has_buffer = true,
		.dmabuf = true,
		.transform_matches = true,
		.size_matches = true,
	};
}

/* Each refusal, applied to an otherwise eligible frame, in verdict order. */
static void refuse(struct az_scanout_facts *f, int which) {
	switch (which) {
	case 0: f->modeset_pending = true; break;
	case 1: f->has_candidate = false; break;
	case 2: f->rule_disabled = true; break;
	case 3: f->privacy_shield = true; break;
	case 4: f->opacity = 0.9f; break;
	case 5: f->has_buffer = false; break;
	case 6: f->dmabuf = false; break;
	case 7: f->transform_matches = false; break;
	case 8: f->size_matches = false; break;
	case 9: f->output_icc = true; break;
	case 10: f->source_hdr = true; break;
	}
}

static const enum az_scanout_verdict expect[] = {
	AZ_SCANOUT_MODESET_PENDING, AZ_SCANOUT_NO_CANDIDATE,
	AZ_SCANOUT_RULE_DISABLED, AZ_SCANOUT_PRIVACY_SHIELD, AZ_SCANOUT_EFFECTS,
	AZ_SCANOUT_NO_BUFFER, AZ_SCANOUT_NOT_DMABUF,
	AZ_SCANOUT_TRANSFORM_MISMATCH, AZ_SCANOUT_GEOMETRY, AZ_SCANOUT_OUTPUT_ICC,
	AZ_SCANOUT_TONE_MAP_REQUIRED,
};
enum { REFUSALS = sizeof(expect) / sizeof(expect[0]) };

int main(void) {
	struct az_scanout_facts f = eligible();
	assert(az_scanout_verdict_of(&f) == AZ_SCANOUT_ACCEPTED);

	/* Each alone is reported as itself; with any later one also present, it
	 * still is. A modeset is a property of the commit, so it is reported
	 * before any client-shaped reason; the shield before effects, because it
	 * is a leak and effects are only a wrong picture. */
	for (int i = 0; i < REFUSALS; i++) {
		f = eligible();
		refuse(&f, i);
		assert(az_scanout_verdict_of(&f) == expect[i]);
		for (int j = i + 1; j < REFUSALS; j++) {
			struct az_scanout_facts g = f;
			refuse(&g, j);
			assert(az_scanout_verdict_of(&g) == expect[i]);
		}
	}

	/* A fullscreen window on a hidden tag is named, not "no candidate". */
	f = eligible();
	f.has_candidate = false;
	f.fullscreen_hidden = true;
	assert(az_scanout_verdict_of(&f) == AZ_SCANOUT_NOT_VISIBLE);

	/* A border on a fullscreen window is an effect. */
	f = eligible();
	f.border = true;
	assert(az_scanout_verdict_of(&f) == AZ_SCANOUT_EFFECTS);

	/* Opacity 0 is "no rule", and 1 is opaque: neither is an effect. */
	f = eligible();
	f.opacity = 0.0f;
	assert(az_scanout_verdict_of(&f) == AZ_SCANOUT_ACCEPTED);

	/* HDR to HDR scans out: the operator's own display, where a loaded
	 * profile is inert under the connector's description and is not carried
	 * by the encode pass. */
	f = eligible();
	f.source_hdr = f.output_hdr = true;
	assert(az_scanout_verdict_of(&f) == AZ_SCANOUT_ACCEPTED);
	f.source_hdr = false;
	assert(az_scanout_verdict_of(&f) == AZ_SCANOUT_TONE_MAP_REQUIRED);

	printf("scanout-verdict: ok\n");
	return 0;
}
