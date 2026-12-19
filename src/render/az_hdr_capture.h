#ifndef AZ_HDR_CAPTURE_H
#define AZ_HDR_CAPTURE_H

/*
 * HDR capture: the still writer and the recorder.
 *
 * Owns what a capture is made of -- the encoder, the mastering metadata, the
 * colour the stream and its container (HEIF or MP4) carry, the rule that a
 * container is sized from the encoder rather than the request, and the
 * refusal of anything an HDR still cannot honestly hold. The writers it hands
 * the bytes to are tested against golden files (tests/capture-container.c).
 *
 * Included by az_avk.h, whose output state and frame taps it uses.
 */

/*
 * ── AN HDR SCREENSHOT ──────────────────────────────────────────────────────
 *
 * M14A. The compositor already holds the finished frame on the GPU in the
 * format an HDR encoder wants, which is the whole argument for encoding it
 * here: every other capture path on this machine is trying to obtain a copy of
 * this image, and either loses the HDR doing it (the portal flattens to 8-bit)
 * or races the compositor for it (gpu-screen-recorder's raw-KMS path).
 *
 * The encoder is built per shot and thrown away. A screenshot is not on a
 * frame budget, and a resident encoder would hold a video session, a DPB and a
 * 64MB bitstream buffer open for the whole session against one keystroke.
 *
 * Like capture_pending, this waits for the GPU, so it must never be armed on a
 * frame anybody is waiting to see -- the arming dispatch damages the output to
 * force a fresh one.
 */
/*
 * What a capture says about its colour, in both of the shapes it is said in:
 * the encoder's (VUI + SEI) and the container's (colr/mdcv/clli). One function
 * so they cannot drift apart -- they describe the same display, and a reader
 * is entitled to consult either.
 *
 * The luminance figures are the display's own, read from its EDID. The
 * primaries are BT.2020's reference values, because this project's IPC has
 * never exposed a panel's own chromaticity points -- the same fallback any
 * external recorder has to make. The luminance is not a guess, and it is the
 * half a tone-mapping player actually uses.
 *
 * The container's code points are the ones the SPS carries, from the same
 * choice: a container that disagrees with the bitstream it wraps is worse than
 * one that says nothing, because a player believes the container. And an SDR
 * capture carries no mastering box: there is no HDR display volume for it to
 * describe, and the defaults would be a guess presented as a measurement.
 */
static void az_hdr_capture_colour(const Monitor *m,
		enum avk_encode_colour colour, struct avk_encode_mastering *mastering,
		struct avk_heif_colour *container) {
	*mastering = (struct avk_encode_mastering){
		.display_primaries_x = {8500, 6550, 35400},   /* G, B, R */
		.display_primaries_y = {39850, 2300, 14600},
		.white_point_x = 15635, .white_point_y = 16450,
		.min_luminance = 1,
	};
	if (m->hdr_max_luminance > 0) {
		mastering->max_luminance = (uint32_t)(m->hdr_max_luminance * 10000.0f);
		mastering->max_content_light_level = (uint16_t)m->hdr_max_luminance;
	}
	if (m->hdr_min_luminance > 0) {
		mastering->min_luminance = (uint32_t)(m->hdr_min_luminance * 10000.0f);
	}
	if (m->hdr_max_fall > 0) {
		mastering->max_frame_average_light_level = (uint16_t)m->hdr_max_fall;
	}

	bool hdr10 = colour == AVK_ENCODE_COLOUR_HDR10;
	*container = (struct avk_heif_colour){
		.primaries = hdr10 ? 9 : 1,
		.transfer = hdr10 ? 16 : 13,
		.matrix = hdr10 ? 9 : 1,
		.full_range = true,
	};
	if (!hdr10 || (mastering->max_luminance == 0
			&& mastering->white_point_x == 0)) {
		return;
	}
	container->has_mastering = true;
	for (int i = 0; i < 3; i++) {
		container->master_x[i] = mastering->display_primaries_x[i];
		container->master_y[i] = mastering->display_primaries_y[i];
	}
	container->white_x = mastering->white_point_x;
	container->white_y = mastering->white_point_y;
	container->max_luminance = mastering->max_luminance;
	container->min_luminance = mastering->min_luminance;
	container->max_cll = mastering->max_content_light_level;
	container->max_fall = mastering->max_frame_average_light_level;
}

