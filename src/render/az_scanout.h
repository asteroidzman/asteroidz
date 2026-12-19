#ifndef AZ_SCANOUT_H
#define AZ_SCANOUT_H

/*
 * ── DIRECT SCANOUT, AND WHY IT DID NOT HAPPEN ─────────────────────────────
 *
 * M13B. Handing a client's buffer straight to the display, with no composition
 * pass at all: no read of the client's pixels, no write of ours, no GPU work
 * for a frame that would have been a copy. For a fullscreen game at 4K144 that
 * is the difference between the compositor costing something and costing
 * nothing.
 *
 * The scene graph's own scanout attempt went with the scene absorption: every
 * frame goes through az_output_build_frame(), so the decision is derived here
 * from the compositor's state, in AVK's own frame seam.
 *
 * ── EVERY REFUSAL HAS A NAME ──────────────────────────────────────────────
 *
 * The scene version returned SCANOUT_INELIGIBLE from eleven different places.
 * That is the failure this milestone exists to fix: "why is my game not
 * scanning out" is unanswerable when every answer is the same constant. Each
 * rejection here carries a reason, and the reason is what the inspector prints.
 *
 * ── WHAT IS DELIBERATELY REFUSED ──────────────────────────────────────────
 *
 * Composition is not bypassed unless the result is provably identical. Anything
 * the compositor would have DONE to those pixels -- a border, a rounded corner,
 * blur, a shadow, opacity, a tone map, an ICC transform -- means the scanned
 * buffer is not what the user should see, so scanout is refused rather than
 * approximated. A faster wrong frame is still wrong.
 */

#include "az_scanout_verdict.h"

/*
 * ── ELIGIBILITY, WITHOUT TOUCHING KMS ─────────────────────────────────────
 *
 * Everything decidable from compositor state: the facts gathered here, the
 * decision az_scanout_verdict_of()'s. The one verdict this cannot reach is
 * KMS_REFUSED, which needs a test commit -- so the inspector can call this on
 * any surface at any time, for free, and get every answer but that one.
 *
 * `out_c` receives the candidate when there is one, so a caller that goes on to
 * attempt the scanout does not resolve it twice.
 */
static inline enum az_scanout_verdict az_scanout_eligible(Monitor *m,
		const struct wlr_output_state *state, Client **out_c) {
	if (out_c != NULL) {
		*out_c = NULL;
	}
	if (m == NULL || m->wlr_output == NULL) {
		return AZ_SCANOUT_NO_CANDIDATE;
	}
	struct az_scanout_facts f = {
		.modeset_pending = state != NULL && (state->committed
			& (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED
				| WLR_OUTPUT_STATE_RENDER_FORMAT)),
	};
	if (f.modeset_pending) {
		return az_scanout_verdict_of(&f);
	}
	Client *c = mon_hdr_scanout_candidate(m);
	f.has_candidate = c != NULL;
	if (c == NULL) {
		/* mon_hdr_scanout_candidate() requires VISIBLEON, so a fullscreen
		 * window on a hidden tag arrives here like no window at all. */
		Client *fc;
		wl_list_for_each(fc, &clients, link) {
			if (fc->isfullscreen && !fc->isminimized && !fc->iskilling
					&& fc->mon == m) {
				f.fullscreen_hidden = true;
				break;
			}
		}
		return az_scanout_verdict_of(&f);
	}
	if (out_c != NULL) {
		*out_c = c;
	}
	f.rule_disabled = c->noscanout;
	f.privacy_shield = active_capture_count > 0 && c->privacy_shield;
	f.border = c->bw > 0;
	f.opacity = c == focustop(m) ? c->focused_opacity : c->unfocused_opacity;

	struct wlr_surface *surface = client_surface(c);
	struct wlr_buffer *buf = surface != NULL ? az_surface_buffer(surface) : NULL;
	f.has_buffer = buf != NULL;
	struct wlr_dmabuf_attributes dmabuf;
	f.dmabuf = buf != NULL && wlr_buffer_get_dmabuf(buf, &dmabuf);
	if (f.dmabuf) {
		f.transform_matches =
			surface->current.transform == m->wlr_output->transform;
		int ow = 0, oh = 0;
		wlr_output_transformed_resolution(m->wlr_output, &ow, &oh);
		f.size_matches = buf->width == ow && buf->height == oh;
		f.output_icc = az_output_color_carries_icc(&m->color_state);
		const struct az_lum_source_desc sd = az_source_desc_of_surface(surface);
		f.source_hdr = sd.tagged && az_lum_tf_is_hdr(sd.tf);
		f.output_hdr = m->hdr > 0;
	}
	return az_scanout_verdict_of(&f);
}

