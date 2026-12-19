#ifndef AZ_SCANOUT_VERDICT_H
#define AZ_SCANOUT_VERDICT_H

/*
 * Why a frame was or was not scanned out, as a pure function of facts the
 * compositor gathers -- so every refusal is a table row in a test rather than
 * a fullscreen game on a real display. See az_scanout.h.
 */

#include <stdbool.h>
#include <stdint.h>

enum az_scanout_verdict {
	AZ_SCANOUT_ACCEPTED = 0,
	/* No single fullscreen client owns this output. */
	AZ_SCANOUT_NO_CANDIDATE,
	/* A fullscreen client exists on this output but is not on screen -- its tag
	 * is not the visible one. Split from NO_CANDIDATE because the two look
	 * identical in a dump and are not the same problem: this one is answered by
	 * switching to the tag, and it misled the operator and me three times
	 * before it had its own name. */
	AZ_SCANOUT_NOT_VISIBLE,
	/* The `no-scanout` window rule. Kept because it is the operator's
	 * documented escape from a driver bug -- see the gamescope note below. */
	AZ_SCANOUT_RULE_DISABLED,
	AZ_SCANOUT_NO_BUFFER,
	/* wl_shm cannot be scanned out: the display controller reads from the
	 * GPU's own memory, and a shm buffer is a CPU mapping we upload from. */
	AZ_SCANOUT_NOT_DMABUF,
	/* The buffer does not cover the output exactly. Scaling it would be the
	 * composition we are trying to skip. */
	AZ_SCANOUT_GEOMETRY,
	AZ_SCANOUT_TRANSFORM_MISMATCH,
	/* Border, rounded corners, blur, shadow or opacity: the compositor owes
	 * this surface pixels that are not in its buffer. */
	AZ_SCANOUT_EFFECTS,
	/* The output carries a measured display profile in the encode pass. The
	 * scanout path has no encode pass to carry it. */
	AZ_SCANOUT_OUTPUT_ICC,
	/* The source's colour volume is not what the connector is presenting, so
	 * the compositor must map between them. This is the HDR case: a PQ buffer
	 * on an SDR output, or an SDR buffer on an HDR one. */
	AZ_SCANOUT_TONE_MAP_REQUIRED,
	/* A mode, enable or format change is in this commit. Legacy DRM will
	 * explode if a modeset carries a client buffer. */
	AZ_SCANOUT_MODESET_PENDING,
	/* The backend tested the state and said no -- a modifier the display
	 * controller cannot read, a plane constraint, a bandwidth limit. The one
	 * verdict that requires KMS to answer. */
	AZ_SCANOUT_KMS_REFUSED,
	/* A capture is running and privacy-shield is set on this window. The
	 * shield is COMPOSITED, and scanout does not composite. */
	AZ_SCANOUT_PRIVACY_SHIELD,
	/* THE FRAME PATH DID NOT ASK. Distinct from every refusal above, which are
	 * answers; this one means no question was put. An output whose last frame
	 * took a branch that never evaluates scanout must say so rather than
	 * report whatever the last evaluating frame concluded -- a stale verdict
	 * presented as current is how a diagnostic starts lying. */
	AZ_SCANOUT_NOT_EVALUATED,
	AZ_SCANOUT_VERDICT_COUNT,
};

static inline const char *az_scanout_verdict_name(enum az_scanout_verdict v) {
	switch (v) {
	case AZ_SCANOUT_ACCEPTED:            return "accepted";
	case AZ_SCANOUT_NO_CANDIDATE:        return "no-candidate";
	case AZ_SCANOUT_NOT_VISIBLE:         return "not-visible";
	case AZ_SCANOUT_RULE_DISABLED:       return "rule-disabled";
	case AZ_SCANOUT_NO_BUFFER:           return "no-buffer";
	case AZ_SCANOUT_NOT_DMABUF:          return "not-dmabuf";
	case AZ_SCANOUT_GEOMETRY:            return "geometry";
	case AZ_SCANOUT_TRANSFORM_MISMATCH:  return "transform-mismatch";
	case AZ_SCANOUT_EFFECTS:             return "effects-active";
	case AZ_SCANOUT_OUTPUT_ICC:          return "output-icc";
	case AZ_SCANOUT_TONE_MAP_REQUIRED:   return "tone-map-required";
	case AZ_SCANOUT_MODESET_PENDING:     return "modeset-pending";
	case AZ_SCANOUT_KMS_REFUSED:         return "kms-refused";
	case AZ_SCANOUT_PRIVACY_SHIELD:      return "privacy-shield";
	case AZ_SCANOUT_NOT_EVALUATED:       return "not-evaluated";
	case AZ_SCANOUT_VERDICT_COUNT:       break;
	}
	return "?";
}

/* The sentence a user should read. Deliberately says what to DO where there is
 * something to do, because "transform-mismatch" is a label and not an answer. */