/*
 * Encode the `px` rectangle of `img` as an HDR10 HEIF at `path`. The one
 * still writer, for the screenshot UI's region and the dispatch's whole frame.
 *
 * Only A2R10G10B10: that is what an HDR output renders into. An SDR output is
 * 8-bit and would need a different conversion; refusing is better than
 * encoding an 8-bit picture into a container that says BT.2100 PQ.
 *
 * The encoder is built at the rectangle's size, so a small region encodes a
 * small number of pixels instead of encoding the screen and discarding most
 * of it -- and the container is sized from the ENCODER, not the request: it
 * rounds to even, and the container must agree with the picture.
 */
static bool az_hdr_still_write(const Monitor *m, struct avk_image *img,
		struct wlr_box px, const char *what, const char *path) {
	if (img->format != VK_FORMAT_A2R10G10B10_UNORM_PACK32) {
		wlr_log(WLR_ERROR, "%s: %s renders in format %d, not the 10-bit "
			"format an HDR still needs", what, m->wlr_output->name,
			(int)img->format);
		return false;
	}
	if (px.width <= 0 || px.height <= 0) {
		return false;
	}
	struct avk_encode_mastering mastering;
	struct avk_heif_colour colour;
	az_hdr_capture_colour(m, AVK_ENCODE_COLOUR_HDR10, &mastering, &colour);

	struct avk_encoder *enc = avk_encoder_create(m->avk->slot->renderer.dev,
		(uint32_t)px.width, (uint32_t)px.height, AVK_ENCODE_COLOUR_HDR10,
		&mastering);
	if (enc == NULL) {
		wlr_log(WLR_ERROR, "%s: no encoder for %s", what, path);
		return false;
	}
	void *stream = NULL, *file = NULL;
	size_t stream_len = 0, file_len = 0;
	bool ok = avk_encoder_encode_still(enc, img->image, img->layout,
			img->format, px.x, px.y, &stream, &stream_len)
		&& avk_heif_wrap(stream, stream_len, enc->width, enc->height, &colour,
			&file, &file_len);
	if (ok) {
		FILE *f = fopen(path, "wb");
		ok = f != NULL && fwrite(file, file_len, 1, f) == 1;
		if (f != NULL) {
			fclose(f);
		}
	}
	if (ok) {
		wlr_log(WLR_INFO, "%s: %s (%zu bytes, %dx%d)", what, path, file_len,
			px.width, px.height);
	} else {
		wlr_log(WLR_ERROR, "%s: %s failed", what, path);
	}
	free(file);
	free(stream);
	avk_encoder_destroy(enc);
	return ok;
}

/*
 * The screenshot UI's still: a REGION of a frame it already froze and let the
 * operator draw a rectangle on. The frozen buffer is imported the same way a
 * client's dma-buf is, so no copy back through the CPU happens on the way --
 * the picture goes from the buffer the output rendered, through the encoder,
 * to a file.
 */
static bool az_avk_encode_hdr_still(struct wlr_buffer *frame, Monitor *m,
		struct wlr_box px, const char *path) {
	if (frame == NULL || m == NULL || m->avk == NULL
			|| m->avk->slot == NULL || path == NULL) {
		return false;
	}
	struct avk_image *img = az_avk_image_for_buffer_ex(frame, false, NULL, NULL,
		NULL);
	if (img == NULL) {
		wlr_log(WLR_ERROR, "hdr still: cannot import the frozen frame");
		return false;
	}
	return az_hdr_still_write(m, img, px, "hdr still", path);
}

/*
 * ── A RECORDING, ONE FRAME AT A TIME ───────────────────────────────────────
 *
 * M14B. Called on every finished frame while a recording is open, from the
 * same place the single HDR shot is taken.
 *
 * IT WAITS FOR THE GPU, and that is the honest cost of this design rather
 * than an oversight. The frame has already been submitted; waiting for it is
 * waiting for work that is running anyway, but it does hold the compositor's
 * thread until the encode completes, so a recording makes frames later than
 * not recording does. The counters below exist to say by how much rather than
 * to argue it does not happen -- an asynchronous encode is a real change and
 * belongs after the number is known, not before.
 *
 * A frame the encoder refuses is DROPPED and counted, not fatal: losing one
 * frame of a recording is better than ending it, and a recording that quietly
 * lost some is worse than one that says so at the end.
 */
