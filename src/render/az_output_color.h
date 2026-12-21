/*
 * az_output_color -- how scene values LEAVE the scene, per output. Contract
 * C3, ADR-012/007/008/010/011.
 *
 * The other half of the pipeline from az_lum.h, and the split between them is
 * the invariant: a luminance domain says nothing about a display, and this
 * struct says nothing about a source. A window straddling DP-1 (HDR) and
 * HDMI-A-1 (SDR) is one scene intent rendered twice, with the same domains and
 * two of these.
 *
 * DERIVED ON OUTPUT-STATE CHANGE, NEVER PER FRAME. Every field is a function
 * of things that change on hotplug, on a monitor rule, on a config reload, or
 * when HDR is toggled -- and of nothing else. `path` in particular must not
 * change within a frame: it decides which attachment composition targets, and
 * a frame that changed its mind halfway would have written half its pixels to
 * the wrong buffer in the wrong encoding.
 *
 * NO VULKAN IN HERE. Path B needs a working intermediate image; that handle
 * lives renderer-side, keyed by output (contract C6), deliberately NOT in this
 * struct. Keeping it out is what lets the whole decision table be a unit test
 * with no device -- and the decision table is where the bugs are, not in the
 * image allocation.
 */
#ifndef AZ_OUTPUT_COLOR_H
#define AZ_OUTPUT_COLOR_H

#include <stdbool.h>
#include <stdint.h>

/* The panel preferences and content identity of one output commit. */
struct az_display_color {
	bool hdr;
	float max_luminance, min_luminance, max_fall;
	uint64_t content_identity;
};

#include "render/az_lum.h"
#include "render/color/az_color.h"
#include "render/color/az_icc.h"

/*
 * ADR-001's two paths, plus the refusal.
 *
 * A  the output's render format is 8-bit sRGB, it has no image description and
 *    no ICC transform, and its scanout buffer's modifier can carry a mutable
 *    _SRGB view. Composition blends scene-linearly straight into the scanout
 *    buffer through that view: the hardware decodes on sample and encodes on
 *    write, so linear compositing costs zero extra passes and zero extra bytes
 *    over what AVK does today. Storage stays 8-bit sRGB-coded -- the same
 *    quantisation as today, neither better nor worse.
 *
 * B  everything else AVK can drive: HDR10/PQ, 10-bit SDR, and any Path-A
 *    candidate whose _SRGB view probe failed. Composition renders into a
 *    persistent whole-output working image and one damage-scissored encode
 *    pass writes the scanout buffer.
 *
 * REFUSE  AVK will not drive this output. There is no second renderer to hand
 *    it to -- the refusal is fatal at the frame, named -- so this is a state of
 *    this struct rather than a NULL because "which outputs did AVK refuse and
 *    why" is a question worth being able to answer from one place.
 */
enum az_output_path {
	AZ_OUTPUT_PATH_A_DIRECT_SRGB = 0,
	AZ_OUTPUT_PATH_B_ENCODE,
	AZ_OUTPUT_PATH_REFUSE,
};

/* For logs and test output. Not a parser: nothing reads these back. */
static inline const char *az_output_path_name(enum az_output_path p) {
	switch (p) {
	case AZ_OUTPUT_PATH_A_DIRECT_SRGB: return "A-direct-srgb";
	case AZ_OUTPUT_PATH_B_ENCODE:      return "B-encode";
	case AZ_OUTPUT_PATH_REFUSE:        return "refuse";
	}
	return "?";
}

/* wlroots' default when a display declares no peak (frog-color-management.h:211
 * uses the same number). Only ever consulted for an HDR output. */
#define AZ_HDR_DEFAULT_PEAK_NITS 1000.0f