static inline const char *az_scanout_verdict_why(enum az_scanout_verdict v) {
	switch (v) {
	case AZ_SCANOUT_ACCEPTED:
		return "the client's buffer went straight to the display";
	case AZ_SCANOUT_NO_CANDIDATE:
		return "no single fullscreen window owns this output";
	case AZ_SCANOUT_NOT_VISIBLE:
		return "a fullscreen window is on this output but its tag is not the "
		       "one being shown; switch to it and ask again";
	case AZ_SCANOUT_RULE_DISABLED:
		return "a no-scanout window rule forbids it for this client";
	case AZ_SCANOUT_NO_BUFFER:
		return "the client has not attached a buffer";
	case AZ_SCANOUT_NOT_DMABUF:
		return "the client committed shared memory, which a display "
		       "controller cannot read";
	case AZ_SCANOUT_GEOMETRY:
		return "the buffer does not cover the output exactly, so it would "
		       "have to be scaled";
	case AZ_SCANOUT_TRANSFORM_MISMATCH:
		return "the buffer's rotation does not match the output's";
	case AZ_SCANOUT_EFFECTS:
		return "the compositor owes this window pixels that are not in its "
		       "buffer (border, corners, blur, shadow or opacity)";
	case AZ_SCANOUT_OUTPUT_ICC:
		return "this output's colour is carried by the encode pass, and "
		       "scanout has no encode pass";
	case AZ_SCANOUT_TONE_MAP_REQUIRED:
		return "the source's colour volume differs from what the display is "
		       "presenting, so the compositor must map between them";
	case AZ_SCANOUT_MODESET_PENDING:
		return "this commit changes the mode, and a modeset must not carry a "
		       "client buffer";
	case AZ_SCANOUT_KMS_REFUSED:
		return "the display controller refused the buffer (modifier, plane "
		       "or bandwidth)";
	case AZ_SCANOUT_PRIVACY_SHIELD:
		return "a capture is running and privacy-shield is set on this window; "
		       "the shield is composited and scanout is not";
	case AZ_SCANOUT_NOT_EVALUATED:
		return "this frame took a path that does not consider scanout";
	case AZ_SCANOUT_VERDICT_COUNT:
		break;
	}
	return "?";
}

/*
 * What the verdict is decided from. Gathered by az_scanout_eligible() in the
 * order the verdict reads them, and only as far as it needs: a fact behind a
 * refusal that has already been decided is never read.
 */
struct az_scanout_facts {
	/* A mode, enable or format change in the commit. A property of the COMMIT
	 * rather than of any client, so it is asked first: a modeset carrying a
	 * client buffer is how legacy DRM explodes. */
	bool modeset_pending;
	/* The fullscreen window covering the output -- the same candidate the HDR
	 * metadata path forwards, so the two cannot be different windows. */
	bool has_candidate;
	/* No candidate, but a fullscreen window on a hidden tag: the common case
	 * when someone leaves a game to type a query about the game. */
	bool fullscreen_hidden;
	bool rule_disabled;
	/* A capture is running and the candidate is shielded. The shield is a
	 * composited rect, so scanning the client's buffer out would put the very
	 * content it hides on the display and into the capture reading it. */
	bool privacy_shield;
	/* A border on a fullscreen window: an invariant broken elsewhere, since
	 * fullscreen already turns borders, corners and shadows off. */
	bool border;
	/* Opacity survives fullscreen: a translucent window is composited
	 * against what is behind it, and its own buffer is not that composite. */
	float opacity;
	bool has_buffer;
	bool dmabuf;
	/* The buffer must be the output's own pixels, one for one. */
	bool transform_matches;
	bool size_matches;
	/* The encode pass carries the output's profile, and scanout has none. A
	 * LOADED profile is not this: under HDR it is inert (D3). */
	bool output_icc;
	/* The source's declared colour must equal what the connector presents. */
	bool source_hdr;
	bool output_hdr;
};

static inline enum az_scanout_verdict az_scanout_verdict_of(
		const struct az_scanout_facts *f) {
	if (f->modeset_pending) {
		return AZ_SCANOUT_MODESET_PENDING;
	}
	if (!f->has_candidate) {
		return f->fullscreen_hidden ? AZ_SCANOUT_NOT_VISIBLE
			: AZ_SCANOUT_NO_CANDIDATE;
	}
	if (f->rule_disabled) {
		return AZ_SCANOUT_RULE_DISABLED;
	}
	if (f->privacy_shield) {
		return AZ_SCANOUT_PRIVACY_SHIELD;
	}
	if (f->border || (f->opacity > 0.0f && f->opacity < 1.0f)) {
		return AZ_SCANOUT_EFFECTS;
	}
	if (!f->has_buffer) {
		return AZ_SCANOUT_NO_BUFFER;
	}
	if (!f->dmabuf) {
		return AZ_SCANOUT_NOT_DMABUF;
	}
	if (!f->transform_matches) {
		return AZ_SCANOUT_TRANSFORM_MISMATCH;
	}
	if (!f->size_matches) {
		return AZ_SCANOUT_GEOMETRY;
	}
	if (f->output_icc) {
		return AZ_SCANOUT_OUTPUT_ICC;
	}
	if (f->source_hdr != f->output_hdr) {
		return AZ_SCANOUT_TONE_MAP_REQUIRED;
	}
	return AZ_SCANOUT_ACCEPTED;
}

#endif /* AZ_SCANOUT_VERDICT_H */