/*
 * M14/D9. The presentation of a captured frame, handed over by the present
 * path so a sample can be stamped with when the display showed it.
 *
 * Only a frame the recorder actually took is wanted, so this writes nothing
 * unless a capture armed it -- every other presented frame passes through.
 * `when_ns` must be in the presenter's own clock; the caller checks that it is
 * monotonic, because the fallback stamp is monotonic and a delta across two
 * clocks is worse than no delta at all.
 */
static void az_avk_record_note_present(struct az_avk_output *out,
		uint64_t when_ns) {
	if (out == NULL || !out->recording || !out->rec_present_pending) {
		return;
	}
	out->rec_present_pending = false;
	out->rec_present_ns = when_ns;
}

/* Open a recording on one output. Returns false with a reason logged. */
/*
 * `region` is in ATTACHMENT pixels, or NULL for the whole output.
 *
 * Sized here rather than cropped later: an encoder built at the region's size
 * encodes that many pixels, where encoding the screen and cropping afterwards
 * would spend the whole frame's worth of GPU on a rectangle the operator did
 * not ask for -- and at 4K that is the difference between fitting in the frame
 * gap and not.
 */
static bool az_avk_record_open(Monitor *m, const char *path,
		const struct wlr_box *region) {
	if (m == NULL || m->avk == NULL || m->avk->slot == NULL) {
		return false;
	}
	struct az_avk_output *out = m->avk;
	if (out->recording) {
		wlr_log(WLR_ERROR, "record: %s is already recording",
			m->wlr_output->name);
		return false;
	}
	struct avk_renderer *r = &out->slot->renderer;
	const struct az_attachment_extent att =
		az_output_attachment_extent(m->wlr_output, NULL);
	if (att.width <= 0 || att.height <= 0) {
		return false;
	}
	/*
	 * WHAT THE OUTPUT IS, NOT WHAT THE RECORDER PREFERS. An HDR output
	 * composites PQ into a 10-bit attachment and an SDR one composites sRGB,
	 * and each is encoded as what it is -- labelling the second BT.2100 was
	 * the whole reason a recording used to refuse it.
	 *
	 * Chosen once, here, and carried to the stream's VUI, the SEI and the
	 * container's colour boxes from this one value.
	 */
	enum avk_encode_colour enc_colour = m->hdr
		? AVK_ENCODE_COLOUR_HDR10 : AVK_ENCODE_COLOUR_SDR;
	struct avk_encode_mastering mastering;
	struct avk_heif_colour colour;
	az_hdr_capture_colour(m, enc_colour, &mastering, &colour);

	int32_t rec_w = att.width, rec_h = att.height, rec_x = 0, rec_y = 0;
	if (region != NULL) {
		if (region->width <= 0 || region->height <= 0
				|| region->x < 0 || region->y < 0
				|| region->x + region->width > att.width
				|| region->y + region->height > att.height) {
			wlr_log(WLR_ERROR, "record: %s: the region %dx%d+%d+%d is not "
				"inside the %dx%d attachment", m->wlr_output->name,
				region->width, region->height, region->x, region->y,
				att.width, att.height);
			return false;
		}
		rec_w = region->width; rec_h = region->height;
		rec_x = region->x; rec_y = region->y;
	}
	out->rec_src_x = rec_x;
	out->rec_src_y = rec_y;

	out->rec_encoder = avk_encoder_create(r->dev, (uint32_t)rec_w,
		(uint32_t)rec_h, enc_colour, &mastering);
	if (out->rec_encoder == NULL) {
		wlr_log(WLR_ERROR, "record: no encoder for %s", m->wlr_output->name);
		return false;
	}
	/* Not milliseconds: at 144Hz a millisecond is 14% of a frame interval, so
	 * a ms timescale rounds away most of the presentation timing this recorder
	 * goes to the trouble of measuring. See AVK_MP4_TIMESCALE. */
	out->rec_mp4 = avk_mp4_open(path, out->rec_encoder->width,
		out->rec_encoder->height, AVK_MP4_TIMESCALE, &colour);
	if (out->rec_mp4 == NULL) {
		avk_encoder_destroy(out->rec_encoder);
		out->rec_encoder = NULL;
		return false;
	}
	avk_encoder_reset_sequence(out->rec_encoder);
	out->rec_src_format = VK_FORMAT_UNDEFINED;
	out->rec_frames = 0;
	out->rec_dropped = 0;
	out->rec_skipped = 0;
	out->rec_ui_skipped = 0;
	out->rec_last_ns = 0;
	/* 30 by default: comfortably inside what a 4K encode can sustain, and a
	 * rate anything plays. AZ_RECORD_FPS moves it for a smaller output or a
	 * faster panel. */
	int64_t fps = 30;
	const char *fps_env = getenv("AZ_RECORD_FPS");
	if (fps_env != NULL) {
		long v = strtol(fps_env, NULL, 10);
		if (v >= 1 && v <= 240) {
			fps = v;
		}
	}
	out->rec_interval_ns = 1000000000 / fps;
	out->rec_next_ns = 0;
	out->rec_collect_ns = 0;
	out->rec_wait_ns = 0;
	out->rec_convert_ns = 0;
	out->rec_encode_ns = 0;
	out->rec_write_ns = 0;
	out->rec_worst_ns = 0;
	out->recording = true;
	wlr_log(WLR_INFO, "record: %s -> %s (%dx%d+%d+%d of %dx%d)",
		m->wlr_output->name, path, rec_w, rec_h, rec_x, rec_y,
		att.width, att.height);
	return true;
}

