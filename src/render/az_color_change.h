#ifndef AZ_COLOR_CHANGE_H
#define AZ_COLOR_CHANGE_H

/* The renderer needs the candidate state before building a frame. Protocols
 * must continue to see the previous values until the display accepts it. */
static struct az_display_color az_color_prepare(Monitor *m,
		struct wlr_output_state *state) {
	uint64_t identity = 0;
	if (!wlr_output_is_headless(m->wlr_output))
		identity = mon_state_apply_color(m, state);
	struct az_display_color candidate = {
		.hdr = m->hdr > 0,
		.max_luminance = m->hdr_max_luminance,
		.min_luminance = m->hdr_min_luminance,
		.max_fall = m->hdr_max_fall,
		.content_identity = m->hdr ? identity : 0,
	};
	mon_derive_color_state(m, state, &candidate);
	return candidate;
}

static void az_color_notify(Monitor *m) {
	/* Both protocols compare identities before sending. A change to peak
	 * luminance alone matters even when HDR stays enabled. */
	mon_send_preferred_descriptions(m);
	frog_send_preferred_metadata_all(m);
}

static void az_color_finish(Monitor *m, struct az_display_color candidate,
		bool landed, bool notify) {
	if (!landed) {
		/* Re-derive with the live format and current ICC resources. A saved
		 * renderer state could refer to a profile freed during reload. */
		mon_derive_color_state(m, NULL, &m->display_color);
		return;
	}
	m->display_color = candidate;
	if (notify)
		az_color_notify(m);
}

/* Frame-bearing changes have a separate presentation commit. All other
 * colour commits use this path, including the initial unannounced one. */
static bool az_color_commit(Monitor *m, struct wlr_output_state *state, bool notify) {
	struct az_display_color candidate = az_color_prepare(m, state);
	bool landed = wlr_output_commit_state(m->wlr_output, state);
	az_color_finish(m, candidate, landed, notify);
	return landed;
}
#endif
