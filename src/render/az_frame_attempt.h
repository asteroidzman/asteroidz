#ifndef AZ_FRAME_ATTEMPT_H
#define AZ_FRAME_ATTEMPT_H

/* Build and commit both settle their own failure. Capture, colour changes
 * and scene presentation only handle the consequences specific to them. */
static inline bool az_log_decade(uint64_t n) {
	while (n >= 10 && n % 10 == 0)
		n /= 10;
	return n == 1;
}

/* Bound retries when no successful commit will produce another frame event.
 * Reuse the output's render timer; its callback requests a backend frame. */
static void az_frame_failed(Monitor *m, bool build_failed) {
	if (avk_device_lost()) {
		static bool announced;
		if (!announced) {
			announced = true;
			wlr_log(WLR_ERROR, "the GPU was lost; ending the session");
			quit_now(NULL);
		}
		return;
	}
	if (build_failed) {
		m->pres.frame_build_failures++;
		if (az_log_decade(m->pres.frame_build_failures)) {
			wlr_log(WLR_ERROR, "AVK could not build a frame for %s; retaining the "
				"displayed buffer and retrying (%" PRIu64 " consecutive failures)",
				m->wlr_output->name, m->pres.frame_build_failures);
		}
	}
	if (m->scene_output != NULL)
		wlr_damage_ring_add_whole(&m->scene_output->damage_ring);
	if (!m->wlr_output->enabled || m->iscleanuping || m->pres.frame_retry_pending)
		return;
	if (m->render_timer != NULL) {
		int delay_ms = m->wlr_output->refresh > 0
			? (int)ceil(1000000.0 / m->wlr_output->refresh) : 16;
		/* A persistent allocation/import failure must not spin at refresh rate. */
		unsigned shift = m->pres.frame_build_failures > 5 ? 5
			: m->pres.frame_build_failures > 0 ? m->pres.frame_build_failures - 1 : 0;
		delay_ms = ASTEROIDZ_MIN(delay_ms << shift, 250);
		/* A pending flag without a working timer blocks every backend frame. */
		if (wl_event_source_timer_update(m->render_timer, delay_ms) == 0) {
			m->pres.frame_retry_pending = true;
			m->pres.render_late_pending = true;
			return;
		}
		wlr_log(WLR_ERROR, "frame retry timer failed on %s", m->wlr_output->name);
	}
	wlr_output_schedule_frame(m->wlr_output);
}

static inline bool az_output_build_frame(Monitor *m,
		struct wlr_output_state *state) {
	/* A previous build may have been abandoned without a commit. */
	az_output_feedback_discard(m, false);
	if (!avk_device_lost() && az_avk_build_frame(m, state)) {
		m->pres.frame_build_failures = 0;
		return true;
	}
	az_output_feedback_discard(m, false);
	az_frame_failed(m, true);
	return false;
}

/* The commit every presentation makes. A synced retry is over once a synced
 * flip lands, whichever presentation made it. */
static bool az_present_commit(Monitor *m, struct wlr_output_state *state,
		bool torn_path) {
	bool landed = az_output_commit_frame(m, state);
	if (az_retry_complete(&m->pres.retry, torn_path, state->tearing_page_flip, landed))
		m->pres.tear_busy_synced++;
	if (!landed)
		az_frame_failed(m, false);
	return landed;
}

#endif
