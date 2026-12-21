#ifndef AZ_RECORDING_H
#define AZ_RECORDING_H

#include <stdlib.h>
#include "vulkan/encode/avk_encode.h"
#include "vulkan/encode/avk_mp4.h"

struct az_recording {
	/*
	 * M14B. A recording, held open across frames rather than fired once.
	 *
	 * The encoder and the container both carry state that only means anything
	 * in sequence -- a DPB the next picture predicts from, a sample table the
	 * index is built out of -- so both live for the whole recording and
	 * neither can be rebuilt per frame.
	 */
	struct avk_encoder *encoder;
	struct avk_mp4 *mp4;
	bool active;
	/* The format the first picture of this recording arrived in. The file's
	 * colour description is fixed when it opens, so every later picture must
	 * be the same. UNDEFINED until the first one lands. */
	VkFormat src_format;
	/* Where in the attachment this recording is taken from. The encoder is
	 * sized to it and every picture is read at this offset, so a region
	 * recording costs the encoder its own area rather than the screen's. */
	int32_t src_x, src_y;
	uint64_t frames;
	int64_t last_ns;   /* so a sample's duration is measured, not assumed */
	uint64_t dropped;
	/*
	 * M14/D9: A SAMPLE'S TIME IS WHEN THE FRAME WAS SHOWN, NOT WHEN IT WAS
	 * READ BACK.
	 *
	 * The durations used to be the distance between two readbacks -- the
	 * instant the timeline wait returned, which is when the compositor got
	 * around to the picture rather than when the display put it up. Those two
	 * differ by whatever the frame waited for vblank, so on a variable-rate or
	 * idle desktop a recording plays back at a subtly wrong speed and there is
	 * nothing in the file to say so.
	 *
	 * The presenter already knows the real instant. One slot, not a queue,
	 * because the encoder is exactly one capture deep: the packet collected at
	 * capture k belongs to capture k-1, and k-1's presentation has already
	 * happened by then. `present_pending` arms at capture time so that the
	 * NEXT presentation writes the slot; a frame that was not captured
	 * presents with the flag clear and is ignored.
	 *
	 * A frame whose presentation never arrived leaves the slot at zero, and
	 * that sample falls back to the readback clock and is COUNTED. The count
	 * is what stops "stamped with its presentation time" from being a claim
	 * rather than a measurement -- see record_stop's report.
	 */
	uint64_t present_ns;      /* presentation of the capture in the encoder */
	uint64_t last_stamp_ns;   /* the stamp the previous sample used */
	bool present_pending;     /* a capture is waiting for its presentation */
	bool last_stamp_presented; /* ...and which clock that stamp came from */
	uint64_t present_missing; /* samples that fell back to readback */
	/*
	 * WHERE THE FRAME TIME GOES, split four ways, because "recording costs
	 * frame time" is not a number and the four are fixed by different work.
	 * The timeline wait may be removable outright; the two GPU waits want
	 * pipelining; the write wants a worker thread. Which of them dominates
	 * decides which is worth building.
	 */
	int64_t wait_ns, convert_ns, encode_ns, write_ns;
	int64_t collect_ns;
	int64_t worst_ns;
	/*
	 * THE CAPTURE RATE, capped.
	 *
	 * A 4K picture takes about 21ms of encode, so the hardware tops out near
	 * 48 pictures a second no matter what the display does. Asking for 144 of
	 * them cannot work: the encode queue falls behind, the collect below stops
	 * being free, and the compositor is back to waiting. Capping is what keeps
	 * the encode inside the gap between captures, which is the condition the
	 * whole pipelined design rests on.
	 */
	int64_t interval_ns;
	int64_t next_ns;
	uint64_t skipped;
	/* Frames the capture UI excluded, kept apart from the rate cap's skips
	 * because they answer a different question: not "was the desktop faster
	 * than the encoder" but "was the overlay up, and for how long". */
	uint64_t ui_skipped;
};

/* Waiting for the device does not collect its last packet. Drain before
 * deciding whether there is a file to keep, including on hot-unplug.
 * A failed tail still leaves earlier samples worth indexing. */
static bool az_recording_finish(struct az_recording *rec) {
	if (!rec->active)
		return false;
	rec->active = false;
	bool complete = true;
	if (rec->encoder->submitted) {
		void *tail = NULL;
		size_t len = 0;
		complete = avk_encoder_drain(rec->encoder, &tail, &len) &&
			avk_mp4_add_sample(rec->mp4, tail, len, AVK_MP4_TIMESCALE / 30);
		free(tail);
		if (complete)
			rec->frames++;
		else
			rec->dropped++;
	}

	bool saved = false;
	if (rec->frames)
		saved = avk_mp4_close(rec->mp4);
	else
		avk_mp4_abort(rec->mp4);
	rec->mp4 = NULL;
	avk_encoder_destroy(rec->encoder);
	rec->encoder = NULL;
	return saved && complete;
}
#endif
