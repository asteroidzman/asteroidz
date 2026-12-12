#ifndef AZ_OUTPUT_H
#define AZ_OUTPUT_H

struct az_frame_options {
	struct wlr_color_transform *color_transform;
};

/* Feedback is owned from sampling until the matching output presentation.
 * Surface lifetime is independent: wlroots owns the feedback resources. */
struct az_output_feedback {
	struct wl_list link;
	struct wlr_presentation_feedback *feedback;
	uint32_t commit_seq;
	bool committed;
	bool zero_copy;
};

static void az_output_sample_surface(Monitor *m, struct wlr_surface *surface,
		bool zero_copy) {
	struct wlr_presentation_feedback *feedback =
		wlr_presentation_surface_sampled(surface);
	if (feedback == NULL)
		return;
	struct az_output_feedback *sample = calloc(1, sizeof(*sample));
	if (sample == NULL) {
		wlr_presentation_feedback_destroy(feedback);
		return;
	}
	sample->feedback = feedback;
	sample->zero_copy = zero_copy;
	wl_list_insert(m->presentation_feedback.prev, &sample->link);
}

static void az_output_feedback_discard(Monitor *m, bool all) {
	struct az_output_feedback *sample, *tmp;
	wl_list_for_each_safe(sample, tmp, &m->presentation_feedback, link) {
		if (!all && sample->committed)
			continue;
		wl_list_remove(&sample->link);
		wlr_presentation_feedback_destroy(sample->feedback);
		free(sample);
	}
}

static void az_output_feedback_present(Monitor *m,
		const struct wlr_output_event_present *event) {
	struct az_output_feedback *sample, *tmp;
	wl_list_for_each_safe(sample, tmp, &m->presentation_feedback, link) {
		if (!sample->committed || sample->commit_seq != event->commit_seq)
			continue;
		if (event->presented) {
			struct wlr_presentation_event presented;
			wlr_presentation_event_from_output(&presented, event);
			if (!sample->zero_copy)
				presented.flags &= ~WLR_OUTPUT_PRESENT_ZERO_COPY;
			wlr_presentation_feedback_send_presented(sample->feedback, &presented);
		}
		wl_list_remove(&sample->link);
		wlr_presentation_feedback_destroy(sample->feedback);
		free(sample);
	}
}

static inline bool az_log_decade(uint64_t n) {
	while (n >= 10 && n % 10 == 0)
		n /= 10;
	return n == 1;
}

/* Bound retries when no successful commit will produce another frame event.
 * Reuse the output's render timer; its callback requests a backend frame. */
static void az_output_retry_frame(Monitor *m) {
	if (!m->wlr_output->enabled || m->iscleanuping)
		return;
	if (m->render_timer != NULL) {
		int delay_ms = m->wlr_output->refresh > 0
			? (int)ceil(1000000.0 / m->wlr_output->refresh) : 16;
		/* A persistent allocation/import failure must not spin at refresh rate. */
		unsigned shift = m->frame_build_failures > 5 ? 5
			: m->frame_build_failures > 0 ? m->frame_build_failures - 1 : 0;
		delay_ms = ASTEROIDZ_MIN(delay_ms << shift, 250);
		m->frame_retry_pending = true;
		m->render_late_pending = true;
		wl_event_source_timer_update(m->render_timer, delay_ms > 0 ? delay_ms : 1);
	} else {
		wlr_output_schedule_frame(m->wlr_output);
	}
}

static inline void az_output_commit_failed(Monitor *m) {
	if (m->scene_output != NULL)
		wlr_damage_ring_add_whole(&m->scene_output->damage_ring);
	az_output_retry_frame(m);
}

static inline bool az_output_build_frame(Monitor *m,
		struct wlr_output_state *state, const struct az_frame_options *opts) {
	/* A previous build may have been abandoned without a commit. */
	az_output_feedback_discard(m, false);
	if (!avk_device_lost() && az_avk_build_frame(m, state, opts->color_transform)) {
		m->frame_build_failures = 0;
		return true;
	}
	az_output_feedback_discard(m, false);
	if (avk_device_lost()) {
		static bool announced;
		if (!announced) {
			announced = true;
			wlr_log(WLR_ERROR, "the GPU was lost; ending the session");
			quit_now(NULL);
		}
		return false;
	}
	m->frame_build_failures++;
	if (az_log_decade(m->frame_build_failures)) {
		wlr_log(WLR_ERROR, "AVK could not build a frame for %s; retaining the "
			"displayed buffer and retrying (%" PRIu64 " consecutive failures)",
			m->wlr_output->name, m->frame_build_failures);
	}
	az_output_commit_failed(m);
	return false;
}