/*
 * What the compositor knows about an output, in plain values -- same rule as
 * az_lum_source_desc: no wlroots types, so the decision table is testable
 * without a compositor.
 *
 * bits_per_channel  8 or 10. The quantum the encode pass dithers against, and
 *                   half of the path decision.
 * hdr               the output is presenting an HDR image description.
 * has_icc           an ICC profile is configured for this output. M5 refused
 *                   every such output; M6B/G2 absorbs the matrix-shaper ones
 *                   through the encode pass and still refuses the rest, which
 *                   is why `icc_shaper` below is a separate field rather than
 *                   this one carrying both answers.
 * hdr_max_nits      the panel's peak, cd/m2. 0 = unstated -> 1000.
 * scene_ref_nits    the SCENE's reference (ADR-003), cached here because the
 *                   encode pass needs it on the push constants. It is a scene
 *                   property that happens to be read per output, NOT a
 *                   per-output setting: two outputs disagreeing about what a
 *                   nit of scene 1.0 means would split a straddling window.
 * sdr_saturation    the existing global control. 0 or 1 = untouched.
 * scanout_srgb_view_ok  the C5 probe: can this output's scanout buffer be
 *                   created MUTABLE with an _SRGB view usable as a colour
 *                   attachment, for the modifier KMS actually chose? False
 *                   costs Path A and nothing else.
 */
struct az_output_desc {
	int bits_per_channel;
	bool hdr;
	bool has_icc;
	float hdr_max_nits;
	float scene_ref_nits;
	float sdr_saturation;
	/*
	 * THE OPERATOR'S LOOK, applied in Oklab by the encode pass (az_look).
	 *
	 * Deliberately NOT beside sdr_saturation in meaning, though they sit
	 * beside each other here. sdr_saturation is a gamut-conversion control
	 * that exists only where scene BT.709 is being stretched to BT.2020, and
	 * both SDR branches below exclude it for a stated reason. These two are a
	 * LOOK: they change the image before any of that, so they apply wherever
	 * an encode pass runs -- profiled or not, HDR or not -- and an output that
	 * would otherwise take Path A is moved to Path B to get one, because Path
	 * A has no pass to put them in.
	 *
	 * Neutral is 1.0 or 0.0 for chroma and 0.0 for black. Zero being neutral
	 * for a MULTIPLIER is the same convention sdr_saturation uses next door,
	 * and it exists so a zeroed config field cannot read as "remove all
	 * colour" -- the ecalloc-zero trap this tree has been bitten by twice.
	 */
	float look_chroma;
	float look_black;
	bool scanout_srgb_view_ok;
	/*
	 * M6B/G2. The profile REDUCED TO A FORM THE ENCODE PASS CAN APPLY, or NULL.
	 *
	 * Separate from `has_icc` because the two answer different questions and
	 * their disagreement is the whole of D2's refusal: `has_icc` is "the
	 * operator configured a profile", this is "and AVK can carry it". A cLUT
	 * profile sets the first and not the second, and the output is REFUSED.
	 *
	 * NULL WHENEVER AVK IS NOT GOING TO DRIVE THE OUTPUT, which the caller
	 * enforces. That is not a redundancy with az_output_may_drive() below: this
	 * struct decides what the picture IS, and offering a curve for an output
	 * that will be refused would describe a picture nothing is going to draw.
	 */
	const struct az_icc_shaper *icc_shaper;
	/*
	 * M6C. The SAME profile in the form that does not reduce -- a 3D table --
	 * or NULL. Offered only when `icc_shaper` is NULL: a profile that reduces
	 * to a matrix and a curve is carried that way, and the two forms are not
	 * alternatives to choose between per frame (see az_icc.h for why the
	 * cheaper, better-resolved form wins whenever it exists).
	 *
	 * Its presence is what turns D2's old refusal into Path B. NULL WHENEVER
	 * AVK IS NOT GOING TO DRIVE THE OUTPUT, exactly as `icc_shaper` is and for
	 * exactly the same reason.
	 */
	const struct az_icc_clut *icc_clut;
};