/*
 * Store an EVALUATED verdict and notice when it moves.
 *
 * Two callers -- the composited path and the torn one -- and they must agree,
 * because a display that alternates between them is exactly the thing this
 * exists to catch. Entering and leaving scanout reconfigures the plane each
 * time; on an HDR output it also moves the colour pipeline between the encode
 * pass and the connector, and neither shows up in a single-instant dump.
 *
 * Logged by decade rather than per change: if the verdict is oscillating, one
 * line per frame would be the flood and the counter is the measurement.
 */
static inline void az_scanout_record_verdict(Monitor *m,
		enum az_scanout_verdict sv) {
	m->pres.scanout_verdict = (int32_t)sv;
	if ((int32_t)sv == m->pres.scanout_last_eval) {
		return;
	}
	m->pres.scanout_changes++;
	if (az_log_decade(m->pres.scanout_changes)) {
		wlr_log(WLR_DEBUG, "scanout: %s %s -> %s (%" PRIu64 " changes)",
			m->wlr_output->name,
			az_scanout_verdict_name(
				(enum az_scanout_verdict)m->pres.scanout_last_eval),
			az_scanout_verdict_name(sv), m->pres.scanout_changes);
	}
	m->pres.scanout_last_eval = (int32_t)sv;
}

/*
 * ── THE ATTEMPT ───────────────────────────────────────────────────────────
 *
 * Builds a candidate state, asks the backend, and on success leaves the
 * client's buffer in `state` for the caller to commit. Returns false with a
 * verdict otherwise, and `state` is untouched in that case -- the caller
 * composites exactly as before, so a refusal costs one test and nothing else.
 *
 * ── THE ACQUIRE FENCE IS NOT OPTIONAL ─────────────────────────────────────
 *
 * This is the bug that produced RGB noise across gamescope's window on this
 * machine, diagnosed as "a missing explicit-sync race in direct scanout" and
 * worked around with a per-app no-scanout rule. Composition reads the client's
 * buffer through AVK, which waits on the acquire point; scanout hands the
 * buffer to the DISPLAY, which waits on nothing unless told to. Without the
 * wait timeline the display can scan a buffer the client's GPU work has not
 * finished writing -- and what that looks like is exactly the noise that was
 * seen.
 *
 * So a client that speaks linux-drm-syncobj gets its acquire point attached to
 * the commit. A client that does not speaks implicit sync, where the kernel
 * carries the dependency on the buffer itself and the display honours it.
 *
 * ── AND NEITHER IS THE RELEASE ────────────────────────────────────────────
 *
 * The acquire half shipped alone, and the other direction was missing for as
 * long. The COMPOSITION path has always registered a release point per sampled
 * surface (az_avk.h, "the release direction is asked for whether or not there
 * was anything to wait on") with its reason written out: without it wlroots
 * signals the release at the client's NEXT COMMIT, gated by nothing, so a
 * client is told its buffer is free while something is still reading it.
 *
 * Scanout skipped that entirely. The scene's own scanout does it -- it sets a
 * signal timeline on the flip and emits a sample event that adds the release
 * point and marks the surface scanned-out for presentation feedback -- but
 * this path builds its own state and never goes through the scene, so a
 * directly scanned-out buffer got a release from nowhere and a presentation
 * feedback that never said it reached the plane.
 *
 * The release point is handed back rather than registered here, and
 * az_scanout_notify_scanned_out() registers it only once a commit has LANDED.
 * The tearing path can abandon a built state without committing -- a torn flip
 * of a buffer already on the plane is skipped -- and a release point registered
 * against a flip that never happened tells the client its buffer is free while
 * the display is still scanning it.
 */