/* Close it. A recording with no frames is removed rather than left as a file
 * that opens to nothing. */
static bool az_avk_record_close(Monitor *m) {
	if (m == NULL || m->avk == NULL || !m->avk->recording) {
		return false;
	}
	struct az_avk_output *out = m->avk;
	out->recording = false;
	/* One picture is always in flight -- take it, or the recording is a frame
	 * short and the last thing on screen is missing from it. */
	void *tail = NULL;
	size_t tail_len = 0;
	if (out->rec_encoder != NULL
			&& avk_encoder_drain(out->rec_encoder, &tail, &tail_len)
			&& out->rec_mp4 != NULL) {
		if (avk_mp4_add_sample(out->rec_mp4, tail, tail_len,
				AVK_MP4_TIMESCALE / 30)) {
			out->rec_frames++;
		}
		free(tail);
	}

	bool ok = false;
	if (out->rec_frames == 0) {
		wlr_log(WLR_ERROR, "record: %s captured no frames; discarding",
			m->wlr_output->name);
		avk_mp4_abort(out->rec_mp4);
	} else {
		ok = avk_mp4_close(out->rec_mp4);
		wlr_log(WLR_INFO, "record: %s stopped, %llu frames, %llu dropped",
			m->wlr_output->name, (unsigned long long)out->rec_frames,
			(unsigned long long)out->rec_dropped);
		/*
		 * THE MEASUREMENT. Per frame and split, against the output's own
		 * budget -- a total says recording is expensive and this says which
		 * part of it to fix.
		 */
		double n = (double)out->rec_frames;
		double budget = m->wlr_output->refresh > 0
			? 1000000.0 / (double)m->wlr_output->refresh : 0.0;
		wlr_log(WLR_INFO, "record: per captured frame: wait %.2fms convert "
			"%.2fms submit %.2fms collect %.2fms write %.2fms = %.2fms "
			"(worst %.2fms, budget %.2fms, %llu frames skipped by the rate "
			"cap)",
			out->rec_wait_ns / n / 1e6, out->rec_convert_ns / n / 1e6,
			out->rec_encode_ns / n / 1e6, out->rec_collect_ns / n / 1e6,
			out->rec_write_ns / n / 1e6,
			(out->rec_wait_ns + out->rec_convert_ns + out->rec_encode_ns
				+ out->rec_collect_ns + out->rec_write_ns) / n / 1e6,
			out->rec_worst_ns / 1e6, budget,
			(unsigned long long)out->rec_skipped);
		/* Always, including the zero: the exclusion is a property worth being
		 * able to read off a recording rather than infer from its absence. */
		wlr_log(WLR_INFO, "record: %llu frames excluded while the capture UI "
			"owned %s", (unsigned long long)out->rec_ui_skipped,
			m->wlr_output->name);
		/*
		 * M14/D9 asks for every frame stamped with its presentation time.
		 * This is the line that says whether it was: zero missing means every
		 * sample's duration came from the presenter, and a non-zero count is
		 * the number that were timed off the readback clock instead. Reported
		 * always, including the zero, because a criterion nobody measures is
		 * a criterion nobody meets.
		 */
		wlr_log(WLR_INFO,
			"record: %llu of %llu samples timed from presentation "
			"(%llu fell back to readback)",
			(unsigned long long)(out->rec_frames > out->rec_present_missing
				? out->rec_frames - out->rec_present_missing : 0),
			(unsigned long long)out->rec_frames,
			(unsigned long long)out->rec_present_missing);
	}
	out->rec_mp4 = NULL;
	avk_encoder_destroy(out->rec_encoder);
	out->rec_encoder = NULL;
	return ok;
}