/*
 * THE PER-OUTPUT HALF OF THE PIPELINE.
 *
 * matrix      scene primaries -> output primaries, composed with the
 *             saturation matrix. Row-major, y = M x, like everything else in
 *             this project. Identity on SDR outputs.
 * ref_nits    the resolved scene reference (never 0).
 * peak_scene  the output's ceiling IN SCENE UNITS: the tone map's asymptote.
 *             Exactly 1.0 on an SDR output, by definition -- an SDR display
 *             cannot show anything above SDR white, which is what SDR white
 *             means.
 * dither_q    the ENCODE PASS's dither amplitude, peak-to-peak, in electrical
 *             units. 0 on Path A, and that zero is not an omission: Path A has
 *             no encode pass, so there is no composed electrical value to
 *             perturb. Path A keeps M4D's shadow-local dither, unchanged,
 *             including its documented limitation (ADR-011).
 */
struct az_output_color_state {
	enum az_output_path path;
	enum az_tf encode_tf;
	float matrix[9];
	float ref_nits;
	float peak_scene;
	float dither_q;
	/* Carried through unchanged from the desc: the look is not a function of
	 * the path, and every path that has an encode pass applies it. */
	float look_chroma;
	float look_black;
};

/*
 * Is a look configured at all?
 *
 * One predicate, because three places ask -- the state copy, the Path A/B
 * decision, and the shader's own early-out -- and a look that the decision
 * table thinks is present while the shader treats it as neutral would cost an
 * encode pass to change nothing.
 */
static inline bool az_output_look_active(float chroma, float black) {
	return (chroma > 0.0f && chroma != 1.0f) || (black > 0.0f && black < 1.0f);
}

static inline void az_output_color_set_identity(float m[9]) {
	for (int i = 0; i < 9; i++) {
		m[i] = AZ_MAT_IDENTITY[i];
	}
}

/*
 * THE DERIVATION. Pure, a few microseconds of matrix arithmetic, run when an
 * output's state changes.
 *
 * The order of the tests is the decision table of ADR-001, and it is written
 * most-restrictive-first so that no combination falls through two of them:
 *
 *   HDR             -> B, PQ       always B; PQ is an output encoding only, and
 *                                  a profile on an HDR output is inert (D3)
 *   ICC + shaper    -> B, LUT1D    the display's own measured curve (G2)
 *   ICC + clut      -> B, CLUT3D   the profiles that do not reduce (M6C)
 *   ICC, neither    -> REFUSE      unreadable, or refused before either form
 *                                  could be built
 *   10-bit SDR      -> B, sRGB     no hardware encode at 10 bits
 *   8-bit, probed   -> A, sRGB     hardware decode and encode, free
 *   8-bit, no view  -> B, sRGB     the probe's only consequence
 */