/* One commit boundary for composition and direct scanout. Failed commits
 * discard only this attempt's feedback and never claim backend ownership. */
static bool az_output_commit_frame(Monitor *m, struct wlr_output_state *state) {
	wlr_scene_output_prepare_gamma(m->scene_output, state);
	uint32_t seq = m->wlr_output->commit_seq + 1;
	struct az_output_feedback *sample, *tmp;
	wl_list_for_each(sample, &m->presentation_feedback, link) {
		if (!sample->committed) {
			sample->commit_seq = seq;
			sample->committed = true;
		}
	}
	bool landed = wlr_output_commit_state(m->wlr_output, state);
	/* Direct-scanout buffers have no AVK target addon. */
	struct wlr_addon *addon = state->buffer
		? wlr_addon_find(&state->buffer->addons, &avk, &az_avk_target_addon_impl) : NULL;
	if (addon != NULL) {
		struct az_avk_target *target = wl_container_of(addon, target, addon);
		target->state = landed ? AZ_AVK_TARGET_IN_FLIGHT : AZ_AVK_TARGET_RENDERED;
		target->release_point = landed ? state->signal_point : 0;
	}
	if (!landed) {
		wl_list_for_each_safe(sample, tmp, &m->presentation_feedback, link) {
			if (sample->committed && sample->commit_seq == seq) {
				wl_list_remove(&sample->link);
				wlr_presentation_feedback_destroy(sample->feedback);
				free(sample);
			}
		}
	}
	return landed;
}

/*
 * The colour transform for an ordinary frame on `m`.
 *
 * The expression was written out at each of the four call sites and had to
 * stay in step between them: an output that carries its own image description
 * is already colour-managed by the connector, so applying the ICC transform on
 * top would apply it twice.
 */
/*
 * M6B/G2 adds the second half of the same rule. When C3 derived AZ_TF_LUT1D
 * the AVK encode pass is applying the profile itself, from the same file, so
 * handing wlroots the transform as well would apply it twice -- once as a
 * matrix and curve in the encode pass and once as a 3D LUT in SceneFX. Exactly
 * one owner, and the colour state names which.
 */
static inline struct wlr_color_transform *az_output_color_transform(Monitor *m) {
	if (m->wlr_output->image_description != NULL) {
		return NULL;
	}
	/* M6C adds CLUT3D, where the double application would be even more literal:
	 * the same 3D table, built from the same profile, sampled once in AVK's
	 * encode pass and once in SceneFX's. */
	if (m->color_state.encode_tf == AZ_TF_LUT1D
			|| m->color_state.encode_tf == AZ_TF_CLUT3D) {
		return NULL;
	}
	return m->icc_transform;
}

/*
 * ── PRESENTATION ──────────────────────────────────────────────────────────
 *
 * One frame onto `m`: choosing how it is produced, producing it, and the
 * commit. Everything here used to be four branches in rendermon plus a fifth
 * copy in tearing.h; the scanout-then-commit sequence was written out twice and
 * the copies drifted. See GLOSSARY.md for the words.
 *
 * az_scanout.h comes in here, not from asteroidz.c, because presentation tries
 * the display first and az_scanout.h itself needs az_log_decade() from above.
 */
#include "az_scanout.h"

bool check_tearing_frame_allow(Monitor *m);

/* What rendermon's pace trace and tag cost need to hear about the frame. A
 * torn presentation reports nothing here, and a scanout reports needed but not
 * committed: both are how the trace has always read, kept for now. */
struct az_present_result {
	bool needed;
	bool committed;
	uint64_t damage_px;
	int damage_rects;
	pixman_box32_t damage_ext;
};

/* The commit every presentation makes. A synced retry is over once a synced
 * flip lands, whichever presentation made it. */
static bool az_present_commit(Monitor *m, struct wlr_output_state *state) {
	bool landed = az_output_commit_frame(m, state);
	if (landed && !state->tearing_page_flip && m->tear_retry_synced) {
		m->tear_busy_synced++;
		m->tear_retry_synced = false;
	}
	return landed;
}

/* screenshot_ui asked to freeze this monitor: build+commit this frame
 * ourselves (unconditionally, ignoring needs_frame) so we can grab a locked
 * reference to its rendered buffer before it's handed to the output */