/*
 * ── WHY NO TAP CAN CONTAIN THE CAPTURE UI ─────────────────────────────────
 *
 * The overlay is scene nodes in LyrScreenshot, the topmost layer, and the taps
 * below read `target` AFTER the whole scene has been composited into it. So a
 * frame taken while the overlay exists would contain it -- the operator's own
 * selection rectangle baked into the recording they are using it to start.
 *
 * The exclusion is an ORDERING rather than a coat of paint: while the overlay
 * owns this output there is no captured frame at all. Not chrome hidden for
 * one vblank, which races whatever schedules the hide, and not a second
 * composite of the same instant, which is two renders that would have to be
 * proven identical. A recording therefore has a GAP across the overlay, and
 * the gap is counted so it can be read from outside rather than inferred.
 *
 * capture_output is deliberately NOT gated: it answers "what did the renderer
 * actually draw", and it is the only instrument that can show the overlay on
 * screen and absent from the recording in the same session.
 *
 * A still needs none of this and has a stronger guarantee: rendermon() hands
 * the frame to screenshot_ui_on_captured(), which is what CREATES shotui.tree.
 * The tree does not exist when the pixels are taken.
 */
static bool az_capture_ui_owns_output(const Monitor *m) {
	return shotui.active && shotui.mon == m && shotui.tree != NULL;
}