static inline struct az_output_color_state
az_output_color_derive(const struct az_output_desc *o) {
	struct az_output_color_state s;
	s.path = AZ_OUTPUT_PATH_REFUSE;
	s.encode_tf = AZ_TF_SRGB;
	az_output_color_set_identity(s.matrix);
	s.ref_nits = az_lum_ref_nits(o != NULL ? o->scene_ref_nits : 0.0f);
	s.peak_scene = 1.0f;
	s.dither_q = 0.0f;
	if (o == NULL) {
		return s;
	}

	/* One code (1/255 or 1/1023) peak-to-peak, per ADR-011. Computed from the
	 * depth rather than switched on it, so a future 12-bit output is not a
	 * silent zero. */
	const int bpc = o->bits_per_channel > 0 ? o->bits_per_channel : 8;
	const float quantum = 1.0f / (float)((1u << bpc) - 1u);

	/* Before every branch below, because the look is orthogonal to all of
	 * them: each returns its own path, and each of those paths has an encode
	 * pass that must be told. The one path that does not is Path A, and the
	 * bottom of this function moves an output off it rather than dropping the
	 * look silently. */
	s.look_chroma = o->look_chroma;
	s.look_black = o->look_black;
	const bool look = az_output_look_active(o->look_chroma, o->look_black);

	/*
	 * ── M6B/D3: hdr IS DECIDED BEFORE has_icc, AND THAT IS THE POINT ──────
	 *
	 * This test used to sit above, returning FALLBACK for any profiled output
	 * before `hdr` was ever read. The consequence was concrete and lived in
	 * the operator's own monitors.kdl, commented out with a note that the
	 * display IS calibrated: restoring
	 *
	 *     icc-profile "/home/ralf/FI32U.icm"; hdr 1;
	 *
	 * took DP-1 off AVK entirely -- not just losing the profile, losing HDR
	 * and the renderer with it.
	 *
	 * An HDR output is already colour-managed by the connector: it presents
	 * its own image description and the sink applies it. Layering a profile's
	 * SDR characterisation on top of that would apply TWO transforms, which is
	 * the same error `az_output_color_transform` already refuses. So on an HDR
	 * output the profile is INERT -- deliberately, once, with a log line --
	 * rather than a reason to abandon the output.
	 *
	 * On an SDR output the profile is exactly what the encode pass is for, and
	 * that is D2/D4's work; until the matrix-shaper ingest lands, an SDR
	 * profiled output keeps today's FALLBACK behaviour rather than silently
	 * rendering unmanaged colour on a display someone calibrated.
	 */
	if (o->hdr) {
		s.path = AZ_OUTPUT_PATH_B_ENCODE;
		s.encode_tf = AZ_TF_PQ;
		s.dither_q = quantum;
		/* ADR-003: the ceiling in scene units. A 1000-nit panel at the 203
		 * default is 4.926 -- so SDR white sits at a fifth of the panel's
		 * peak, which is the headroom HDR is for. */
		float peak_nits =
			o->hdr_max_nits > 0.0f ? o->hdr_max_nits : AZ_HDR_DEFAULT_PEAK_NITS;
		s.peak_scene = peak_nits / s.ref_nits;
		/* ADR-008 step 3's matrix, composed exactly as scenefx composes it
		 * (wlr_scene.c:4104-4126): primaries first, saturation on the right,
		 * so the saturation acts on SCENE-primaries values before the gamut
		 * conversion. Composing them the other way round desaturates toward
		 * BT.2020's luma axis instead of BT.709's, which is a different
		 * colour and a plausible-looking picture. */
		if (o->sdr_saturation > 0.0f && o->sdr_saturation != 1.0f) {
			float sat[9];
			az_mat_saturation(o->sdr_saturation, sat);
			az_mat_mul(AZ_MAT_709_TO_2020, sat, s.matrix);
		} else {
			for (int i = 0; i < 9; i++) {
				s.matrix[i] = AZ_MAT_709_TO_2020[i];
			}
		}
		return s;
	}

	if (o->has_icc) {
		/*
		 * ── M6B/G2: SDR + A PROFILE AVK CAN CARRY IS PATH B ───────────────
		 *
		 * The encode pass already applies a 3x3 and a transfer function per
		 * output -- that is what it does for HDR -- so a matrix-shaper profile
		 * costs it nothing it was not already doing. The matrix becomes the
		 * profile's (scene BT.709 linear -> device linear, chromatically
		 * adapted) and the curve becomes the display's measured one instead of
		 * the sRGB analytic.
		 *
		 * peak_scene stays exactly 1.0 and dither_q stays one output code:
		 * neither is a colour-management question. An SDR display cannot show
		 * anything above SDR white whether or not it is characterised.
		 */
		if (o->icc_shaper != NULL) {
			s.path = AZ_OUTPUT_PATH_B_ENCODE;
			s.encode_tf = AZ_TF_LUT1D;
			for (int i = 0; i < 9; i++) {
				s.matrix[i] = o->icc_shaper->matrix[i];
			}
			s.peak_scene = 1.0f;
			s.dither_q = quantum;
			/*
			 * sdr_saturation is NOT composed in here, and the omission is the
			 * decision. On the HDR path it exists because scene BT.709 is being
			 * stretched to BT.2020 and the operator may want that pulled back;
			 * here the operator has supplied a MEASUREMENT of their display,
			 * and multiplying a measurement by a taste control produces output
			 * that is neither characterised nor honestly uncharacterised.
			 */
			return s;
		}
		/*
		 * ── M6C: A PROFILE THAT DOES NOT REDUCE IS A TABLE, NOT A REFUSAL ─
		 *
		 * This branch used to be the end of the line -- refuse, and SceneFX
		 * drove the output with the profile still applied by somebody. That was
		 * true and safe for as long as there WAS a somebody. With SceneFX gone
		 * a refusal is an abort, so an operator who profiles their display with
		 * a colorimeter -- which produces a cLUT profile, that being the whole
		 * point of measuring rather than assuming -- could not start the
		 * compositor at all.
		 *
		 * THE MATRIX IS THE IDENTITY, AND THAT IS THE LOAD-BEARING LINE.
		 *
		 * The cube already contains the colorant transform: its input axis is
		 * scene-linear BT.709 and its output is device code (az_icc.h). Filling
		 * this matrix with the profile's 709->device would apply the gamut
		 * conversion twice -- once here and once inside the table -- and produce
		 * a picture that is wrong in exactly the way a calibrated display is
		 * supposed to fix. The encode pass reads this field unconditionally, so
		 * the identity is a value it must be given rather than a step it skips.
		 *
		 * peak_scene and dither_q are the shaper path's, for the shaper path's
		 * reasons, and sdr_saturation is left out for the shaper path's reason
		 * too: a taste control multiplied into a measurement produces output
		 * that is neither characterised nor honestly uncharacterised.
		 */
		if (o->icc_clut != NULL) {
			s.path = AZ_OUTPUT_PATH_B_ENCODE;
			s.encode_tf = AZ_TF_CLUT3D;
			az_output_color_set_identity(s.matrix);
			s.peak_scene = 1.0f;
			s.dither_q = quantum;
			return s;
		}
		/*
		 * Neither form could be built -- an unreadable file, or one refused
		 * before either reduction was attempted. Refuse the output: rendering a
		 * calibrated display's colour UNMANAGED would be worse, because the
		 * operator asked for characterised output and would get uncharacterised
		 * output that looks plausible.
		 */
		s.path = AZ_OUTPUT_PATH_REFUSE;
		s.encode_tf = AZ_TF_SRGB;
		az_output_color_set_identity(s.matrix);
		s.peak_scene = 1.0f;
		s.dither_q = 0.0f;
		return s;
	}

	/* SDR from here down. peak_scene is exactly 1.0 and the matrix is exactly
	 * the identity -- the scene's primaries ARE the output's (ADR-002), so
	 * there is nothing to convert and sdr_saturation has no colour-managed
	 * output to act on. */
	s.encode_tf = AZ_TF_SRGB;
	s.peak_scene = 1.0f;
	/*
	 * A LOOK IS A REASON TO ENCODE, exactly as >8bpc is.
	 *
	 * Path A hands the scanout buffer an _SRGB view and lets the hardware do
	 * the transfer function; there is no pass, so there is nowhere to apply a
	 * chroma gain. Without this an 8-bit output would accept the setting in
	 * its config, report it back over IPC, and render as though it were unset
	 * -- which is the failure the operator had just been bitten by from the
	 * other direction, sdr_saturation going quiet when an output left HDR.
	 * The cost is one full-screen pass and the dither that comes with it.
	 */
	if (bpc > 8 || !o->scanout_srgb_view_ok || look) {
		s.path = AZ_OUTPUT_PATH_B_ENCODE;
		s.dither_q = quantum;
		return s;
	}
	s.path = AZ_OUTPUT_PATH_A_DIRECT_SRGB;
	s.dither_q = 0.0f; /* no encode pass to dither in; see the struct */
	return s;
}