static void az_present_capture(Monitor *m) {
	wlr_log(WLR_DEBUG, "screenshot_ui: fulfilling capture on %s",
		m->wlr_output->name);
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	struct az_frame_options frame_options = {
		.color_transform = az_output_color_transform(m),
	};
	struct wlr_buffer *captured = NULL;
	if (az_output_build_frame(m, &state, &frame_options)) {
		if (state.buffer)
			captured = wlr_buffer_lock(state.buffer);
		if (!az_present_commit(m, &state)) {
			wlr_log(WLR_ERROR,
					"screenshot_ui: failed to commit capture frame on %s",
					m->wlr_output->name);
			az_output_commit_failed(m);
		}
	} else {
		wlr_log(WLR_ERROR,
				"screenshot_ui: failed to build capture state for %s",
				m->wlr_output->name);
	}
	wlr_output_state_finish(&state);

	ScreenshotMode captured_mode = shotui.capture_mode;
	shotui.want_capture = false;
	shotui.capture_mon = NULL;
	if (captured)
		screenshot_ui_on_captured(m, captured_mode, captured);
}

/* fold a pending HDR/color-state change into this frame's own commit (which
 * carries a fresh buffer) instead of issuing a separate out-of-band commit
 * that could race an in-flight page-flip and get rejected by the DRM backend */
static void az_present_color_change(Monitor *m) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	/* A COLOUR-STATE change needs a modeset, and the kernel says so by
	 * refusing the commit outright.
	 *
	 * mon_state_apply_color() rewrites the connector's image description
	 * and can flip render_format to XRGB2101010. Those are modeset-only
	 * properties on DRM, and wlroots only passes ALLOW_MODESET when the
	 * state asks for reconfiguration (backend/drm/drm.c: `.modeset =
	 * state->allow_reconfiguration`). A freshly initialised state does not
	 * -- only set_mode/set_enabled turn it on -- so every HDR transition
	 * committed with PAGE_FLIP_EVENT | ATOMIC_NONBLOCK and came back
	 * `Atomic commit failed: Invalid argument`, 100% of the time.
	 *
	 * The fallback then retrained the output, which is two full modesets
	 * (23.976Hz, then back to 60) and a visible flash -- so the path
	 * written to AVOID an out-of-band commit was taking the most
	 * disruptive route available on every single toggle. Allowing
	 * reconfiguration makes this commit blocking, which is the right
	 * trade: one blocking commit on a deliberate, rare HDR change beats a
	 * guaranteed failure plus a retrain. */
	state.allow_reconfiguration = true;
	m->hdr_state_commits++;
	/* By decade: if this is genuinely rare the first few lines are the
	 * whole story, and if it is not, the count is the finding. */
	if (az_log_decade(m->hdr_state_commits)) {
		wlr_log(WLR_INFO, "HDR state commit on %s: blocking modeset, "
			"hdr=%d (%" PRIu64 " so far)", m->wlr_output->name,
			(int)m->hdr, m->hdr_state_commits);
	}
	mon_state_apply_color(m, &state);
	mon_derive_color_state(m, &state);
	struct az_frame_options frame_options = {
		/* The state being committed may not have reached
		 * wlr_output->image_description yet, so `m->hdr` stands in for
		 * that half; the rest of the ownership rule is the shared one. */
		.color_transform = m->hdr ? NULL : az_output_color_transform(m),
	};
	if (az_output_build_frame(m, &state, &frame_options)) {
		if (!az_present_commit(m, &state)) {
			wlr_log(WLR_ERROR,
					"HDR pending-change commit failed on %s, retraining",
					m->wlr_output->name);
			az_output_commit_failed(m);
			monitor_start_retrain(m, 50);
		}
	} else {
		wlr_log(WLR_ERROR,
				"HDR pending-change: failed to build state for %s, retraining",
				m->wlr_output->name);
		/* don't silently give up: without the retrain, the output is
		 * left rendering the OLD color state indefinitely, while
		 * m->hdr already reports the new (unapplied) value */
		monitor_start_retrain(m, 50);
	}
	wlr_output_state_finish(&state);
	m->hdr_pending_change = false;
	/*
	 * M6B/D6. HERE, AND NOT IN hdr_resolve(). What a surface should prefer
	 * is read off `wlr_output->image_description`, which only becomes
	 * current when the state COMMITS -- hdr_resolve merely sets the pending
	 * flag. Announcing from there would state the description the output is
	 * about to leave, which is worse than silence: a client would retarget
	 * to PQ at the moment the output dropped out of it.
	 *
	 * Unconditional on reaching here, failure branches included: a failed
	 * commit leaves the output on its OLD description, and re-stating the
	 * truth costs a comparison inside wlroots (it suppresses an identical
	 * description) while a missed update leaves a client tone-mapping for a
	 * display state that no longer exists.
	 */
	mon_send_preferred_descriptions(m);
	/* M6B/D6. And the frog path, which carries what wp-cm currently
	 * cannot: wlroots drops a preferred description's mastering
	 * luminances and max_cll/max_fall, so this is the only route by which
	 * a client learns the panel's actual ceiling. Same moment, same
	 * reason. */
	frog_send_preferred_metadata_all(m);
}