static void az_avk_record_frame(struct az_avk_output *out, Monitor *m,
		struct avk_image *target, uint64_t timeline) {
	if (!out->recording || out->rec_encoder == NULL || out->rec_mp4 == NULL
			|| timeline == 0) {
		return;
	}
	if (az_capture_ui_owns_output(m)) {
		out->rec_ui_skipped++;
		return;
	}
	struct avk_renderer *r = &out->slot->renderer;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	int64_t t_begin = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;

	if (!avk_device_timeline_wait(r->dev, timeline, 2000000000ULL)) {
		out->rec_dropped++;
		return;
	}
	/*
	 * ONE FORMAT PER RECORDING, whichever one the first picture arrived in.
	 *
	 * The stream's colour description is written into the SPS when the file
	 * is opened and cannot change afterwards, so a picture in a different
	 * format is a picture this file cannot honestly carry: an output that
	 * flips to HDR mid-recording composites PQ into a container still saying
	 * sRGB. Dropping and counting is what a caller can see; re-labelling is
	 * not.
	 */
	if (out->rec_src_format == VK_FORMAT_UNDEFINED) {
		/* Latched even when it is a format the encoder cannot take, so the
		 * complaint is made once rather than once per frame; every picture
		 * after it is refused by the encoder and counted as a drop, and
		 * record_stop reports a recording that captured nothing. */
		out->rec_src_format = target->format;
		if (!avk_encode_source_supported(target->format)) {
			wlr_log(WLR_ERROR, "record: %s composites in format %d, which "
				"the encoder does not take", m->wlr_output->name,
				(int)target->format);
		}
	} else if (target->format != out->rec_src_format) {
		out->rec_dropped++;
		return;
	}
	clock_gettime(CLOCK_MONOTONIC, &ts);
	int64_t t_waited = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
	out->rec_wait_ns += t_waited - t_begin;
	int64_t now = t_waited;

	/* Below the target rate this frame is simply not captured, which is a
	 * recording at 30fps of a desktop running at 144 rather than a recording
	 * that stutters trying to be both. */
	if (now < out->rec_next_ns) {
		out->rec_skipped++;
		return;
	}
	out->rec_next_ns = now + out->rec_interval_ns;

	/* Consume the slot BEFORE arming it: the packet about to come back belongs
	 * to the previous capture, and this frame's own presentation is still in
	 * the future. Arming first would stamp a sample with the presentation of a
	 * frame that had not happened yet. */
	uint64_t stamp = out->rec_present_ns;
	out->rec_present_ns = 0;
	out->rec_present_pending = true;

	void *pkt = NULL;
	size_t pkt_len = 0;
	if (!avk_encoder_encode_frame(out->rec_encoder, target->image,
			target->layout, target->format, out->rec_src_x, out->rec_src_y,
			false, &pkt, &pkt_len)) {
		out->rec_dropped++;
		return;
	}
	out->rec_collect_ns += out->rec_encoder->last_collect_ns;
	if (pkt == NULL) {
		/* The first capture of a recording submits and has nothing to hand
		 * back yet. Not a drop: the picture is in flight. */
		out->rec_convert_ns += out->rec_encoder->last_convert_ns;
		out->rec_encode_ns += out->rec_encoder->last_encode_ns;
		return;
	}

	/*
	 * The duration is MEASURED, from this frame to the last, rather than
	 * assumed from the output's refresh. A compositor does not render on a
	 * fixed cadence -- it renders when something changed -- so a recording
	 * timed at the nominal rate plays back at the wrong speed whenever the
	 * desktop was idle. The first frame has no predecessor and takes one
	 * refresh interval as its guess.
	 */
	bool presented = stamp != 0;
	if (!presented) {
		stamp = (uint64_t)now;
		out->rec_present_missing++;
	}

	uint32_t duration = AVK_MP4_TIMESCALE / 30;
	/* Only between two stamps of the SAME origin. One readback instant and one
	 * presentation instant are not on a common timeline, and subtracting them
	 * produces a plausible-looking number that is wrong -- so a change of
	 * origin restarts from the refresh guess instead. */
	if (out->rec_last_stamp_ns != 0
			&& out->rec_last_stamp_presented == presented) {
		int64_t delta = (int64_t)stamp - (int64_t)out->rec_last_stamp_ns;
		if (delta < 1000000) {
			delta = 1000000;          /* a millisecond floor: 0 stalls a player */
		}
		if (delta > 1000000000) {
			delta = 1000000000;       /* and a second ceiling for a long idle */
		}
		duration = (uint32_t)((uint64_t)delta * AVK_MP4_TIMESCALE
			/ 1000000000ull);
	} else if (m->wlr_output->refresh > 0) {
		/* refresh is in mHz, so one period is 1000 * TIMESCALE / refresh
		 * ticks -- 625 exactly at 144Hz. */
		duration = (uint32_t)(1000ull * AVK_MP4_TIMESCALE
			/ (uint32_t)m->wlr_output->refresh);
	}
	out->rec_last_stamp_ns = stamp;
	out->rec_last_stamp_presented = presented;
	out->rec_last_ns = now;

	out->rec_convert_ns += out->rec_encoder->last_convert_ns;
	out->rec_encode_ns += out->rec_encoder->last_encode_ns;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	int64_t t_write = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
	if (!avk_mp4_add_sample(out->rec_mp4, pkt, pkt_len, duration)) {
		out->rec_dropped++;
	} else {
		out->rec_frames++;
	}
	free(pkt);
	clock_gettime(CLOCK_MONOTONIC, &ts);
	int64_t t_end = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
	out->rec_write_ns += t_end - t_write;
	if (t_end - t_begin > out->rec_worst_ns) {
		out->rec_worst_ns = t_end - t_begin;
	}
}

/* The dispatch's still: the whole frame just rendered, once it completes. */
static void az_avk_hdr_shot(struct az_avk_output *out, Monitor *m,
		struct avk_image *target, uint64_t timeline) {
	struct avk_renderer *r = &out->slot->renderer;
	if (!out->hdr_shot_pending || timeline == 0
			|| az_capture_ui_owns_output(m)) {
		return;
	}
	out->hdr_shot_pending = false;
	char *path = out->hdr_shot_path;
	out->hdr_shot_path = NULL;
	if (path == NULL) {
		return;
	}
	if (!avk_device_timeline_wait(r->dev, timeline, 2000000000ULL)) {
		wlr_log(WLR_ERROR, "hdr shot: %s's frame did not complete",
			m->wlr_output->name);
	} else {
		az_hdr_still_write(m, target, (struct wlr_box){0, 0,
			(int)target->extent.width, (int)target->extent.height},
			"hdr shot", path);
	}
	free(path);
}

#endif /* AZ_HDR_CAPTURE_H */