/* Whether the encode pass carries the output's ICC profile: the one test of
 * "is a profile applied", which a loaded profile is not (D3). */
static inline bool az_output_color_carries_icc(
		const struct az_output_color_state *s) {
	return s->encode_tf == AZ_TF_LUT1D || s->encode_tf == AZ_TF_CLUT3D;
}

/*
 * ── MAY AVK DRIVE THIS OUTPUT? (M5.6) ─────────────────────────────────────
 *
 * The refusal this replaces was one condition covering two unrelated things:
 *
 *     color_transform != NULL || output->image_description != NULL
 *
 * and only the second may be lifted. They are different questions:
 *
 *   an uncarried ICC profile   configured, not carried by the encode pass
 *                              (az_output_color_carries_icc()), and not made
 *                              inert by an image description. M6B/G2 and M6C
 *                              between them absorbed both profile forms, so a
 *                              profile reaching here has no owner, and showing
 *                              it uncharacterised on a measured display is
 *                              worse than refusing.
 *
 *   an image description       means the output is presenting HDR. AVK can now
 *                              drive that -- but ONLY through the C6 encode
 *                              pass, because the scan-out buffer is PQ-encoded
 *                              BT.2020 and compositing into it without the pass
 *                              writes scene-linear values as though they were
 *                              already electrical.
 *
 * THE INTERLOCK IS THE POINT. An HDR output accepted while the encode pass is
 * not going to run is far worse than an HDR output refused: refusing is loud,
 * accepting costs a wrong picture on the one content type the user turned HDR
 * on for. So acceptance requires the encode pass to be reachable
 * -- both C3 choosing Path B and the pass being enabled in this session.
 *
 * Pure, and separate from az_avk.h, so the decision table is a unit test rather
 * than something only a real HDR display can exercise.
 */