struct az_scanout_release {
	struct wlr_drm_syncobj_timeline *timeline;   /* NULL: nothing to register */
	uint64_t point;
	struct wlr_surface *surface;
};

static inline bool az_scanout_try(Monitor *m, struct wlr_output_state *state,
		enum az_scanout_verdict *out_why,
		struct az_scanout_release *out_release) {
	Client *c = NULL;
	enum az_scanout_verdict why = az_scanout_eligible(m, state, &c);
	if (why != AZ_SCANOUT_ACCEPTED) {
		if (out_why != NULL) {
			*out_why = why;
		}
		return false;
	}

	struct wlr_surface *surface = client_surface(c);
	struct wlr_buffer *buf = az_surface_buffer(surface);

	struct wlr_output_state pending;
	wlr_output_state_init(&pending);
	if (!wlr_output_state_copy(&pending, state)) {
		wlr_output_state_finish(&pending);
		if (out_why != NULL) {
			*out_why = AZ_SCANOUT_KMS_REFUSED;
		}
		return false;
	}

	wlr_output_state_set_buffer(&pending, buf);

	/* See above: without this the display can scan a half-written frame. */
	struct wlr_linux_drm_syncobj_surface_v1_state *sync =
		wlr_linux_drm_syncobj_v1_get_surface_state(surface);
	if (sync != NULL && sync->acquire_timeline != NULL) {
		wlr_output_state_set_wait_timeline(&pending, sync->acquire_timeline,
			sync->acquire_point);
	}

	/* The release direction, matching what the scene does on its own scanout:
	 * the flip signals the output's timeline, and that same point is what the
	 * client is later told its buffer was freed at. */
	struct wlr_drm_syncobj_timeline *rel_timeline = NULL;
	uint64_t rel_point = 0;
	rel_timeline = wlr_scene_output_next_release_point(m->scene_output,
		&rel_point);
	if (rel_timeline != NULL) {
		wlr_output_state_set_signal_timeline(&pending, rel_timeline, rel_point);
	}

	if (!wlr_output_test_state(m->wlr_output, &pending)) {
		wlr_output_state_finish(&pending);
		if (out_why != NULL) {
			*out_why = AZ_SCANOUT_KMS_REFUSED;
		}
		return false;
	}

	if (out_release != NULL) {
		out_release->timeline = rel_timeline;
		out_release->point = rel_point;
		out_release->surface = surface;
	}
	wlr_output_state_copy(state, &pending);
	wlr_output_state_finish(&pending);
	if (out_why != NULL) {
		*out_why = AZ_SCANOUT_ACCEPTED;
	}
	return true;
}

/* Register the client release only after the backend accepted the buffer.
 * Presentation feedback is sampled before committing by az_output.h. */
static inline void az_scanout_notify_scanned_out(Monitor *m,
		const struct az_scanout_release *rel) {
	if (m == NULL || rel == NULL || rel->surface == NULL) {
		return;
	}

	if (rel->timeline == NULL) {
		return;   /* no output timeline: implicit sync carries the release */
	}
	struct wlr_linux_drm_syncobj_surface_v1_state *sync =
		wlr_linux_drm_syncobj_v1_get_surface_state(rel->surface);
	if (sync == NULL) {
		return;   /* client does not speak explicit sync */
	}
	wlr_linux_drm_syncobj_v1_state_add_release_point(sync, rel->timeline,
		rel->point, wl_display_get_event_loop(dpy));
}

#endif /* AZ_SCANOUT_H */