/* M-8 and the commit-time counters, for a composited synced frame that
 * landed. `commit_call_ns` is the instant the commit was called. */
static void az_present_record_commit(Monitor *m, uint64_t commit_call_ns) {
	/* M-8: the commit that this frame's presentation will report
	 * back. Stamped AFTER the commit returns, so the interval to
	 * `when` is genuinely commit-to-photons and contains no
	 * compositor work. */
	struct timespec ct;
	clock_gettime(CLOCK_MONOTONIC, &ct);
	m->m8_commit_ns =
		(uint64_t)ct.tv_sec * 1000000000ull + (uint64_t)ct.tv_nsec;
	m->m8_commit_seq = m->wlr_output->commit_seq;
	m->m8_armed = true;
	/* How long the event loop was not in poll(). See the counters'
	 * comment in az_avk.h: cpu_frame_us covers AVK's record phase
	 * only, so a commit that blocks is invisible to every number
	 * this compositor reports -- while libinput complains that
	 * input is 50ms late. */
	{
		uint64_t c_ns = m->m8_commit_ns > commit_call_ns
			? m->m8_commit_ns - commit_call_ns : 0;
		uint64_t h_ns = m->m8_commit_ns > m->m8_arm_ns
			? m->m8_commit_ns - m->m8_arm_ns : 0;
		avk.commit_samples++;
		avk.commit_ns_sum += c_ns;
		if (c_ns > avk.commit_ns_max)
			avk.commit_ns_max = c_ns;
		avk.handler_ns_sum += h_ns;
		if (h_ns > avk.handler_ns_max)
			avk.handler_ns_max = h_ns;
		if (h_ns > 10000000ull)
			avk.handler_over_10ms++;
		if (h_ns > 30000000ull) {
			avk.handler_over_30ms++;
			/*
			 * NAME THE PARTS OF A STALL, once it is a stall.
			 *
			 * handler_over_30ms and cpu_frame_us_p99 disagree
			 * about how often a frame runs long -- 3.3% against
			 * 1% -- and no aggregate can say where the missing
			 * time went. Guessing produced a fix for a cause
			 * that was not there once already.
			 *
			 * `record` is AVK's record phase, `join` is what it
			 * spent inside that waiting for a client's SHM copy,
			 * `commit` is the KMS commit. `unaccounted` is the
			 * rest of the frame handler: the animation ticks,
			 * fadeouts, cursor zoom and per-client work between
			 * the arm and the build. That last one is the
			 * suspect precisely because nothing has ever
			 * measured it.
			 *
			 * Deliberately not rate-limited. libinput caps its
			 * own complaint at five per hour, so the log went
			 * quiet while the stalls continued -- and the stalls
			 * arrive in bursts, which is a shape only one line
			 * each can show.
			 */
			uint64_t rec_ns = avk.frame_record_us * 1000ull;
			wlr_log(WLR_ERROR,
				"frame stall on %s: handler=%" PRIu64 "us "
				"record=%" PRIu64 "us join=%" PRIu64 "us "
				"commit=%" PRIu64 "us unaccounted=%" PRIu64 "us",
				m->wlr_output->name, h_ns / 1000,
				avk.frame_record_us, avk.frame_join_ns / 1000,
				c_ns / 1000,
				h_ns > rec_ns + c_ns
					? (h_ns - rec_ns - c_ns) / 1000 : 0);
		}
	}
	az_presenter_committed(m, m->wlr_output->commit_seq,
		commit_call_ns, m->m8_commit_ns);
}