static inline bool az_output_may_drive(const struct az_output_color_state *s,
		bool has_image_description, bool icc_uncarried,
		bool encode_pass_enabled) {
	if (s == NULL) {
		return false;
	}
	/* A profile nothing is applying; or a state that has
	 * already said AVK is not driving this output. */
	if (icc_uncarried || s->path == AZ_OUTPUT_PATH_REFUSE) {
		return false;
	}
	if (has_image_description) {
		/* Every HDR output is Path B by ADR-008, so a state that says anything
		 * else here is either stale or a derivation bug, and both are reasons
		 * to refuse rather than to guess. */
		if (s->path != AZ_OUTPUT_PATH_B_ENCODE || s->encode_tf != AZ_TF_PQ) {
			return false;
		}
		return encode_pass_enabled;
	}
	/*
	 * ── M6B/G2: A MEASURED CURVE NEEDS THE PASS THAT APPLIES IT ───────────
	 *
	 * The same interlock as HDR above and for the same reason. LUT1D says the
	 * output's picture is defined by a table only the encode pass can sample;
	 * accepting the output with the pass switched off would composite straight
	 * into the scan-out buffer with no profile applied at all, because C3 took
	 * the output off REFUSE to say AVK would handle it. Refusing here is what
	 * keeps a measured display from being shown uncharacterised.
	 *
	 * M6C: CLUT3D is the same sentence with a bigger table. The two forms
	 * differ in what the encode pass samples and in nothing else that matters
	 * here, so they are one branch rather than two that could drift apart.
	 */
	if (az_output_color_carries_icc(s)) {
		return s->path == AZ_OUTPUT_PATH_B_ENCODE && encode_pass_enabled;
	}
	/*
	 * SDR. Path A and Path B are both fine, and so is neither: an SDR output
	 * whose encode pass is disabled composites straight into its own buffer in
	 * its own encoding, which is what every version before M5 did and is not
	 * wrong -- only un-colour-managed.
	 */
	return true;
}

#endif /* AZ_OUTPUT_COLOR_H */