/*
 * A frame from the scene: scanout if the display will take the client's
 * buffer, a composited frame otherwise; torn or synced.
 *
 * TORN, M13. This aborted. Since 13254aad removed the SceneFX composition it
 * could no longer route to, `allow_tearing` plus any window that asked to tear
 * killed the compositor -- a crash reachable from configuration alone, and
 * M13's GAME class widens who reaches it, since a game no longer needs a
 * per-app rule. What replaced it is the ordinary frame with one bit set: no
 * second renderer and no separate tearing pipeline, and `tearing_page_flip`
 * asks the backend to flip without waiting for vblank. A torn presentation is
 * this same sequence plus three steps, each marked below.
 *
 * THE FLIP IS TESTED BEFORE IT IS COMMITTED, and refused gracefully. Not every
 * state is tearable -- a modeset, a format change, or a backend without
 * immediate flips will reject it -- and a torn frame that cannot be torn should
 * be presented on the next vblank, not dropped. Losing the tear is a latency
 * regression; losing the frame is a visible stall.
 */
static void az_present_scene(Monitor *m, bool torn,
		struct az_present_result *out) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	if (torn) {
		/* After rejection, build a NEW state on the next frame and request a
		 * regular flip. Adaptive sync is unchanged. Never replay the failed
		 * state. */
		state.tearing_page_flip = !m->tear_retry_synced;
		if (m->tear_retry_synced)
			m->tear_backoff++;
	} else {
		out->needed = true;
	}

	/*
	 * ── M13B: TRY THE DISPLAY FIRST ───────────────────────────────────────
	 *
	 * A fullscreen client whose buffer IS this output's picture does not need
	 * compositing -- it needs handing to the display. The attempt costs one
	 * KMS test when it is eligible at all, and eligibility is decided from
	 * compositor state before any test happens, so an ordinary desktop frame
	 * pays a candidate lookup and nothing more.
	 *
	 * The verdict is recorded either way, because "why is my game not
	 * scanning out" is the question this milestone exists to answer, and an
	 * answer only available when the answer is yes is not one.
	 */
	enum az_scanout_verdict sv = AZ_SCANOUT_NOT_EVALUATED;
	struct az_scanout_release release = {0};
	bool scanned_out = az_scanout_try(m, &state, &sv, &release);
	/* TORN, 1 of 3: a torn flip cannot be the one that first puts the
	 * client's buffer on the plane: with a composited buffer there, KMS
	 * refused every torn scanout test (45k on DP-1, gamescope at 138 fps)
	 * while a synced flip of the same buffer was accepted, and nothing else
	 * ever made that synced flip -- so the output composited every torn frame
	 * for good. Retry this frame synced; the ones after it tear from the
	 * client's own buffer. */
	if (!scanned_out && sv == AZ_SCANOUT_KMS_REFUSED && state.tearing_page_flip) {
		state.tearing_page_flip = false;
		scanned_out = az_scanout_try(m, &state, &sv, &release);
		if (!scanned_out)
			state.tearing_page_flip = true;
	}
	az_scanout_record_verdict(m, sv);

	/* TORN, 2 of 3: a torn scanout of a buffer already on the plane shows
	 * nothing new; skip it rather than flip it again. */
	Client *candidate = torn && scanned_out ? mon_hdr_scanout_candidate(m) : NULL;
	if (candidate != NULL && !m->tear_retry_synced &&
			!m->scene_output->gamma_lut_changed &&
			candidate->id == m->tear_last_client &&
			candidate->commit_count == m->tear_last_commit) {
		m->tear_unchanged++;
		wlr_output_state_finish(&state);
		return;
	}

	uint64_t commit_call_ns = 0;
	if (scanned_out) {
		az_output_sample_surface(m, release.surface, true);
	} else {
		struct az_frame_options opts = {
			.color_transform = az_output_color_transform(m),
		};
		if (!az_output_build_frame(m, &state, &opts)) {
			wlr_output_state_finish(&state);
			return;
		}
		/* TORN, 3 of 3: scanout already tested the actual requested tearing
		 * state. Composition needs its own test because its buffer is
		 * different. */
		if (state.tearing_page_flip &&
				!wlr_output_test_state(m->wlr_output, &state)) {
			state.tearing_page_flip = false;
			m->tear_test_refused++;
		}
		/* The damage this frame actually committed, in output-buffer
		 * pixels, before wlr_output_state_finish() frees the region.
		 * "Damage amplification" is a ratio and the denominator is the
		 * geometry that moved -- so the numerator has to be the region the
		 * compositor really asked the GPU to redraw, not the one the scene
		 * graph was asked to accumulate. */
		if (!torn && az_pace_on() &&
				(state.committed & WLR_OUTPUT_STATE_DAMAGE)) {
			int nrects = 0;
			const pixman_box32_t *rects =
				pixman_region32_rectangles(&state.damage, &nrects);
			uint64_t px = 0;
			for (int r = 0; r < nrects; r++)
				px += (uint64_t)(rects[r].x2 - rects[r].x1) *
					(uint64_t)(rects[r].y2 - rects[r].y1);
			out->damage_px = px;
			out->damage_rects = nrects;
			/* The union's bounding box, alongside the area. 1.7Mpx in three
			 * rects is a different defect depending on whether they span the
			 * output or sit on top of each other, and area alone cannot tell
			 * the two apart. */
			out->damage_ext = *pixman_region32_extents(&state.damage);
		}
		/* ADR-609 needs the commit CALL instant as well as its return:
		 * together they separate "the pass was not ready in time" from "the
		 * atomic commit itself consumed the margin", and a verdict that
		 * cannot tell those apart is the reflex this table exists to stop. */
		struct timespec cc;
		clock_gettime(CLOCK_MONOTONIC, &cc);
		commit_call_ns =
			(uint64_t)cc.tv_sec * 1000000000ull + (uint64_t)cc.tv_nsec;
	}

	bool landed = az_present_commit(m, &state);
	if (!landed) {
		if (torn) {
			m->tear_dropped++;
			m->tear_retry_synced = true;
			if (az_log_decade(m->tear_dropped))
				wlr_log(WLR_ERROR, "tearing: commit rejected on %s; retrying "
					"a fresh frame without tearing (%" PRIu64 " rejected)",
					m->wlr_output->name, m->tear_dropped);
		} else if (scanned_out) {
			wlr_log(WLR_ERROR, "scanout: commit failed on %s",
				m->wlr_output->name);
		} else {
			wlr_log(WLR_ERROR, "Failed to commit frame on %s",
				m->wlr_output->name);
		}
		az_output_commit_failed(m);
	} else {
		if (state.tearing_page_flip)
			m->tear_torn++;
		if (scanned_out) {
			/* Counted where it lands, not where it is attempted: a
			 * scanout_frames that includes frames the display refused reads
			 * as "the fast path is working" while the screen stutters. */
			m->scanout_frames++;
			if (candidate != NULL) {
				m->tear_last_client = candidate->id;
				m->tear_last_commit = candidate->commit_count;
			}
			/* Only when it landed: a release registered for a commit that
			 * failed frees a buffer the display never took. */
			az_scanout_notify_scanned_out(m, &release);
			/*
			 * ── THE DAMAGE IS SETTLED HERE, OR THE OUTPUT NEVER SLEEPS ────
			 *
			 * wlr_scene_output_needs_frame() is true while
			 * pending_commit_damage is non-empty, and it is the COMPOSITION
			 * path that normally empties it. Skipping composition without
			 * clearing it leaves the output permanently needing a frame: the
			 * compositor would re-scan-out at the panel's maximum rate forever,
			 * including with the game paused and nothing changing.
			 *
			 * Clearing outright rather than subtracting is right for scanout
			 * specifically: the whole output was replaced by the client's
			 * buffer, so there is no partial region left owing.
			 */
			pixman_region32_clear(&m->scene_output->pending_commit_damage);
		} else if (!torn) {
			out->committed = true;
			az_present_record_commit(m, commit_call_ns);
		}
	}
	wlr_output_state_finish(&state);
}

/*
 * Present one frame on `m`, if it needs one. The order is the decision:
 * a screenshot capture needs composited pixels whatever else is pending; a
 * colour-state change must ride the next commit; then torn, then synced.
 * Frame-done is the caller's, sent after this whatever happened.
 */
static void az_output_present(Monitor *m, struct az_present_result *out) {
	*out = (struct az_present_result){0};
	if (shotui.want_capture && shotui.capture_mon == m)
		az_present_capture(m);
	else if (m->hdr_pending_change)
		az_present_color_change(m);
	else if (wlr_scene_output_needs_frame(m->scene_output))
		az_present_scene(m, check_tearing_frame_allow(m), out);
}

#endif /* AZ_OUTPUT_H */
