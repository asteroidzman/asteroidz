#ifndef AZ_CLIENT_CONTENT_H
#define AZ_CLIENT_CONTENT_H

/*
 * ── CLIENT CONTENT ────────────────────────────────────────────────────────
 *
 * How a client's wl_buffer becomes an image AVK can sample, and when it is let
 * go -- one lifecycle, in one place:
 *
 *   commit             az_avk_surface_commit() and
 *                      az_avk_scene_content_notify(): taking ownership of
 *                      the buffer when the client commits, and starting its
 *                      copy off the frame path
 *   resolve for frame  az_avk_resolve_for_frame(): the image to draw, and
 *                      whether it is a previous generation; the acquire
 *                      fence and the surface owed a release point go into the
 *                      frame's struct az_client_frame, never a global
 *   frame done         az_avk_shm_drain() settles finished copies and repays
 *                      stale draws; az_avk_shm_staging_reap() gives staging
 *                      back. The release points themselves are attached at
 *                      handover, from the frame's az_client_frame.
 *
 * Part of az_avk.h's single translation unit: it uses the renderer state
 * (`avk`) declared there and is included from there.
 */

/* ── client buffer cache ────────────────────────────────────────────────── */

/*
 * A wlr_buffer's avk_image, hung off the buffer with wlr_addon.
 *
 * An addon rather than a lookup table on purpose: the entry is destroyed by
 * the buffer's own destruction, so there is no window in which the cache holds
 * a pointer to a buffer that is gone. A table keyed on the buffer pointer has
 * exactly that window, and it is the shape of bug that reproduces once a week.
 */
struct az_avk_buffer {
	struct wlr_addon addon;
	struct wl_list link;      /* az_avk.buffers */
	/*
	 * The pool this buffer belongs to, if a surface has committed it.
	 *
	 * A client is entitled to rotate several wl_buffers behind one surface,
	 * and the damage it posts is defined against the PREVIOUS SURFACE
	 * CONTENT -- not against the previous content of the buffer being
	 * committed. Those are the same thing only while a client keeps reusing
	 * one buffer. Rotate two, and the damage at commit N understates what
	 * differs from the copy AVK holds of the buffer last seen at commit N-2.
	 *
	 * So a commit's damage is owed to every buffer in the surface's pool, not
	 * just the one carrying it. Membership is what makes "every buffer" a
	 * question this file can answer.
	 */
	struct wl_list pool_link;  /* az_avk_surface.pool */
	/* The head of the pool this entry is in, so its SIBLINGS can be found.
	 * A pointer to the list rather than to the surface because az_avk_surface
	 * is declared far below this and the frame path needs the walk here. */
	struct wl_list *pool_head;
	/* The surface this buffer belongs to. Only ever used through the two
	 * accessors below, because az_avk_surface is declared much further down
	 * and the frame path needs the answer up here. */
	struct az_avk_surface *as;
	/* The frame number this buffer's acquire fence was already taken for.
	 * A buffer resolved twice in one frame -- two outputs, or a cache hit
	 * after the walk revisits it -- must not consume its fence twice. */
	uint64_t acquire_frame;
	struct wlr_buffer *buffer;
	struct avk_image *image;

	/* CPU-backed buffers have to be re-uploaded when their contents change,
	 * so they keep their staging buffer rather than reallocating it. */
	bool is_shm;
	/*
	 * TWO staging buffers, alternating, and the reason is a corruption bug.
	 *
	 * A copy out of staging is a GPU read that outlives the submission call:
	 * vkCmdCopyBufferToImage2 returns immediately and the transfer happens
	 * later. With one staging buffer the next upload's memcpy writes the very
	 * bytes that copy is still reading -- a host write-after-GPU-read hazard
	 * with nothing between them. The result on screen is horizontal bands,
	 * because the copy walks staging in row order and picks up whichever
	 * generation had reached each row.
	 *
	 * avk_upload_staging_ensure() cannot fix it: it returns early whenever the
	 * existing buffer is big enough, and it is asked about SIZE, not about who
	 * is still reading. The wait that protects the destination image
	 * (az_avk_shm_wait, on image->last_use) is the other direction and does
	 * not help either.
	 *
	 * The hazard predates the upload worker -- the synchronous path packs and
	 * submits back to back as well -- but it was hard to reach, because the
	 * next commit was a frame away and the transfer had usually finished. The
	 * worker made it reachable: settle() submits and the very next commit
	 * posts a memcpy into the same buffer, so a client committing every vblank
	 * hits it every vblank.
	 *
	 * Alternating means the slot being written is two submissions old, so
	 * az_avk_shm_staging_take() finds it complete and never waits in the
	 * steady state. shm_staging_waits counts the times it did, because "it
	 * never waits" is a claim and not an assumption.
	 */
	struct avk_upload upload[2];
	uint32_t upload_slot;   /* the slot the LAST copy used */
	/*
	 * The frame this entry last copied anything, so idle staging can be given
	 * back. See az_avk_shm_staging_reap(): staging used to be held until the
	 * wl_buffer was destroyed, and a client that keeps its old buffers alive
	 * -- Firefox does -- therefore held one staging buffer per buffer it had
	 * ever drawn, forever, while every NEW buffer had to allocate and fault a
	 * fresh one. Measured live: 79 cached entries, 68 allocations, and a
	 * retire queue with nothing in it to recycle.
	 *
	 * CLOCK_MONOTONIC, not a frame count. The first version counted frames and
	 * could not see idleness at all: a desktop with nothing moving produces no
	 * frames, so an entry that stopped drawing ten seconds ago still read as
	 * "used one frame ago" -- and the reap then ran only once the NEXT client
	 * was already allocating.
	 */
	uint64_t upload_ns;

	/* A frame drew this buffer's PREVIOUS generation rather than wait for the
	 * copy in flight. Whoever settles that copy owes a repaint, because the
	 * damage that would have caused one was consumed by the frame that
	 * skipped. */
	bool drew_stale;
	/* Which output actually drew it. The repaint is owed to that output and
	 * to no other: damaging every monitor made a two-output window redraw
	 * fully instead of partially, which avk-crossoutput-border-test.sh
	 * measures directly (it wants partial > full, and got 115 against 174). */
	struct wlr_output *stale_output;
	/* Where it was drawn, in LAYOUT coordinates, so the repaint owed for a
	 * late copy can be that rectangle instead of the whole output. A box
	 * rather than the scene node it came from: a node pointer would dangle,
	 * four ints cannot. */
	struct wlr_box stale_box;
	bool stale_box_valid;


	/* Set once nothing worked, so the failure is diagnosed once instead of
	 * once per frame for as long as the window is open. */
	bool failed;

	/* True when this entry was created from a wl_surface commit rather than
	 * discovered mid-frame. The distinction is the whole ownership rule: at
	 * commit the client's content is guaranteed valid, and later it is only
	 * valid by luck. */
	bool taken_at_commit;

	/*
	 * Which committed version of the pixels this is.
	 *
	 * The bug this exists to kill: `az_avk_image_for_buffer()` treated "this
	 * buffer was encountered while walking the scene" as "this buffer has new
	 * pixels", and re-uploaded a CPU buffer on every frame that drew it. On a
	 * two-monitor desktop with a full-screen wallpaper per output that was
	 * 41.5 MB of CPU->GPU copy per output frame, 924 GB over one session, and
	 * essentially all of a 6.6 ms CPU frame time -- for pixels that had not
	 * changed since the wallpaper was drawn once.
	 *
	 * The two are simply different questions. A window moving across the
	 * desktop damages a great deal of the output and changes nothing in the
	 * client's buffer.
	 *
	 * `content` is bumped only by an event that means new pixels became
	 * current; `uploaded` records which of those the GPU copy holds. Equal
	 * means there is nothing to do, however many frames look the buffer up.
	 *
	 * A counter and not a pointer comparison, deliberately. A client may
	 * reuse the same wl_buffer for a later commit with different pixels, so
	 * `buffer == cached_buffer` is not "the contents are unchanged" -- it is
	 * the naive cache that renders a terminal permanently frozen on its first
	 * frame.
	 */
	uint64_t content_generation;
	uint64_t uploaded_generation;

	/*
	 * WHICH pixels changed in the generations not yet uploaded, in
	 * buffer-local coordinates.
	 *
	 * A different region from anything the output knows about, and the
	 * distinction is the point of Phase 2. Source damage says what the client
	 * redrew; scene damage says what the compositor must recomposite. Moving a
	 * static terminal across the desktop produces a great deal of the second
	 * and none of the first.
	 *
	 * wlroots has already done the hard part: wlr_surface.buffer_damage is
	 * buffer-local, clipped to the buffer bounds, and has surface-coordinate
	 * damage folded in through the surface's scale, transform and viewport
	 * (wlr_compositor.c surface_update_damage). Redoing that arithmetic here
	 * would be a second implementation of it to keep in step.
	 *
	 * `pending_full` is the honest fallback: a generation whose damage is
	 * unknown or unrepresentable uploads the whole buffer ONCE, which is the
	 * correct answer and still nothing like uploading it every frame.
	 */
	pixman_region32_t pending_damage;
	bool pending_full;

	/*
	 * ── WHAT OF THIS IMAGE MATCHES THE CLIENT'S BUFFER ───────────────────
	 *
	 * In BUFFER pixels. Empty on a fresh image, whole after a full copy, and
	 * a region once copies are clipped to what anything can see.
	 *
	 * It exists because "copy only the visible part" turns undefined image
	 * contents from a contradiction into a bookkeeping problem: a texel
	 * outside this region holds whatever the allocation came with, and the
	 * frame path's job is to make sure nothing ever samples one. Damage
	 * subtracts from it (those texels are now stale), a copy adds to it.
	 *
	 * `planned` is the region the copy in flight will add once it lands. Kept
	 * on the entry rather than in the plan because the async path builds the
	 * plan at commit and applies it at settle, and at settle the region has to
	 * still be somewhere.
	 */
	pixman_region32_t uploaded;
	pixman_region32_t planned;
	/* Set by the frame's visibility pass: visible texels this image does not
	 * have. Repaired before the draw that would have sampled them. */
	pixman_region32_t shortfall;
	bool has_shortfall;

	/*
	 * ── THE COPY THAT IS HAPPENING SOMEWHERE ELSE ────────────────────────
	 *
	 * Non-NULL while a worker thread is copying this buffer's pixels into
	 * `upload`'s staging. The job carries the plan built at commit time, so
	 * `job_generation` -- not content_generation -- is what the image will
	 * hold once it settles; a commit landing while the job runs bumps the
	 * generation past it and is owed a second job.
	 *
	 * While a job is in flight this entry holds ONE thing it must give back: a
	 * wlr_buffer_lock(). wlr_compositor unlocks surface->current.buffer
	 * immediately after emitting the commit signal -- deliberately, so a wl_shm
	 * buffer can be released to the client the moment the compositor has copied
	 * it. Without the lock the client is free to draw into the memory the worker
	 * is reading, and the tearing would look like a client bug.
	 *
	 * IT DOES NOT HOLD wlr_buffer_begin_data_ptr_access(), and that is the
	 * whole correction to this design. That access is a plain bool with no
	 * nesting, and wlroots and SceneFX both take one on a client's committed
	 * buffer at moments we do not control -- see az_shm_source.h, which is where
	 * the pixels come from instead.
	 */
	struct avk_upload_job *job;
	uint64_t job_generation;
	/* Which of the two staging slots the worker is filling. The submit has to
	 * copy out of the slot the memcpy went into, and by the time it runs
	 * upload_slot may have moved on. */
	uint32_t job_slot;
	struct wl_list job_link;   /* az_avk.shm_jobs */

	/* AVK's own mapping of this buffer's wl_shm pool: what a deferred copy
	 * reads. Made on first deferred use and kept for the buffer's life, because
	 * a client's fd, offset and stride never change under it. */
	struct az_shm_source shm_source;

	/*
	 * The buffer's dimensions, COPIED at import rather than read back through
	 * entry->buffer when the stats are serialised.
	 *
	 * The stats path used to dereference the client's wlr_buffer at an
	 * arbitrary later moment, and a live reading of it once produced
	 * `height: 21861` -- 0x5565, the high half of a heap pointer, i.e. a read
	 * through freed-and-reused memory. That was never reproduced and
	 * inspection found no path by which an entry outlives its buffer (the
	 * addon that destroys it is attached to the buffer itself), so this does
	 * not claim to fix a lifetime bug.
	 *
	 * It removes the question. A diagnostic counter has no business holding a
	 * client pointer across time; the two numbers it wanted are immutable for
	 * a buffer's whole life and cost eight bytes to keep.
	 */
	uint32_t src_width, src_height;

	/* Per-source accounting, so "which surface is uploading the most" is a
	 * question with an answer instead of a guess. Cheap: five counters on an
	 * object that already exists, and read only over IPC. */
	uint64_t stat_generations;
	uint64_t stat_full_uploads;
	uint64_t stat_partial_uploads;
	uint64_t stat_upload_bytes;
	uint64_t stat_lookups;
};

struct az_avk_surface;
/*
 * The last image this surface successfully got onto the GPU, whatever buffer
 * carried it -- kept alive by the surface itself, so it survives that buffer
 * being destroyed. Defined below az_avk_surface; declared here because the
 * frame path is above it.
 */
static struct avk_image *az_avk_surface_last_good(struct az_avk_buffer *entry,
	uint64_t *generation);
/* The wlr_surface this buffer was committed by, or NULL. Needed to reach the
 * explicit-sync state, which hangs off the surface and not the buffer. */
static struct wlr_surface *az_avk_surface_wlr(struct az_avk_buffer *entry);
static void az_avk_surface_note_good(struct az_avk_buffer *entry);
static void az_avk_surface_adopt_image(struct az_avk_buffer *entry);

static void az_avk_buffer_destroy(struct az_avk_buffer *entry) {
	/*
	 * ── A COPY IN FLIGHT OUTRANKS EVERYTHING ELSE HERE ───────────────────
	 *
	 * The worker may be reading the client's mapping and writing this entry's
	 * staging buffer; freeing either underneath it is a use-after-free with a
	 * second thread as the accused.
	 *
	 * This should be unreachable, and by construction rather than by luck: a
	 * job holds a wlr_buffer_lock(), so the addon path (which runs from
	 * wlr_buffer_destroy, at n_locks == 0) cannot see one, and the teardown
	 * path drains every job before it walks this list. It is handled anyway,
	 * and handled WITHOUT giving the lock back here -- the unlock is deferred
	 * to the very end, past the free, because releasing the last reference to
	 * a buffer from inside its own entry's destructor re-enters this function.
	 */
	struct wlr_buffer *unlock_after = NULL;
	if (entry->job != NULL) {
		wlr_log(WLR_ERROR, "AVK: a buffer with a SHM copy in flight is being "
			"destroyed; waiting for the copy rather than freeing under it");
		avk_upload_worker_finish(avk.upload_worker, entry->job);
		wl_list_remove(&entry->job_link);
		wl_list_init(&entry->job_link);
		free(entry->job);
		entry->job = NULL;
		unlock_after = entry->buffer;
	}
	/* After the job has been finished above, and never before: unmapping the
	 * pages a worker is copying out of is the use-after-free this whole file is
	 * arranged to avoid. */
	az_shm_source_finish(&entry->shm_source);
	/* If this is the image its surface is keeping as the last known good one,
	 * the surface takes ownership instead and the retire below is skipped --
	 * the whole point is that it outlives this buffer. */
	az_avk_surface_adopt_image(entry);
	if (entry->image != NULL) {
		/* Retired against the timeline, not freed: a frame that sampled this
		 * image may still be in flight, and vkDestroyImage on an image the GPU
		 * is reading is undefined behaviour that usually survives long enough
		 * to be blamed on something else. */
		avk_retire_push(&avk.importer.retire, avk.device, entry->image->last_use,
			avk_image_destroy, entry->image);
		entry->image = NULL;
	}
	/* BOTH slots. Retiring only the one the last copy used would leak the
	 * other and, worse, destroy nothing while the GPU may still be reading
	 * it. */
	for (size_t s = 0; entry->is_shm && s < 2; s++) {
		if (entry->upload[s].buffer == VK_NULL_HANDLE) {
			continue;
		}
		struct avk_upload *up = calloc(1, sizeof(*up));
		if (up != NULL) {
			AVK_LIVE_INC(avk.device, avk_uploads);
			*up = entry->upload[s];
			/* Against the submission that actually read it. This used to be
			 * `current value + 1` -- a point no submission owns, chosen to
			 * mean "one more frame from now". During a session that is
			 * accidentally safe, because uploads and frames share one queue
			 * and so complete in submission order. At teardown it is a point
			 * nothing will ever signal, so the entry is destroyed by
			 * avk_retire_finish() with its stated precondition unmet -- which
			 * is indistinguishable, from inside the queue, from a genuine
			 * destroy-before-idle. */
			avk_retire_push(&avk.importer.retire, avk.device, up->last_use,
				avk_upload_retire, up);
		}
	}
	/* Out of its surface's pool before the memory goes: the list outlives the
	 * buffer, and a stale link is a use-after-free the next commit would walk
	 * straight into. */
	if (!wl_list_empty(&entry->pool_link)) {
		wl_list_remove(&entry->pool_link);
		wl_list_init(&entry->pool_link);
	}
	pixman_region32_fini(&entry->pending_damage);
	pixman_region32_fini(&entry->uploaded);
	pixman_region32_fini(&entry->planned);
	pixman_region32_fini(&entry->shortfall);
	wlr_addon_finish(&entry->addon);
	wl_list_remove(&entry->link);
	if (avk.client_images_cached > 0) {
		avk.client_images_cached--;
	}
	free(entry);
	/* Last, and after the free on purpose: this may be the reference that
	 * destroys the buffer, which would come straight back here. */
	if (unlock_after != NULL) {
		wlr_buffer_unlock(unlock_after);
	}
}

static void az_avk_buffer_addon_destroy(struct wlr_addon *addon) {
	struct az_avk_buffer *entry = wl_container_of(addon, entry, addon);
	az_avk_buffer_destroy(entry);
}

static const struct wlr_addon_interface az_avk_buffer_addon_impl = {
	.name = "az_avk_buffer",
	.destroy = az_avk_buffer_addon_destroy,
};

/*
 * What a buffer actually IS, decided without asking a renderer.
 *
 * The old path answered "can this be drawn?" with "does it have a
 * wlr_texture?", which is a question about a renderer rather than about the
 * buffer. This asks the buffer: it is a dma-buf, or it is CPU-readable, or it
 * is neither and nothing can draw it. A single-pixel buffer is CPU-readable
 * like any other and needs no special case -- it is called out here only
 * because it is the one buffer type that is neither client-allocated nor
 * shared memory, and a reader looking for it should find the answer.
 */
enum az_buffer_kind {
	AZ_BUFFER_NONE,
	AZ_BUFFER_DMABUF,
	AZ_BUFFER_DATA_PTR,
};

struct az_buffer_source {
	enum az_buffer_kind kind;
	struct wlr_dmabuf_attributes dmabuf;   /* AZ_BUFFER_DMABUF only */
};

static bool az_buffer_get_source(struct wlr_buffer *buffer,
		struct az_buffer_source *out) {
	*out = (struct az_buffer_source){ .kind = AZ_BUFFER_NONE };
	if (buffer == NULL) {
		return false;
	}
	if (wlr_buffer_get_dmabuf(buffer, &out->dmabuf)) {
		out->kind = AZ_BUFFER_DMABUF;
		return true;
	}
	/* Probed by opening and immediately closing the access window. The
	 * alternative -- inspecting buffer->impl -- is reaching into wlroots
	 * internals to learn something wlroots will answer if asked. */
	void *data = NULL;
	uint32_t format = 0;
	size_t stride = 0;
	if (wlr_buffer_begin_data_ptr_access(buffer,
			WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
		wlr_buffer_end_data_ptr_access(buffer);
		out->kind = AZ_BUFFER_DATA_PTR;
		return true;
	}
	return false;
}

/* wlroots' dma-buf attributes into AVK's. Two structs saying the same thing,
 * because the engine may not include a wlroots header -- the conversion is the
 * price of that isolation and it is three lines. */
static void az_avk_attribs_from_wlr(struct avk_dmabuf_attributes *dst,
		const struct wlr_dmabuf_attributes *src) {
	*dst = (struct avk_dmabuf_attributes){
		.width = src->width,
		.height = src->height,
		.format = src->format,
		.modifier = src->modifier,
		.n_planes = src->n_planes,
	};
	for (int i = 0; i < src->n_planes && i < AVK_MAX_PLANES; i++) {
		dst->offset[i] = src->offset[i];
		dst->stride[i] = src->stride[i];
		dst->fd[i] = src->fd[i];
	}
}

/*
 * ── WHERE THE COPY RUNS, AND WHY IT IS NOT HERE ──────────────────────────
 *
 * A wl_shm client's pixels reach the GPU by being copied out of the client's
 * mapping into staging, and the copy is real work: 6.5 MB per repaint from a
 * 1637x1160 Qt window, 26.5 GB in one session, memcpy at ~27% of all perf
 * samples with the compositor at 30% of a core while the mouse moved.
 *
 * Doing it on the compositor's thread is what made that a LATENCY bug rather
 * than a throughput one. The whole time it runs the event loop is not in
 * poll(), so libinput's fds are not read, and libinput says so:
 *
 *     USB Gaming Mouse: client bug: event processing lagging behind by 47-53ms
 *     Cherry Corded Device: ... lagging behind by 30ms
 *
 * Pointer AND keyboard, so not a device. The frame path was not the cause and
 * is not blamed here: its own handler counters read 4.8 ms worst case with
 * zero CPU sync waits while input was 53 ms late. The block was in the client
 * request path.
 *
 * There is no smaller copy available. That client reports 96.6% of its
 * surface as damaged per repaint (shm_damage_pixels vs shm_committed_pixels),
 * so the damage-rectangle path below is already doing everything it can; the
 * bytes have to move. And "tell the client to use dma-buf" is not a fix: wl_shm
 * is core protocol, any client may use it, and a compositor that stalls input
 * on it is broken regardless of what the client chose.
 *
 * So the copy moves to a worker thread (vulkan/image/avk_upload_worker.h) and
 * the main thread keeps only what must stay on one thread:
 *
 *   at COMMIT   decide what to copy, size staging, lock the buffer, open its
 *               data-ptr access, post the job. Microseconds.
 *   on the WORKER   the memcpy, and nothing else.
 *   at SETTLE   record the barriers and the copy, submit, close the access,
 *               unlock the buffer. Microseconds, and it happens either from
 *               the worker's eventfd -- the loop is in poll() anyway -- or
 *               from the frame that needs the pixels, whichever comes first.
 *
 * WHAT ORDERS THE GPU IS UNCHANGED. The submission still carries a timeline
 * wait on image->last_use and the same read-before-write barrier, still on the
 * main thread and therefore still in submission order against the frames. That
 * matters for more than tidiness: a change that removed the ordering along
 * with the wait would race the frames still sampling the image.
 */

/* Whether a copy may leave this thread at all. */
static bool az_avk_shm_async_enabled(void) {
	/*
	 * AZ_AVK_SYNC_UPLOAD=1 puts the copy back on the event loop.
	 *
	 * Not a fallback and not an escape hatch: it is the BEFORE arm of the
	 * measurement. The same binary, the same fixture and the same client, with
	 * the only difference being which thread runs memcpy -- which is the only
	 * way a before/after number on this is worth anything.
	 */
	return avk.upload_worker != NULL && !az_avk_env_flag("AZ_AVK_SYNC_UPLOAD");
}

static uint64_t az_avk_now_ns(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Main-thread nanoseconds spent moving client pixels, wherever they were
 * spent. The number that must collapse, and the one a "fix" that merely moved
 * the block from one handler to another could not fake. */
static void az_avk_note_copy_ns(uint64_t ns) {
	avk.shm_copy_samples++;
	avk.shm_copy_ns_sum += ns;
	if (ns > avk.shm_copy_ns_max) {
		avk.shm_copy_ns_max = ns;
	}
}

static uint64_t az_avk_region_area(const pixman_region32_t *region) {
	int n = 0;
	const pixman_box32_t *b = pixman_region32_rectangles(
		(pixman_region32_t *)region, &n);
	uint64_t area = 0;
	for (int i = 0; i < n; i++) {
		area += (uint64_t)(b[i].x2 - b[i].x1) * (uint64_t)(b[i].y2 - b[i].y1);
	}
	return area;
}

/*
 * Record what changed in a generation that has not been uploaded yet.
 *
 * Accumulated rather than replaced: several commits may land between two
 * frames, and the upload owes all of them. A NULL or empty region means the
 * source did not say, which is not the same as "nothing changed" -- it has to
 * become a full upload, because guessing the other way shows stale pixels.
 */
static void az_avk_note_source_damage(struct az_avk_buffer *entry,
		const pixman_region32_t *damage) {
	if (damage == NULL) {
		entry->pending_full = true;
		return;
	}
	pixman_region32_union(&entry->pending_damage, &entry->pending_damage,
		(pixman_region32_t *)damage);
	/* Those texels no longer match the client's buffer, so the image no longer
	 * has them. Without this the visible-region clip would look at an
	 * `uploaded` that says "already copied" and skip the redraw. */
	pixman_region32_subtract(&entry->uploaded, &entry->uploaded,
		(pixman_region32_t *)damage);
}

/* The GPU-side image for a CPU buffer, on first sight. Its own function
 * because both the synchronous path and the commit path need it before they
 * can plan anything, and duplicating it is how the two would come to disagree
 * about is_shm -- which decides whether the entry keeps a staging buffer at
 * all. */
static bool az_avk_shm_image_create(struct az_avk_buffer *entry,
		uint32_t format) {
	entry->image = avk_upload_image_create(avk.device, format,
		(uint32_t)entry->buffer->width, (uint32_t)entry->buffer->height,
		AVK_IMAGE_OWNED);
	if (entry->image == NULL) {
		return false;
	}
	entry->is_shm = true;
	/* A brand-new allocation. Whatever the driver handed back is not this
	 * client's pixels, and `uploaded` is the record of that. */
	pixman_region32_clear(&entry->uploaded);
	if (!avk.warned_shm) {
		avk.warned_shm = true;
		wlr_log(WLR_INFO, "AVK: a client is using CPU (SHM) buffers; these "
			"are copied to the GPU whenever the client changes them");
	}
	return true;
}

enum az_shm_plan_result {
	AZ_SHM_PLAN_FULL,      /* the whole buffer */
	AZ_SHM_PLAN_REGIONS,   /* only what the client said changed */
	AZ_SHM_PLAN_NOTHING,   /* the client reported no damage: believe it */
	AZ_SHM_PLAN_FAILED,
};

/*
 * What this generation owes the GPU, as a plan.
 *
 * Extracted so the synchronous path and the worker path decide identically.
 * They used to be one function, and the moment they were not, "the async path
 * ignores AZ_AVK_SOURCE_FULL" became a bug two break switches could not see.
 */
/* Defined with struct az_avk_surface: the union of everything any output has
 * been able to see of this surface at its current buffer size. */
static const pixman_region32_t *az_avk_surface_hint(struct az_avk_surface *as,
	int32_t width, int32_t height);

static enum az_shm_plan_result az_avk_shm_plan(struct az_avk_buffer *entry,
		uint32_t stride, struct avk_upload_plan *plan) {
	/*
	 * Whole buffer, or only the rectangles the client says it changed?
	 *
	 * Full whenever the answer is not certain: a first upload, a generation
	 * whose damage nobody reported, or more rectangles than the packed-copy
	 * path takes. One full upload for a generation is a correct answer and is
	 * still nothing like one per frame.
	 */
	bool want_full = entry->pending_full
		|| az_avk_env_flag("AZ_AVK_SOURCE_FULL");

	pixman_region32_clear(&entry->planned);

	pixman_region32_t want;
	pixman_region32_init(&want);
	if (want_full) {
		pixman_region32_union_rect(&want, &want, 0, 0,
			(unsigned)entry->buffer->width, (unsigned)entry->buffer->height);
	} else {
		pixman_region32_copy(&want, &entry->pending_damage);
		/*
		 * PLUS WHATEVER THIS IMAGE NEVER RECEIVED.
		 *
		 * Once copies are clipped to what is visible, an image can be missing
		 * texels that no damage will ever name again -- the client changed
		 * them while they were covered, the copy skipped them, and the damage
		 * was consumed. `uploaded` is the record of what the image actually
		 * has, so the difference is added back here and clipped by the same
		 * visibility below. Without it a window that is uncovered stays wrong
		 * until the client happens to repaint that exact rectangle.
		 */
		pixman_region32_t missing;
		pixman_region32_init_rect(&missing, 0, 0,
			(unsigned)entry->buffer->width, (unsigned)entry->buffer->height);
		pixman_region32_subtract(&missing, &missing, &entry->uploaded);
		pixman_region32_union(&want, &want, &missing);
		pixman_region32_fini(&missing);
	}

	/*
	 * ── DO NOT COPY WHAT NOTHING CAN SEE ──────────────────────────────────
	 *
	 * A copy into a part of the image that no draw samples is bytes across the
	 * PCIe bus and a page fault per page, for nothing. It is the compositor's
	 * largest recurring cost and most of it can be waste: Firefox's decoration
	 * frame is a 5128x2788 wl_shm buffer with its own opaque dma-buf
	 * subsurface over everything but a 20px margin, so 54.5MB is copied to
	 * show under a megabyte of border, thirteen times in two seconds while the
	 * window is being dragged.
	 *
	 * THE HINT IS A FRAME OLD AND ONLY EVER GROWS. It is the union of what
	 * every output could see of this surface since it took its current size,
	 * so a surface on two monitors is covered by both and stale visibility can
	 * only make this copy too large, never too small. What it cannot cover is
	 * the moment visibility grows -- a window uncovered, a tag switched -- and
	 * that is not left to the hint at all: the frame's own visibility pass
	 * compares what it is about to draw against `uploaded` and repairs the
	 * difference before the draw. See az_avk_frame_visibility().
	 */
	{
		const pixman_region32_t *hint = az_avk_surface_hint(entry->as,
			entry->buffer->width, entry->buffer->height);
		if (hint == NULL) {
			avk.plan_no_hint++;
		} else {
			pixman_region32_t clipped;
			pixman_region32_init(&clipped);
			pixman_region32_intersect(&clipped, &want,
				(pixman_region32_t *)hint);
			/*
			 * A region plan carries a fixed number of rectangles. The visible
			 * area's bounding box is a superset of what is owed and still a
			 * fraction of the buffer, so it is the safe simplification -- and
			 * it is taken of the CLIPPED region, never of `want`.
			 */
			if (pixman_region32_n_rects(&clipped) > AZ_AVK_MAX_DAMAGE_RECTS) {
				pixman_box32_t b = *pixman_region32_extents(&clipped);
				pixman_region32_clear(&clipped);
				pixman_region32_union_rect(&clipped, &clipped, b.x1, b.y1,
					(unsigned)(b.x2 - b.x1), (unsigned)(b.y2 - b.y1));
			}
			if (!pixman_region32_equal(&clipped, &want)) {
				avk.visible_clipped++;
				avk.visible_saved_px += az_avk_region_area(&want)
					- az_avk_region_area(&clipped);
				pixman_region32_copy(&want, &clipped);
				/* Clipped to visibility, a whole-buffer plan is a region
				 * plan -- that is the entire point. */
				want_full = false;
			}
			pixman_region32_fini(&clipped);
		}
	}

	int rect_count = 0;
	const pixman_box32_t *boxes = want_full ? NULL
		: pixman_region32_rectangles(&want, &rect_count);

	if (!want_full && rect_count == 0) {
		pixman_region32_fini(&want);
		/* A generation whose client reported no damage at all changed no
		 * pixels -- or whose every changed pixel is covered. wlroots' own
		 * texture path copies nothing here too. */
		return AZ_SHM_PLAN_NOTHING;
	}

	if (!want_full && rect_count <= AZ_AVK_MAX_DAMAGE_RECTS) {
		struct avk_upload_rect rects[AZ_AVK_MAX_DAMAGE_RECTS];
		uint32_t n = 0;
		for (int i = 0; i < rect_count; i++) {
			/* Clamped to the buffer, always. wlroots clips buffer_damage to
			 * the committed buffer bounds, but this copy reads a client's
			 * mapping and a rectangle that escaped that would read past it. */
			int32_t x1 = boxes[i].x1 < 0 ? 0 : boxes[i].x1;
			int32_t y1 = boxes[i].y1 < 0 ? 0 : boxes[i].y1;
			int32_t x2 = boxes[i].x2 > entry->buffer->width
				? entry->buffer->width : boxes[i].x2;
			int32_t y2 = boxes[i].y2 > entry->buffer->height
				? entry->buffer->height : boxes[i].y2;
			if (x2 <= x1 || y2 <= y1) {
				continue;
			}
			rects[n++] = (struct avk_upload_rect){
				.x = (uint32_t)x1, .y = (uint32_t)y1,
				.width = (uint32_t)(x2 - x1), .height = (uint32_t)(y2 - y1),
			};
		}
		if (n > 0 && avk_upload_plan_regions(plan, entry->image, stride,
				(uint32_t)entry->buffer->height, rects, n)) {
			/*
			 * NOTHING TO LOSE OUTSIDE THE RECTANGLES, and the copy path needs
			 * telling. It refuses a partial write into an image whose layout is
			 * still UNDEFINED, because the transition out of UNDEFINED may
			 * discard everything -- correct whenever there was something there.
			 * `uploaded` is the record of whether there was, and an empty one
			 * means this is the image's first copy and the rest of it is
			 * deliberately undefined.
			 *
			 * This is not an edge case, it is THE case: a client that allocates
			 * a fresh wl_buffer for every redraw gets a brand-new image every
			 * time, so every one of its clipped copies is a partial write into
			 * an UNDEFINED image. Firefox does exactly that at 54.5MB a redraw.
			 * Without this the copy was refused, the entry fell back to a whole
			 * upload on its next commit, and the saving quietly did not happen
			 * for the client the whole subsystem was built for.
			 */
			plan->no_prior_contents =
				!pixman_region32_not_empty(&entry->uploaded);
			/* EXACTLY what the copy will carry, taken from the rectangles the
			 * plan was built from rather than from `want` -- the clamp and the
			 * break switch above can both drop one, and an `uploaded` that
			 * claimed a texel the copy skipped is a stale pixel nothing would
			 * ever go back for. */
			for (uint32_t i = 0; i < n; i++) {
				pixman_region32_union_rect(&entry->planned, &entry->planned,
					(int)rects[i].x, (int)rects[i].y,
					rects[i].width, rects[i].height);
			}
			pixman_region32_fini(&want);
			return AZ_SHM_PLAN_REGIONS;
		}
		/* The partial path declined; fall through and do it whole rather than
		 * leaving the image holding a stale generation. */
	}
	pixman_region32_fini(&want);

	if (!avk_upload_plan_full(plan, entry->image, stride,
			(uint32_t)entry->buffer->height)) {
		return AZ_SHM_PLAN_FAILED;
	}
	pixman_region32_union_rect(&entry->planned, &entry->planned, 0, 0,
		(unsigned)entry->buffer->width, (unsigned)entry->buffer->height);
	return AZ_SHM_PLAN_FULL;
}

/* What a copy that has landed adds to the image. One place, so the synchronous
 * path and the worker path cannot come to disagree about it. */
static void az_avk_note_uploaded(struct az_avk_buffer *entry) {
	pixman_region32_union(&entry->uploaded, &entry->uploaded, &entry->planned);
	pixman_region32_clear(&entry->planned);
}

/* The ordering that keeps an upload behind the frames still sampling the
 * image. One place, so the sync path and the worker path cannot differ. */
static uint32_t az_avk_shm_wait(const struct az_avk_buffer *entry,
		VkSemaphoreSubmitInfo *wait) {
	*wait = (VkSemaphoreSubmitInfo){
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		.semaphore = avk.device->timeline,
		.value = entry->image->last_use,
		.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
	};
	return entry->image->last_use > 0 ? 1 : 0;
}

/*
 * Take the staging slot the next copy may write into, sized for `size`.
 *
 * The slot that is NOT the one the last copy used, so the host writes one
 * while the GPU may still be reading the other. See the comment on
 * az_avk_buffer.upload for what a single buffer did to the screen.
 *
 * Returns NULL if the slot could not be sized, in which case the caller does
 * what it already does when staging cannot be had: nothing, and try again on
 * the next commit. The slot is NOT committed to on failure -- upload_slot is
 * advanced by the caller once the copy is actually going to happen -- so a
 * failed attempt leaves the alternation where it was rather than skipping a
 * slot and landing back on the one the GPU is reading.
 */
static void az_avk_shm_staging_reap(void);

/*
 * ── STAGING IS SCRATCH SPACE, NOT STATE ───────────────────────────────────
 *
 * Give the slot back the moment its copy is submitted. Everything after that
 * belongs to the GPU, and the retire queue already knows how to wait for it --
 * which is also what puts the buffer in the warm cache for whoever needs one
 * next.
 *
 * It used to be held by the entry until its wl_buffer was destroyed, and that
 * is the wrong lifetime for the client this path exists for. Firefox presents
 * a NEW buffer per frame during activity and keeps the old ones, so every
 * frame was a new entry wanting its own 56MB, six of them inside 280ms on one
 * tag switch, each faulting its own pages: six 52ms copies where the pool
 * needed to hold two. Holding scratch space per buffer also held it for the
 * 57 buffers nobody was drawing.
 */
static void az_avk_shm_staging_release(struct az_avk_buffer *entry,
		uint32_t slot) {
	struct avk_upload *up = &entry->upload[slot];
	if (up->buffer == VK_NULL_HANDLE || avk.device == NULL) {
		return;
	}
	struct avk_upload *held = calloc(1, sizeof(*held));
	if (held == NULL) {
		/* Keep it on the entry rather than destroy it here: the GPU may still
		 * be reading, and the queue is what knows when it is not. */
		return;
	}
	AVK_LIVE_INC(avk.device, avk_uploads);
	*held = *up;
	memset(up, 0, sizeof(*up));
	avk.shm_staging_returned++;
	avk_retire_push(&avk.importer.retire, avk.device, held->last_use,
		avk_upload_retire, held);
}

static struct avk_upload *az_avk_shm_staging_take(struct az_avk_buffer *entry,
		VkDeviceSize size, uint32_t *slot_out) {
	uint32_t slot = entry->upload_slot ^ 1u;
	struct avk_upload *up = &entry->upload[slot];

	/*
	 * ── ASK THE IDLE ENTRIES BEFORE FAULTING A NEW ONE ────────────────────
	 *
	 * This slot has no buffer and the one wanted is big enough that creating
	 * it means a page fault per page -- 52ms for 56MB, on the thread that
	 * copies. Meanwhile a client that stopped drawing a second ago may be
	 * sitting on exactly such a buffer, doing nothing with it.
	 *
	 * On demand rather than only per frame, because per frame is too late in
	 * the case that matters: the allocation happens in a commit handler, and
	 * the frame that would have reaped comes after it. The reap pushes to the
	 * retire queue and avk_upload_staging_ensure() drains that queue on a
	 * cache miss, so the buffer is in the cache by the time it looks.
	 */
	if (up->buffer == VK_NULL_HANDLE && size >= (4u << 20)) {
		az_avk_shm_staging_reap();
	}

	/*
	 * Wait only if this slot is genuinely still in flight. Alternating makes
	 * that the two-submissions-ago case, which has normally long completed --
	 * so this is a poll that almost always answers immediately, not a fence
	 * wait on the event loop.
	 */
	if (up->last_use > 0
			&& avk_device_timeline_value(avk.device) < up->last_use) {
		uint64_t t0 = az_avk_now_ns();
		if (!avk_device_timeline_wait(avk.device, up->last_use, UINT64_MAX)) {
			return NULL;
		}
		uint64_t waited = az_avk_now_ns() - t0;
		avk.shm_staging_waits++;
		avk.shm_staging_wait_ns_sum += waited;
		if (waited > avk.shm_staging_wait_ns_max) {
			avk.shm_staging_wait_ns_max = waited;
		}
	}

	if (!avk_upload_staging_ensure(avk.device, up,
			avk.importer.upload_ring.retire, size)) {
		return NULL;
	}
	*slot_out = slot;
	return up;
}

/* Book-keeping for one completed upload, whichever path performed it. */
static void az_avk_shm_account(struct az_avk_buffer *entry,
		const struct avk_upload_plan *plan) {
	avk.shm_uploads++;
	avk.shm_upload_bytes += plan->bytes;
	entry->stat_upload_bytes += plan->bytes;
	if (plan->full) {
		avk.shm_full_uploads++;
		entry->stat_full_uploads++;
		avk.shm_damage_pixels +=
			(uint64_t)entry->buffer->width * (uint64_t)entry->buffer->height;
	} else {
		avk.shm_partial_uploads++;
		entry->stat_partial_uploads++;
		uint64_t damage_px = 0;
		for (uint32_t i = 0; i < plan->rect_count; i++) {
			damage_px += (uint64_t)plan->rects[i].width
				* (uint64_t)plan->rects[i].height;
		}
		avk.shm_damage_pixels += damage_px;
	}
	/* The image now holds different pixels behind the same identity -- see
	 * avk_image.content_seq. A partial upload counts: a wallpaper that changed
	 * only where it differs is still a new wallpaper. */
	entry->image->content_seq++;
}

/* Give back everything a job was holding on the client's behalf. The mapping is
 * NOT one of them: it belongs to the entry, not to the job, and outlives every
 * copy this buffer will ever be part of (az_shm_source.h). */
static void az_avk_shm_job_release(struct az_avk_buffer *entry) {
	wl_list_remove(&entry->job_link);
	wl_list_init(&entry->job_link);
	free(entry->job);
	entry->job = NULL;
	/* Last, because it may be the reference that keeps the buffer -- and this
	 * entry with it -- alive. */
	wlr_buffer_unlock(entry->buffer);
}

/*
 * Finish a copy that is in flight and put it on the GPU.
 *
 * `block` is the difference between "the worker says it is done" (the eventfd
 * drain, which must never wait) and "a frame needs these pixels now" (the
 * lookup, which has no choice). Returns true if the entry now holds
 * job_generation; false if nothing was settled.
 */
static bool az_avk_shm_job_settle(struct az_avk_buffer *entry, bool block) {
	if (entry->job == NULL) {
		return false;
	}
	if (!block && !avk_upload_job_done(entry->job)) {
		return false;
	}

	avk.shm_async_joins++;
	uint64_t waited = avk_upload_worker_finish(avk.upload_worker, entry->job);
	if (waited > 0) {
		avk.shm_async_join_waits++;
		avk.shm_async_join_ns_sum += waited;
		if (waited > avk.shm_async_join_ns_max) {
			avk.shm_async_join_ns_max = waited;
		}
		avk.frame_join_ns += waited;
		/*
		 * The wait is NOT recorded as a copy time.
		 *
		 * It used to be, and the consequence was that shm_copy_us_max and
		 * shm_async_join_us_max printed the same number and could never
		 * disagree -- so the one question they were read to answer, "is the
		 * copy slow or is the wait slow", had been defined away. The copy's
		 * own duration comes from the thread that performs it; see
		 * avk_upload_worker_timing() and shm_worker_pack_us_max.
		 */
	}

	VkSemaphoreSubmitInfo wait;
	uint32_t wait_count = az_avk_shm_wait(entry, &wait);
	/* The slot the WORKER filled, not the current one: another commit may have
	 * advanced upload_slot between the post and this submit. */
	bool ok = avk_upload_submit_packed(avk.device, &avk.importer.upload_ring,
		&entry->upload[entry->job_slot], entry->image, &entry->job->plan, &wait,
		wait_count) != 0;
	if (ok) {
		az_avk_shm_account(entry, &entry->job->plan);
		az_avk_note_uploaded(entry);
		entry->uploaded_generation = entry->job_generation;
		az_avk_surface_note_good(entry);
	} else {
		/* The pixels are in staging and nothing carried them across. The
		 * generation is NOT marked uploaded and the next attempt is forced
		 * whole, because the damage that described it has already been
		 * consumed by the plan that failed. */
		entry->pending_full = true;
	}
	az_avk_shm_staging_release(entry, entry->job_slot);
	az_avk_shm_job_release(entry);
	return ok;
}

/*
 * ── GIVE BACK THE STAGING OF ENTRIES THAT HAVE STOPPED DRAWING ────────────
 *
 * Staging was released only when its wl_buffer was destroyed. That is fine for
 * a client that presents a fresh buffer every frame and drops the old one --
 * contrib/wlrepaint --churn does, which is why every headless measurement of
 * the warm-buffer cache looked perfect. Real clients keep their old buffers:
 * measured on a live desktop, 79 cached entries, 68 staging allocations, and
 * `retire_entries_live` sitting at 0 -- nothing had been released, so the cache
 * had nothing to hand out and every new buffer faulted a fresh 56MB of it.
 *
 * An entry that has not copied anything for a second is not about to. Its
 * staging goes back through the retire queue, which is what puts it in the
 * cache and what guarantees the GPU is finished with it. The entry keeps its
 * image and its damage; only the scratch space goes.
 *
 * A second is chosen against how clients actually rotate: a pool of two or
 * three buffers touches each one every few frames, so this can only reach the
 * ones that have genuinely stopped.
 */
#define AZ_AVK_STAGING_IDLE_NS 1000000000ull

static void az_avk_shm_staging_reap(void) {
	if (avk.device == NULL) {
		return;
	}
	uint64_t now = az_avk_now_ns();
	struct az_avk_buffer *entry;
	wl_list_for_each(entry, &avk.buffers, link) {
		if (!entry->is_shm || entry->job != NULL) {
			continue;
		}
		if (entry->upload_ns == 0
				|| now - entry->upload_ns < AZ_AVK_STAGING_IDLE_NS) {
			continue;
		}
		for (size_t s = 0; s < 2; s++) {
			struct avk_upload *up = &entry->upload[s];
			if (up->buffer == VK_NULL_HANDLE) {
				continue;
			}
			struct avk_upload *held = calloc(1, sizeof(*held));
			if (held == NULL) {
				/* Keep it on the entry rather than destroy it here: the GPU
				 * may still be reading, and that is what the queue is for. */
				continue;
			}
			AVK_LIVE_INC(avk.device, avk_uploads);
			*held = *up;
			memset(up, 0, sizeof(*up));
			avk.shm_staging_reaped++;
			avk_retire_push(&avk.importer.retire, avk.device, held->last_use,
				avk_upload_retire, held);
		}
		/* Stamped so a still-idle entry is not walked into every frame. */
		entry->upload_ns = now;
	}
}

/*
 * Hand this entry's outstanding damage to the worker.
 *
 * Called from the commit handler, where the client's content is guaranteed to
 * be the committed one and where -- until this change -- the memcpy happened.
 * Returns true if a job is now in flight.
 *
 * The pixels come from AVK's OWN mapping of the client's pool, not from
 * wlr_buffer_begin_data_ptr_access(): that access is a plain bool that other
 * code takes on the same buffer inside the same commit signal, and holding it
 * across this function's return aborted the compositor. See az_shm_source.h.
 *
 * A buffer that is not a wl_shm pool buffer -- a wp_single_pixel_buffer_v1, one
 * of the compositor's own -- has no fd to map, so it is simply not deferred.
 * That is the right answer on its merits as well: those are four bytes and a
 * few kilobytes respectively, and a worker thread has nothing to offer them.
 */
static bool az_avk_shm_job_start(struct az_avk_buffer *entry) {
	if (entry->job != NULL || entry->image == NULL || entry->failed) {
		return false;
	}
	if (!az_avk_shm_async_enabled()) {
		return false;
	}

	uint32_t format = 0;
	uint32_t stride = 0;
	const void *data = az_shm_source_get(&entry->shm_source, entry->buffer,
		&stride, &format);
	if (data == NULL) {
		/* Not a mappable wl_shm buffer. The synchronous path handles it,
		 * exactly as it did before any of this existed. */
		return false;
	}

	avk.shm_committed_pixels +=
		(uint64_t)entry->buffer->width * (uint64_t)entry->buffer->height;

	struct avk_upload_plan plan;
	enum az_shm_plan_result res = az_avk_shm_plan(entry, stride, &plan);
	if (res == AZ_SHM_PLAN_NOTHING) {
		avk.shm_upload_skips++;
		entry->uploaded_generation = entry->content_generation;
		return false;
	}
	if (res == AZ_SHM_PLAN_FAILED) {
		return false;
	}
	uint32_t slot = 0;
	struct avk_upload *up = az_avk_shm_staging_take(entry, plan.total, &slot);
	if (up == NULL) {
		return false;
	}

	struct avk_upload_job *job = calloc(1, sizeof(*job));
	if (job == NULL) {
		return false;
	}
	job->plan = plan;
	job->src = data;
	job->dst = up->mapped;
	job->user = entry;

	/*
	 * The damage is cleared HERE, not when the copy lands.
	 *
	 * The plan already carries it. A commit arriving while the job runs unions
	 * its own damage into an empty region, which is then exactly what is still
	 * owed -- and the alternative, clearing on completion, would throw that
	 * newer damage away and freeze the surface on the generation the job
	 * happened to catch.
	 */
	pixman_region32_clear(&entry->pending_damage);
	entry->pending_full = false;
	entry->job = job;
	entry->job_generation = entry->content_generation;
	/* Committed to only now that the copy is certainly happening; see
	 * az_avk_shm_staging_take() on why a failed attempt must not advance it. */
	entry->job_slot = slot;
	entry->upload_slot = slot;
	entry->upload_ns = az_avk_now_ns();
	/* Released in az_avk_shm_job_release(); see the comment on
	 * az_avk_buffer.job for why the lock is necessary and the data-ptr access
	 * is not. */
	wlr_buffer_lock(entry->buffer);
	wl_list_insert(&avk.shm_jobs, &entry->job_link);
	avk.shm_async_jobs++;
	avk.shm_async_bytes += plan.bytes;
	avk_upload_worker_post(avk.upload_worker, job);
	return true;
}

/*
 * Upload a CPU-backed buffer into its cached image, allocating the image on
 * first sight, ON THIS THREAD.
 *
 * The fallback and the BEFORE arm both. Everything the worker path does is
 * here too, in the same order, with the memcpy in the middle instead of on
 * another thread -- which is the point: the two paths share the plan, the
 * ordering and the accounting, so what differs between them is only which
 * thread pays for the bytes.
 *
 * The awkward case, and the reason this function can succeed without reading
 * anything: wlroots wraps a client's buffer in a wlr_client_buffer, uploads it
 * into a wlr_texture, and then lets the client have the original back. Once
 * that happens the wlr_client_buffer answers "not a dma-buf" AND "not
 * CPU-readable" -- the only surviving copy of the pixels is inside a
 * wlr_texture, which is precisely the object this renderer may not touch.
 *
 * A statically-drawn surface -- a wallpaper, a menu, an icon -- hits that on
 * its second frame and every frame after. Failing there would blank exactly
 * the content that never changes. So: upload while the source is readable,
 * and keep the image we already have when it is not. That is correct for
 * static content and stale-by-at-most-nothing for it, because content that
 * does not change cannot go stale.
 */
static bool az_avk_upload_shm(struct az_avk_buffer *entry) {
	/*
	 * Timed step by step because the whole of it came out at 30ms for a 42x41
	 * buffer -- seven kilobytes. That is not copying, it is waiting, and the
	 * candidates fail differently: mapping the client's memory, taking a
	 * staging slot (which can wait on the GPU), the copy itself (measured at
	 * 8us across 113 of them), and the submit.
	 */
	uint64_t t_map = 0, t_take = 0, t_pack = 0, t_submit = 0;
	uint64_t step_t0 = az_avk_now_ns();
	void *data = NULL;
	uint32_t format = 0;
	size_t stride = 0;
	if (!wlr_buffer_begin_data_ptr_access(entry->buffer,
			WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
		avk.shm_source_unreadable++;
		if (entry->image != NULL) {
			if (!avk.warned_shm_source_gone) {
				avk.warned_shm_source_gone = true;
				wlr_log(WLR_INFO, "AVK: wlroots has taken a CPU buffer back "
					"from us after uploading it to a texture; AVK keeps the "
					"copy it made, so static content stays correct and "
					"changing content would freeze");
			}
			return true;
		}
		/* Said out loud. A buffer that is neither a dma-buf nor CPU-readable
		 * and that we have never managed to copy has no route onto the GPU at
		 * all, and the whole point of this subsystem is that such a buffer
		 * produces a diagnosis rather than a blank window. */
		wlr_log(WLR_ERROR, "AVK: a %dx%d buffer is neither a dma-buf nor "
			"CPU-readable and was never copied; it cannot be drawn",
			entry->buffer->width, entry->buffer->height);
		return false;
	}

	bool ok = false;
	if (entry->image == NULL) {
		if (!az_avk_shm_image_create(entry, format)) {
			goto out;
		}
	}

	avk.shm_committed_pixels +=
		(uint64_t)entry->buffer->width * (uint64_t)entry->buffer->height;

	struct avk_upload_plan plan;
	enum az_shm_plan_result res = az_avk_shm_plan(entry, (uint32_t)stride,
		&plan);
	if (res == AZ_SHM_PLAN_FAILED) {
		avk.shm_plan_failed++;
	}
	if (res == AZ_SHM_PLAN_NOTHING) {
		wlr_buffer_end_data_ptr_access(entry->buffer);
		avk.shm_upload_skips++;
		/*
		 * SATISFIED, not deferred -- and the asynchronous path has always said
		 * so while this one did not. It mattered little while "nothing to
		 * copy" meant only "the client reported no damage"; with the copies
		 * clipped to what is visible it also means "everything that changed is
		 * covered", which a partly hidden window can hit on every generation.
		 * Left unsaid, the generation never matches and the frame path resolves
		 * this entry the long way round for as long as the window stays
		 * covered. What the image is actually holding is in `uploaded`, which
		 * is the record that makes this safe to claim.
		 */
		entry->uploaded_generation = entry->content_generation;
		return true;
	}
	if (res == AZ_SHM_PLAN_FAILED) {
		goto out;
	}
	/* Alternating here too. The synchronous path packs and submits back to
	 * back, so its window is narrow, but it is the same host-write-over-a-
	 * GPU-read and it is the path a single-pixel or unmappable buffer always
	 * takes -- the two paths are not allowed to differ about this. */
	uint32_t slot = 0;
	t_map = az_avk_now_ns() - step_t0;
	step_t0 = az_avk_now_ns();
	struct avk_upload *up = az_avk_shm_staging_take(entry, plan.total, &slot);
	t_take = az_avk_now_ns() - step_t0;
	step_t0 = az_avk_now_ns();
	if (up == NULL) {
		avk.shm_staging_unavailable++;
		goto out;
	}
	entry->upload_slot = slot;
	entry->upload_ns = az_avk_now_ns();

	/* THE BLOCK. Timed rather than described, because a claim about how long
	 * the event loop is held is worth nothing without the number. */
	uint64_t t0 = az_avk_now_ns();
	avk_upload_pack(&plan, data, up->mapped);
	az_avk_note_copy_ns(az_avk_now_ns() - t0);
	avk.shm_sync_copies++;
	t_pack = az_avk_now_ns() - step_t0;
	step_t0 = az_avk_now_ns();

	VkSemaphoreSubmitInfo wait;
	uint32_t wait_count = az_avk_shm_wait(entry, &wait);
	ok = avk_upload_submit_packed(avk.device, &avk.importer.upload_ring,
		up, entry->image, &plan, &wait, wait_count) != 0;
	if (!ok) {
		avk.shm_submit_failed++;
	}
	t_submit = az_avk_now_ns() - step_t0;
	if (t_map + t_take + t_pack + t_submit > 5000000ull) {
		avk_log(AVK_ERROR, "slow sync upload of %dx%d: map %" PRIu64
			"us + take %" PRIu64 "us + pack %" PRIu64 "us + submit %" PRIu64
			"us", entry->buffer->width, entry->buffer->height,
			t_map / 1000, t_take / 1000, t_pack / 1000, t_submit / 1000);
	}
	if (ok) {
		az_avk_shm_account(entry, &plan);
		az_avk_note_uploaded(entry);
		pixman_region32_clear(&entry->pending_damage);
		entry->pending_full = false;
		az_avk_surface_note_good(entry);
	}
	az_avk_shm_staging_release(entry, slot);

out:
	wlr_buffer_end_data_ptr_access(entry->buffer);
	return ok;
}

/*
 * Bring an entry's image up to its committed content, whatever it takes.
 *
 * The frame path's entry point, and the one place that decides between joining
 * a copy already in flight and doing one here. Both outcomes are possible on a
 * healthy system: a client that commits in the same dispatch round as the
 * frame gives the worker no time at all.
 */
/*
 * ── CLIENT CONTENT, FOR ONE FRAME ─────────────────────────────────────────
 *
 * What resolving client buffers for a frame collects, owned by that frame
 * (struct az_avk_frame) and handed down to the resolves -- never left on the
 * renderer's globals for a later step to find. A resolve at commit time has
 * no frame and passes NULL.
 */
struct az_client_frame {
	/* The output being recorded, so a decision taken deep in the walk can say
	 * WHICH output it was taken for. */
	struct wlr_output *output;
	/* avk.frame_attempt for this build. */
	uint64_t attempt;
	/*
	 * ── CLIENT ACQUIRE FENCES FOR THIS FRAME ─────────────────────────────
	 *
	 * AVK sampled every client's dma-buf with no producer->consumer ordering
	 * at all: no explicit acquire point, and no implicit dma-buf fence
	 * either. It waits for the display engine before overwriting its OWN
	 * targets (az_avk_target_acquire) -- that machinery was simply never
	 * pointed at client buffers.
	 *
	 * The consequence is a compositor that may read a client's buffer while
	 * the client's GPU work is still writing it. That is the defect the
	 * per-app `no-scanout` window rule has been standing in front of, and it
	 * is not gamescope-specific: it applies to every dma-buf client.
	 *
	 * Fences are collected during the walk and imported just before submit,
	 * because importing is per-submission: a sync_file import is consumed by
	 * the wait that uses it.
	 */
	int acquire_fds[AZ_AVK_MAX_ACQUIRE];
	uint32_t acquire_count;
	bool acquire_failed;
	/*
	 * Surfaces this frame sampled that use explicit sync, so each can be told
	 * WHEN the read finished. Collected even when the surface attached no
	 * acquire fence: releasing is owed either way, and wlroots' default -- to
	 * signal the release point at the client's next commit, ungated by any
	 * GPU work -- tells a client its buffer is free while the compositor is
	 * still reading it.
	 */
	struct wlr_surface *surfaces[AZ_AVK_MAX_ACQUIRE];
	uint32_t surface_count;
	/* Time inside resolve-for-frame, and how many resolves built a new
	 * image. */
	uint64_t resolve_ns;
	uint64_t resolve_creates;
};

/* What resolve-for-frame hands back: the image to draw, and -- when it is a
 * previous generation because the newest copy has not landed -- the entry that
 * now owes a repaint. */
struct az_client_resolved {
	struct avk_image *image;
	struct az_avk_buffer *stale;
};

/*
 * The NEWEST generation this surface has actually got onto the GPU, wherever it
 * lives -- `entry`'s own image, a sibling in the same pool, or the fallback the
 * surface kept.
 *
 * A client that allocates a FRESH wl_buffer per generation -- which GDK does,
 * at 56MB a time -- gives every commit a buffer with no image and no uploaded
 * generation, so "draw the previous generation instead of waiting" had nothing
 * to draw and waited anyway. That was half the remaining stalls: 56 frames took
 * the non-blocking path while 109 joins still blocked.
 *
 * The previous generation is not gone, though. It is on a sibling buffer in the
 * same surface's pool, already uploaded, and the same size -- so it is exactly
 * the frame-old-but-correct image the blocking path was waiting to replace.
 *
 * EVERY CANDIDATE IS RANKED BY GENERATION, INCLUDING THE ENTRY'S OWN, and that
 * is the whole point of this function rather than an implementation detail.
 * `entry` is a buffer the client RECYCLED: whatever image it still holds is
 * from the last time this particular buffer was used, which for an N-buffered
 * client is a full pool rotation back and not one frame. Preferring it because
 * it happened to be attached to the entry in hand -- which is what this code
 * did -- draws content OLDER than a sibling that is sitting right there and
 * newer. On a wallpaper surface the two generations are entirely different
 * pictures, so the previous wallpaper flickered back through after the new one
 * was already up. Anything that reintroduces a "use this one because it is
 * ours" shortcut brings that back.
 *
 * Dimensions are checked rather than assumed: a surface that resized has
 * siblings of the old size, and drawing one would be a stretched window rather
 * than a stale one.
 */
static struct avk_image *az_avk_shm_newest_image(struct az_avk_buffer *entry) {
	if (entry->buffer == NULL) {
		return NULL;
	}
	struct avk_image *best = NULL;
	uint64_t best_gen = 0;

	/* A candidate, not the answer. See above. */
	if (entry->image != NULL && entry->uploaded_generation > 0) {
		best = entry->image;
		best_gen = entry->uploaded_generation;
	}

	uint32_t seen = 0;
	if (entry->pool_head != NULL) {
		struct az_avk_buffer *sib;
		wl_list_for_each(sib, entry->pool_head, pool_link) {
			seen++;
			if (sib == entry || sib->image == NULL
					|| sib->uploaded_generation == 0
					|| sib->buffer == NULL) {
				continue;
			}
			if (sib->buffer->width != entry->buffer->width
					|| sib->buffer->height != entry->buffer->height) {
				continue;
			}
			if (sib->uploaded_generation > best_gen) {
				best_gen = sib->uploaded_generation;
				best = sib->image;
			}
		}
	} else if (best == NULL) {
		avk.shm_stale_no_pool++;
	}

	/*
	 * The surface's own fallback, which outlives the pool: a client that
	 * allocates a fresh buffer per generation and destroys the old one leaves a
	 * pool full of buffers that are all still being copied, and the generation
	 * that finished has already gone. The image it produced has not gone,
	 * because the surface kept it.
	 *
	 * Ranked like everything else, so it wins only when it is genuinely newer.
	 */
	uint64_t lg_gen = 0;
	struct avk_image *lg = az_avk_surface_last_good(entry, &lg_gen);
	if (lg != NULL && (best == NULL || lg_gen > best_gen)) {
		avk.shm_stale_from_surface++;
		return lg;
	}
	/* How big the pool was when the answer was no. A pool of one is a client
	 * whose old buffers are already gone; a pool of many that still yields
	 * nothing means the siblings are all unuploaded too, and the copies are
	 * simply not keeping up. */
	if (best == NULL) {
		avk.shm_stale_no_sibling++;
		avk.shm_stale_pool_size_sum += seen;
		avk.shm_stale_pool_samples++;
	}
	return best;
}

static struct avk_image *az_avk_shm_bring_current(struct az_avk_buffer *entry,
		const struct az_client_frame *cf, struct az_avk_buffer **stale_out) {
	if (entry->job != NULL) {
		/*
		 * ── THE FRAME DOES NOT WAIT FOR A COPY ───────────────────────────
		 *
		 * Blocking here is what put the memcpy back on the critical path
		 * after it had been moved off it. One Firefox surface commits 56MB a
		 * generation; a 56MB block streams at about 1GB/s, so the frame that
		 * needed it waited ~50ms, and 155 such frames in one session came to
		 * 9.2 seconds of blocked event loop. libinput reported the same
		 * numbers back as input lag.
		 *
		 * If the surface has a generation on the GPU anywhere, drawing the
		 * NEWEST one is a far better answer than a compositor that stops for
		 * three vblanks. The copy lands on the worker's eventfd and the settle
		 * repaints -- see `drew_stale`.
		 *
		 * Newest, not nearest. An earlier version took whatever image the entry
		 * in hand already had, reasoning that it was "a frame old and
		 * correct-as-of-then". It is not a frame old: the entry is a RECYCLED
		 * client buffer, so its image is a full pool rotation behind, and that
		 * shortcut drew content older than a sibling standing right next to it.
		 * See az_avk_shm_newest_image().
		 *
		 * The image having NO content is the one case that must still wait:
		 * there is nothing to draw, and drawing nothing is a black window.
		 */
		if (!avk_upload_job_done(entry->job)
				&& !az_avk_env_flag("AZ_AVK_NO_STALE")) {
			/* AZ_AVK_NO_STALE: block instead of showing a previous
			 * generation. Diagnostic only -- it puts the copy back on the
			 * critical path, which is the whole thing this avoids. It exists
			 * so "did a capture catch a stale frame" is answerable. */
			struct avk_image *stale = az_avk_shm_newest_image(entry);
			if (stale != NULL) {
				entry->drew_stale = true;
				entry->stale_output = cf != NULL ? cf->output : NULL;
				entry->stale_box_valid = false;
				if (stale_out != NULL) {
					*stale_out = entry;
				}
				avk.shm_stale_frames++;
				return stale;
			}
			/* Nothing anywhere on this surface has ever reached the GPU. There
			 * is no previous frame to show, and showing nothing is a black
			 * window, so this one waits. */
		}
		az_avk_shm_job_settle(entry, true);
		if (entry->uploaded_generation == entry->content_generation) {
			return entry->image;
		}
		/* A newer generation landed while that one was in flight. Nothing is
		 * in flight for it, so it is this thread's to do. */
	}
	if (!az_avk_upload_shm(entry)) {
		return NULL;
	}
	entry->uploaded_generation = entry->content_generation;
	return entry->image;
}

/*
 * Settle every copy the worker has finished. Never waits.
 *
 * Driven by the worker's eventfd, so the submission happens in the dispatch
 * round the copy completed in and the client gets its buffer back without
 * waiting for a frame. Also called at the top of a frame, because an eventfd
 * that fires while the loop is busy elsewhere would otherwise leave the pixels
 * sitting in staging until the next wakeup.
 */
static void az_avk_shm_drain(void) {
	/*
	 * Rescanned from the head rather than walked, even with the _safe form of
	 * the macro.
	 *
	 * Settling a job gives back the wlr_buffer_lock() it was holding, and that
	 * unlock can destroy the buffer -- which destroys its entry, and could in
	 * principle destroy another entry with it. `_safe` protects the CURRENT
	 * element and the NEXT one; it does not protect a cursor from an element
	 * two along being freed. The list is one entry per surface with a copy in
	 * flight, so the rescan is over single digits.
	 */
	bool progress = true;
	while (progress) {
		progress = false;
		struct az_avk_buffer *entry;
		wl_list_for_each(entry, &avk.shm_jobs, job_link) {
			if (entry->job != NULL && avk_upload_job_done(entry->job)) {
				bool owed = entry->drew_stale;
				entry->drew_stale = false;
				/* Read before the settle; cleared after the repaint below. */
				az_avk_shm_job_settle(entry, false);
				if (owed) {
					/*
					 * A frame showed the previous generation and consumed the
					 * damage that described this one. Nothing else will ask
					 * for a repaint -- a client that committed once and went
					 * quiet would sit a generation stale forever -- so the
					 * repaint is asked for here.
					 *
					 * ONLY on the output that actually drew it. The first
					 * version damaged every monitor, on the grounds that the
					 * entry did not know which one it had reached. It does
					 * now, and the difference is measurable: a window
					 * spanning two outputs went from redrawing partially to
					 * redrawing fully, because the output that never showed
					 * the surface was being told its whole surface changed.
					 * avk-crossoutput-border-test.sh asserts partial > full
					 * and read 115 against 174.
					 *
					 * Still whole-output rather than the surface's own
					 * region: AVK has no path from a wlr_surface to its scene
					 * node, so the region is not available here. Bounded by
					 * how often a copy outruns a frame on that one output.
					 */
					Monitor *dm;
					uint32_t paid = 0;
					wl_list_for_each(dm, &mons, link) {
						if (dm->scene_output == NULL || dm->wlr_output == NULL
								|| !dm->wlr_output->enabled) {
							continue;
						}
						if (entry->stale_box_valid) {
							/*
							 * EVERY OUTPUT THE RECTANGLE COVERS, which is not
							 * the same as "the output that drew it".
							 *
							 * `stale_output` is ONE pointer, and one entry can
							 * draw stale on several outputs in a single frame
							 * cycle -- a surface straddling a monitor edge does
							 * it every time. The later draw overwrote the
							 * earlier, so the first output's repaint debt was
							 * dropped and its pixels stayed as they were until
							 * something unrelated damaged them. A wallpaper
							 * covering both monitors came back on one of them
							 * and stayed until a window closed over it: the
							 * content was never wrong, it was simply never
							 * asked for again.
							 *
							 * Layout coords on both sides, so this intersection
							 * is the whole test for "did this output show it",
							 * and an output the surface never reached takes
							 * nothing.
							 */
							if (entry->stale_box.x >= dm->m.x + dm->m.width
									|| entry->stale_box.y
										>= dm->m.y + dm->m.height
									|| entry->stale_box.x
										+ entry->stale_box.width <= dm->m.x
									|| entry->stale_box.y
										+ entry->stale_box.height <= dm->m.y) {
								continue;
							}
							/*
							 * The rectangle it was drawn at, in this output's
							 * buffer pixels: layout coords less the output's
							 * origin, times its scale.
							 *
							 * Whole-output damage here cost a real regression
							 * twice. avk-crossoutput-border-test.sh caught it
							 * across outputs (partial 115 against full 174)
							 * and avk-rounded-persist-test.sh caught what was
							 * left on a single output (partial 171 against
							 * full 196) -- a late copy was making every frame
							 * a full redraw.
							 */
							double sc = dm->wlr_output->scale;
							struct wlr_box b = {
								.x = (int)((entry->stale_box.x - dm->m.x) * sc),
								.y = (int)((entry->stale_box.y - dm->m.y) * sc),
								.width = (int)(entry->stale_box.width * sc) + 1,
								.height = (int)(entry->stale_box.height * sc) + 1,
							};
							wlr_damage_ring_add_box(
								&dm->scene_output->damage_ring, &b);
						} else {
							/*
							 * No box was recorded -- the node had no layout
							 * coords, so there is no rectangle to intersect and
							 * no way to tell which outputs showed it. Whole
							 * output, and ONLY the one recorded: without a box
							 * this is the every-monitor damage that
							 * avk-crossoutput-border-test.sh exists to catch, so
							 * it stays narrow at the cost of being incomplete on
							 * the rare surface that has no coords AND spans two
							 * outputs.
							 */
							if (dm->wlr_output != entry->stale_output) {
								continue;
							}
							wlr_damage_ring_add_whole(
								&dm->scene_output->damage_ring);
						}
						wlr_output_schedule_frame(dm->wlr_output);
						paid++;
					}
					if (paid >= 2) {
						avk.shm_stale_multi_output_repaints++;
					}
					entry->stale_box_valid = false;
				}
				progress = true;
				break;
			}
		}
	}
}

/* Settle everything, waiting. For teardown and for the paths that must not
 * leave a client's buffer locked behind them. */
static void az_avk_shm_drain_blocking(void) {
	/* Always the head, for the reason in az_avk_shm_drain(). Terminates
	 * because settling removes that entry from this list. */
	while (!wl_list_empty(&avk.shm_jobs)) {
		struct wl_list *node = avk.shm_jobs.next;
		struct az_avk_buffer *entry = wl_container_of(node, entry, job_link);
		az_avk_shm_job_settle(entry, true);
		if (avk.shm_jobs.next == node) {
			/* Cannot happen -- settling with block=true always releases -- but
			 * a list this loop cannot shorten would hang the compositor at
			 * shutdown, and that is not a thing to leave to an argument. The
			 * comparison is of pointers only; `entry` may already be freed. */
			wlr_log(WLR_ERROR, "AVK: an in-flight SHM copy would not settle");
			break;
		}
	}
}

static int az_avk_upload_worker_readable(int fd, uint32_t mask, void *data) {
	(void)mask;
	(void)data;
	uint64_t count = 0;
	while (read(fd, &count, sizeof(count)) < 0 && errno == EINTR) {
		/* retry */
	}
	az_avk_shm_drain();
	return 0;
}

/*
 * Take this client buffer's acquire fence, once per frame.
 *
 * Explicit first: a client using wp_linux_drm_syncobj_v1 states an acquire
 * timeline point and deliberately attaches NO implicit fence to the dma-buf,
 * so reading the dma-buf's fences would find nothing and the wait would be
 * silently skipped -- the exact failure this protocol exists to make
 * impossible. Implicit second, for every client that does not use it.
 *
 * The fd is owned from here until the frame imports it.
 */
static void az_avk_collect_acquire(struct az_client_frame *cf,
		struct az_avk_buffer *entry) {
	if (cf == NULL || entry == NULL || entry->is_shm) {
		return;
	}
	/* Once per frame per buffer: the same buffer resolves again on a second
	 * output and on every cache hit, and a sync_file may be waited on once. */
	if (entry->acquire_frame == cf->attempt) {
		return;
	}
	entry->acquire_frame = cf->attempt;

	int fence = -1;
	bool explicit_point = false;
	struct wlr_surface *surface = az_avk_surface_wlr(entry);
	if (surface != NULL) {
		struct wlr_linux_drm_syncobj_surface_v1_state *st =
			wlr_linux_drm_syncobj_v1_get_surface_state(surface);
		if (st != NULL) {
			/* Owed a release point whether or not it stated an acquire one. */
			if (cf->surface_count < AZ_AVK_MAX_ACQUIRE) {
				cf->surfaces[cf->surface_count++] = surface;
			} else {
				avk.release_points_dropped++;
				cf->acquire_failed = true;
			}
		}
		if (st != NULL && st->acquire_timeline != NULL) {
			fence = wlr_drm_syncobj_timeline_export_sync_file(
				st->acquire_timeline, st->acquire_point);
			explicit_point = true;
			if (fence < 0) {
				cf->acquire_failed = true;
			}
		}
	}
	if (fence < 0 && !explicit_point) {
		struct wlr_dmabuf_attributes dmabuf;
		if (wlr_buffer_get_dmabuf(entry->buffer, &dmabuf)
				&& dmabuf.n_planes >= 1) {
			/* As a READER: we want whatever wrote it to be finished. Asking
			 * as a writer would also return other readers' fences, which we
			 * have no reason to wait for. */
			if (!avk_sync_dmabuf_fences(dmabuf.fd[0], DMA_BUF_SYNC_READ,
					&fence)) {
				fence = -1;
				cf->acquire_failed = true;
			}
		}
	}
	if (fence < 0) {
		/* Nothing to wait for: no fence on the buffer means nothing is
		 * writing it. Not an error and not counted as one. */
		return;
	}
	if (cf->acquire_count >= AZ_AVK_MAX_ACQUIRE) {
		/* Refuse this frame rather than sample a client without its fence. */
		avk.acquire_dropped++;
		cf->acquire_failed = true;
		close(fence);
		return;
	}
	cf->acquire_fds[cf->acquire_count++] = fence;
	if (explicit_point) {
		avk.acquire_explicit++;
	} else {
		avk.acquire_implicit++;
	}
}

/* Defined with struct az_avk_surface. Declared here because first sight has to
 * associate the buffer with its surface BEFORE the copy is planned -- see
 * below. */
static void az_avk_pool_add(struct az_avk_surface *as,
	struct az_avk_buffer *entry);

/*
 * The avk_image for a wlr_buffer, importing it on first sight.
 *
 * Returns NULL when the buffer cannot be represented on the GPU at all, having
 * said why. The caller drops the command rather than drawing black -- a black
 * rectangle where a window should be is the failure mode this whole subsystem
 * exists to remove, and reproducing it in the new path would be absurd.
 *
 * `async` says the caller is the COMMIT handler, which is the one caller that
 * is holding up the event loop and the one that may hand the copy to the
 * worker. Every other caller is the frame, which needs the pixels now.
 */
static struct avk_image *az_avk_image_for_buffer_ex(struct wlr_buffer *buffer,
		bool async, struct az_avk_surface *as, struct az_client_frame *cf,
		struct az_avk_buffer **stale_out) {
	struct wlr_addon *addon = wlr_addon_find(&buffer->addons, &avk,
		&az_avk_buffer_addon_impl);
	struct az_avk_buffer *entry = NULL;
	if (addon != NULL) {
		entry = wl_container_of(addon, entry, addon);
		if (entry->failed) {
			/* Remembered, so a buffer nothing can import costs one log line
			 * and one pointer comparison rather than a fresh diagnosis at
			 * every refresh. */
			return NULL;
		}
		avk.cache_hits++;
		if (entry->is_shm) {
			entry->stat_lookups++;
			/*
			 * Lookup, not upload. The copy happens only for a generation the
			 * GPU does not already hold -- see content_generation.
			 *
			 * Two ways this can be wrong, both of them plausible: uploading
			 * unconditionally costs 924 GB a session for correct pixels, and
			 * caching on the buffer POINTER is free and permanently wrong the
			 * moment a client reuses a wl_buffer -- which looks fine against
			 * every toolkit that rotates a buffer pool.
			 */
			if (entry->uploaded_generation == entry->content_generation
					&& entry->job == NULL) {
				avk.shm_upload_skips++;
				return entry->image;
			}
			/* May be a SIBLING's image -- the previous generation of the
			 * same surface -- when this buffer's copy is still in flight. */
			return az_avk_shm_bring_current(entry, cf, stale_out);
		}
		az_avk_collect_acquire(cf, entry);
		return entry->image;
	}
	avk.cache_misses++;

	entry = calloc(1, sizeof(*entry));
	if (entry == NULL) {
		return NULL;
	}
	entry->buffer = buffer;
	/* Empty means "in no pool"; az_avk_pool_add() and the destroy path both
	 * rely on being able to ask. */
	wl_list_init(&entry->pool_link);
	/* Likewise for the in-flight-copy list: a zeroed wl_list is not an empty
	 * one, and wl_list_remove() on it writes through a NULL. */
	wl_list_init(&entry->job_link);
	pixman_region32_init(&entry->pending_damage);
	pixman_region32_init(&entry->uploaded);
	pixman_region32_init(&entry->planned);
	pixman_region32_init(&entry->shortfall);
	/* Nothing is on the GPU yet, so the first upload is necessarily whole. */
	entry->pending_full = true;
	wlr_addon_init(&entry->addon, &buffer->addons, &avk,
		&az_avk_buffer_addon_impl);
	entry->src_width = (uint32_t)buffer->width;
	entry->src_height = (uint32_t)buffer->height;
	/*
	 * INTO ITS SURFACE'S POOL BEFORE ANYTHING IS PLANNED.
	 *
	 * The copy below is clipped to what the surface's visibility hint says can
	 * be seen, and the hint lives on the surface. Associating afterwards -- as
	 * this did -- means every first-sight buffer plans with no surface and
	 * therefore no clip, which is precisely the client the clip exists for: one
	 * that allocates a FRESH wl_buffer for every redraw never takes the
	 * "already ours" path at all.
	 */
	if (as != NULL) {
		az_avk_pool_add(as, entry);
	}
	wl_list_insert(&avk.buffers, &entry->link);
	avk.client_images_cached++;

	uint64_t resolve_start_ns = az_avk_now_ns();
	struct az_buffer_source source;
	az_buffer_get_source(buffer, &source);
	switch (source.kind) {
	case AZ_BUFFER_DMABUF: {
		struct avk_dmabuf_attributes attribs;
		az_avk_attribs_from_wlr(&attribs, &source.dmabuf);
		/* The importer dup()s every fd it keeps, so from here on AVK's copy of
		 * the content survives the client destroying its wl_buffer. */
		entry->image = avk_dmabuf_import(&avk.importer, &attribs, false);
		break;
	}
	case AZ_BUFFER_DATA_PTR:
		/* Generation 1 is "the contents as they were when we first saw this
		 * buffer". Copying it is the one copy that is caused by a lookup, and
		 * it has to be: there is nothing on the GPU yet. */
		entry->content_generation = 1;
		if (async) {
			/*
			 * FIRST SIGHT IS THE HOT PATH FOR THE CLIENT THAT PRODUCED THIS
			 * BUG, and it took a perf trace to notice.
			 *
			 * A client that reuses one wl_buffer takes the "already ours"
			 * branch of the commit handler, which costs nothing; the copy then
			 * happens at frame time. A client that presents a buffer AVK has
			 * not seen -- which Qt does, continuously -- lands here instead,
			 * inside the commit handler, and paid for the whole 7.6 MB there.
			 * That is the call chain the profile showed:
			 * wl_signal_emit_mutable -> az_avk_surface_commit ->
			 * az_avk_image_for_buffer -> az_avk_upload_shm -> memcpy.
			 *
			 * So the async path has to cover it. The image is created empty
			 * and the copy is posted; the generation is deliberately NOT
			 * marked uploaded, so the frame that eventually samples this
			 * buffer settles the job first.
			 */
			void *data = NULL;
			uint32_t format = 0;
			size_t stride = 0;
			if (wlr_buffer_begin_data_ptr_access(buffer,
					WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format,
					&stride)) {
				bool made = az_avk_shm_image_create(entry, format);
				wlr_buffer_end_data_ptr_access(buffer);
				if (made && az_avk_shm_job_start(entry)) {
					break;
				}
			}
			/* Nothing was posted -- unreadable, unknown format, or the worker
			 * declined. Fall through to the copy on this thread rather than
			 * leaving an image with no contents. */
		}
		if (!az_avk_upload_shm(entry)) {
			entry->image = NULL;
		} else {
			entry->uploaded_generation = 1;
		}
		break;
	case AZ_BUFFER_NONE:
		wlr_log(WLR_ERROR, "AVK: a %dx%d buffer is neither a dma-buf nor "
			"CPU-readable; nothing can draw it", buffer->width,
			buffer->height);
		entry->image = NULL;
		break;
	}

	{
		/*
		 * WHICH BRANCH, WHEN IT IS SLOW. The walk's resolve was timed as a
		 * whole and came out owning a 38ms frame; standalone, creating the
		 * 59MB image it builds takes 0.02ms, so the cost is not the creation
		 * and the breakdown has to say what it is instead.
		 */
		uint64_t resolve_us = (az_avk_now_ns() - resolve_start_ns) / 1000;
		if (resolve_us > 5000) {
			avk_log(AVK_ERROR, "slow resolve: %s %dx%d took %" PRIu64
				"us (async=%d)",
				source.kind == AZ_BUFFER_DMABUF ? "dmabuf"
					: source.kind == AZ_BUFFER_DATA_PTR ? "shm" : "none",
				buffer->width, buffer->height, resolve_us, (int)async);
		}
	}

	if (entry->image == NULL) {
		avk.buffer_import_fails++;
		/* The entry stays, holding the failure. Destroying it would put the
		 * buffer back to "never seen", and the next frame would run the whole
		 * import and log the whole diagnosis again. */
		entry->failed = true;
		return NULL;
	}
	avk.buffer_imports++;
	/* A first-sight buffer needs its acquire fence as much as a cached one --
	 * more so, since a client's very first frame is the one most likely to be
	 * still in flight when the compositor reaches for it. */
	az_avk_collect_acquire(cf, entry);
	return entry->image;
}

/*
 * RESOLVE FOR FRAME: the frame path's spelling. It needs the pixels now, so it
 * never defers; it collects the buffer's acquire fence into `cf`; and it says
 * explicitly when what it returns is a previous generation.
 *
 * No surface: the frame does not know which one it is walking, and a buffer
 * that reaches the frame without having been taken at commit is already
 * complained about (avk.late_imports).
 */
static struct az_client_resolved az_avk_resolve_for_frame(
		struct az_client_frame *cf, struct wlr_buffer *buffer) {
	struct az_client_resolved r = {0};
	uint64_t t0 = az_avk_now_ns();
	uint64_t creates_before = avk.cache_misses;
	r.image = az_avk_image_for_buffer_ex(buffer, false, NULL, cf, &r.stale);
	cf->resolve_ns += az_avk_now_ns() - t0;
	cf->resolve_creates += avk.cache_misses - creates_before;
	return r;
}

/*
 * ── THE BACKSTOP: NOTHING SAMPLES A TEXEL THAT WAS NEVER COPIED ────────────
 *
 * The upload plan clips a copy to what the last frames could see. That is an
 * optimisation and it is allowed to be wrong; this is what makes being wrong
 * survivable.
 *
 * Run after the walk has built the command list and BEFORE the frame is
 * recorded, it asks the renderer the same occlusion question the draw will ask
 * (avk_coverage_visibility) and compares the answer against `uploaded` -- what
 * each image actually holds. A difference is a texel this frame is about to
 * sample and does not have, and it is copied here, synchronously, before the
 * draw that would have shown it.
 *
 * WHY IT IS NOT THE COST IT LOOKS LIKE. The difference is empty on every frame
 * where visibility did not grow, which is almost all of them; when it is not
 * empty it is the sliver that was just uncovered, not the buffer. The pass
 * itself does not run at all unless some shm image is incomplete.
 *
 * WHY IT CANNOT BE DONE AT COMMIT INSTEAD. Occlusion is a property of the
 * frame, and the frame has not been built when the client commits. Waiting for
 * it would put the memcpy back on the frame path, which is the thing this
 * subsystem exists to have removed.
 */
struct az_avk_vis_pass {
	struct wlr_output *output;
};

/* Both defined with struct az_avk_surface. */
static void az_avk_surface_begin_view(struct az_avk_surface *as,
	struct wlr_output *output);
static void az_avk_surface_note_visible(struct az_avk_surface *as,
	struct wlr_output *output, int32_t width, int32_t height,
	const pixman_region32_t *vis);

/*
 * A command's visible region, in the buffer's own pixels.
 *
 * The destination mapping is undone with cmd->src and cmd->dst, which is
 * exactly what the shader samples with, and rounded OUTWARD: a visible texel
 * left out is a stale pixel on screen, one copied needlessly is bytes.
 *
 * Anything the linear mapping does not describe -- a rotated quad, a buffer
 * transform -- answers "the whole buffer". Not a special case to be filled in
 * later: this may over-report and may never under-report, and the whole buffer
 * is the safe over-report.
 */
static void az_avk_vis_to_buffer(const struct avk_cmd *cmd,
		const pixman_region32_t *visible, int32_t bw, int32_t bh,
		pixman_region32_t *out) {
	pixman_region32_init(out);
	if (cmd->type != AVK_CMD_TEXTURE || cmd->transform != AVK_TRANSFORM_NORMAL
			|| cmd->dst.width <= 0 || cmd->dst.height <= 0
			|| cmd->src.width <= 0.0 || cmd->src.height <= 0.0) {
		pixman_region32_union_rect(out, out, 0, 0,
			(unsigned)bw, (unsigned)bh);
		return;
	}
	double sx = cmd->src.width / (double)cmd->dst.width;
	double sy = cmd->src.height / (double)cmd->dst.height;
	int n = 0;
	const pixman_box32_t *b = pixman_region32_rectangles(
		(pixman_region32_t *)visible, &n);
	for (int i = 0; i < n; i++) {
		double x1 = cmd->src.x + (double)(b[i].x1 - cmd->dst.x) * sx;
		double y1 = cmd->src.y + (double)(b[i].y1 - cmd->dst.y) * sy;
		double x2 = cmd->src.x + (double)(b[i].x2 - cmd->dst.x) * sx;
		double y2 = cmd->src.y + (double)(b[i].y2 - cmd->dst.y) * sy;
		int32_t ix1 = (int32_t)floor(x1), iy1 = (int32_t)floor(y1);
		int32_t ix2 = (int32_t)ceil(x2), iy2 = (int32_t)ceil(y2);
		/*
		 * Margin, because a linear filter reads its neighbours: a fragment at
		 * the edge of the visible area samples up to half a texel outside it,
		 * and a seam of never-copied texels along that edge would be exactly
		 * the artefact this whole mechanism must not produce.
		 *
		 * Measured in BUFFER texels and therefore scaled: a surface presented
		 * at a third of its size has three texels to each output pixel, and a
		 * fixed one-texel margin would cover a third of what it needs to.
		 */
		int32_t mx = (int32_t)ceil(sx > 1.0 ? sx : 1.0) + 1;
		int32_t my = (int32_t)ceil(sy > 1.0 ? sy : 1.0) + 1;
		ix1 -= mx; iy1 -= my; ix2 += mx; iy2 += my;
		if (ix1 < 0) { ix1 = 0; }
		if (iy1 < 0) { iy1 = 0; }
		if (ix2 > bw) { ix2 = bw; }
		if (iy2 > bh) { iy2 = bh; }
		if (ix2 > ix1 && iy2 > iy1) {
			pixman_region32_union_rect(out, out, ix1, iy1,
				(unsigned)(ix2 - ix1), (unsigned)(iy2 - iy1));
		}
	}
}

static void az_avk_vis_note(void *user, const struct avk_cmd *cmd,
		const pixman_region32_t *visible) {
	struct az_avk_vis_pass *pass = user;
	struct az_avk_buffer *entry = NULL, *it;
	/*
	 * BY IMAGE, NOT BY BUFFER, and the difference is load-bearing: a frame
	 * whose copy is still in flight draws a SIBLING's image -- the previous
	 * generation of the same surface -- and it is that image's texels that are
	 * about to be sampled. See az_avk_shm_bring_current().
	 */
	wl_list_for_each(it, &avk.buffers, link) {
		if (it->is_shm && it->image == cmd->image) {
			entry = it;
			break;
		}
	}
	if (entry == NULL || entry->buffer == NULL) {
		return;
	}
	int32_t bw = entry->buffer->width, bh = entry->buffer->height;
	if (bw <= 0 || bh <= 0) {
		return;
	}

	pixman_region32_t vis;
	az_avk_vis_to_buffer(cmd, visible, bw, bh, &vis);
	az_avk_surface_note_visible(entry->as, pass->output, bw, bh, &vis);

	/* What this draw will sample and this image does not have. */
	pixman_region32_t missing;
	pixman_region32_init(&missing);
	pixman_region32_subtract(&missing, &vis, &entry->uploaded);
	if (pixman_region32_not_empty(&missing)) {
		pixman_region32_union(&entry->shortfall, &entry->shortfall, &missing);
		entry->has_shortfall = true;
	}
	pixman_region32_fini(&missing);
	pixman_region32_fini(&vis);
}

static void az_avk_frame_visibility(const struct avk_renderer *renderer,
		const struct avk_scene *scene, const struct avk_box *bounds,
		struct wlr_output *output) {
	struct az_avk_vis_pass pass = {0};
	pass.output = output;
	struct az_avk_buffer *entry, *tmp;
	bool any = false;
	/*
	 * SAID BEFORE LOOKING, not after. A surface no command draws is never
	 * reported below, and a view that only ever grew could not express the
	 * case worth the most -- nothing can see this at all.
	 *
	 * EVERY shm entry, with no cap. This used to snapshot the first 64, and
	 * the ones past it were silently outside the whole mechanism: their
	 * surfaces kept views from whichever earlier frame had had room for them,
	 * so the plan clipped to a stale region and nothing repaired the
	 * difference. A live desktop holds more than 64 cached client buffers, so
	 * the cap was not a theoretical limit.
	 */
	wl_list_for_each(entry, &avk.buffers, link) {
		if (!entry->is_shm || entry->image == NULL || entry->buffer == NULL) {
			continue;
		}
		any = true;
		az_avk_surface_begin_view(entry->as, output);
		/* And the shortfall with it: it is what THIS frame is about to sample
		 * and does not have. Carried over, one that some ordinary commit-time
		 * copy had already covered would go on asking for a synchronous upload
		 * every frame for as long as the window was on screen. */
		pixman_region32_clear(&entry->shortfall);
		entry->has_shortfall = false;
	}
	if (!any) {
		return;
	}
	avk_coverage_visibility(scene, bounds, az_avk_vis_note, &pass);

	wl_list_for_each_safe(entry, tmp, &avk.buffers, link) {
		if (!entry->has_shortfall) {
			continue;
		}
		if (entry->job != NULL) {
			/* A copy is already in flight into this image and the staging it
			 * is reading is not ours to reuse. The hint has just grown to
			 * include this region, so the plan that follows the settle covers
			 * it; if it does not, this runs again next frame. */
			avk.repair_deferred++;
			continue;
		}
		uint64_t px = az_avk_region_area(&entry->shortfall);
		/* The plan reads `uploaded` and the hint, both of which now describe
		 * the shortfall, so the ordinary upload path is the repair -- there is
		 * no second copy path to keep in step with this one. */
		uint64_t reads_before = avk.shm_source_unreadable;
		uint64_t skips_before = avk.shm_upload_skips;
		az_avk_upload_shm(entry);
		pixman_region32_subtract(&entry->shortfall, &entry->shortfall,
			&entry->uploaded);
		if (pixman_region32_not_empty(&entry->shortfall)) {
			/*
			 * SAID OUT LOUD, AND SAID WHICH. "The copy did not happen" has
			 * three causes that need different answers, and a single counter
			 * for all of them is a number nobody can act on:
			 *
			 *   unreadable  wlroots has taken the client's buffer back and the
			 *               pixels exist only in a texture this renderer may
			 *               not touch. Nothing here can fix that.
			 *   nothing     the plan decided there was nothing to copy while
			 *               this pass says otherwise. The two disagree, which
			 *               is a bug in one of them.
			 *   short       the copy happened and did not cover it. Likewise.
			 */
			avk.repair_failed++;
			if (avk.shm_source_unreadable != reads_before) {
				avk.repair_unreadable++;
			} else if (avk.shm_upload_skips != skips_before) {
				avk.repair_nothing++;
			} else {
				avk.repair_short++;
				/*
				 * ONCE, IN FULL. This is the case no headless fixture has been
				 * able to produce -- 1179 frames at the exact dimensions of the
				 * client that motivated the whole subsystem gave none of them --
				 * so the live session is the only place it can be described,
				 * and a counter alone has already been shown not to be enough
				 * to act on.
				 */
				if (!avk.warned_repair_short) {
					avk.warned_repair_short = true;
					const pixman_box32_t *e =
						pixman_region32_extents(&entry->shortfall);
					int nr = 0;
					pixman_region32_rectangles(&entry->shortfall, &nr);
					const pixman_region32_t *h = az_avk_surface_hint(entry->as,
						entry->buffer->width, entry->buffer->height);
					avk_log(AVK_ERROR, "repair came up short on a %dx%d buffer: "
						"%d rect(s) still owed, extents %d,%d..%d,%d; "
						"as=%s hint=%s gen=%" PRIu64 "/%" PRIu64 " job=%s "
						"plan_failed=%" PRIu64 " staging=%" PRIu64
						" submit=%" PRIu64,
						entry->buffer->width, entry->buffer->height, nr,
						e->x1, e->y1, e->x2, e->y2,
						entry->as != NULL ? "yes" : "NO",
						h != NULL ? "yes" : "NO",
						entry->uploaded_generation, entry->content_generation,
						entry->job != NULL ? "yes" : "no",
						avk.shm_plan_failed, avk.shm_staging_unavailable,
						avk.shm_submit_failed);
				}
				/* Whatever it was, do not leave the image short. The next
				 * commit copies the whole buffer, which is a bounded cost and
				 * the only answer that does not depend on knowing the cause. */
				entry->pending_full = true;
			}
			continue;
		}
		avk.repairs++;
		avk.repair_px += px;
		entry->has_shortfall = false;
	}
}

/* ── taking ownership at commit ─────────────────────────────────────────── */

/*
 * When AVK acquires the content, and why it cannot be later.
 *
 * A client may destroy its wl_buffer the moment it has committed it. The old
 * architecture survived that because wlroots had already copied the pixels
 * into a renderer-owned wlr_texture; AVK has no such copy, so it has to take
 * its own ownership at the one moment the content is guaranteed valid -- the
 * commit itself.
 *
 * "Ownership" here does not mean holding the wlr_buffer. It means holding
 * something that outlives it: a dma-buf import dup()s every file descriptor,
 * and a CPU buffer is copied into an AVK image. After that the client can do
 * whatever it likes with the original.
 *
 * The pattern this replaces -- wait for a render frame, then hope the buffer
 * is still readable -- is not merely fragile. It produced exactly one visible
 * symptom, a missing wallpaper, and it would have produced others at random
 * for any client that draws once and lets go.
 */
/* How many outputs one surface's visibility is tracked across. Four is two
 * more than the desktop this was built on; a fifth output evicts the least
 * recently rendered view, which costs a copy and not a pixel. */
#define AZ_AVK_SURFACE_VIEWS 4

struct az_avk_surface {
	struct wlr_surface *surface;
	struct wl_listener commit;
	struct wl_listener destroy;

	/*
	 * ── WHAT OF THIS SURFACE ANYBODY HAS BEEN ABLE TO SEE ─────────────────
	 *
	 * In BUFFER pixels, ONE VIEW PER OUTPUT. Written by each frame's
	 * visibility pass, read by the upload plan, and the reason a copy can be
	 * smaller than the buffer: a client's decoration frame can be tens of
	 * megabytes of wl_shm under an opaque subsurface covering all but its
	 * border.
	 *
	 * PER OUTPUT, AND REPLACED RATHER THAN ACCUMULATED, because the two ways
	 * of getting this wrong pull in opposite directions. A surface can be on
	 * two monitors and each frame sees only its own, so a single region
	 * written by whichever output rendered last would forget the other -- the
	 * hint would be too small, and too small means a texel is not copied.
	 * But a region that only ever GREW could never reach "nothing can see
	 * this at all", which is the case worth the most: a fullscreen window over
	 * a browser, a tag switched away from. A surface that is not drawn is not
	 * NOTED, so the clearing has to happen at the start of the frame rather
	 * than on the strength of a report that never comes.
	 *
	 * THE VIEWS DO NOT EXPIRE, which took a wrong turn to work out. An output
	 * that has stopped rendering has stopped only because nothing changed, and
	 * its last answer is still true; dropping it makes the union SMALLER, which
	 * is the dangerous direction. A window left behind a fullscreen one is the
	 * case: the frame that covered it recorded "none of this is visible" and
	 * then no frame ran again for seconds, and expiring that view put the
	 * copies straight back. The staleness that would matter is handled where it
	 * can be handled -- the next frame's own pass repairs before it draws.
	 */
	struct az_avk_surface_view {
		struct wlr_output *output;
		pixman_region32_t vis;
		/* The buffer size the region is stated in. A view for a size the
		 * client has left describes nothing that can be intersected. */
		int32_t width, height;
		uint64_t ns;
	} views[AZ_AVK_SURFACE_VIEWS];
	/* Scratch for the union the plan reads. Owned here so the plan path does
	 * not allocate. */
	pixman_region32_t hint;
	/* Every buffer this surface has committed and that AVK still caches an
	 * image for. See az_avk_buffer.pool_link for why the list has to exist. */
	struct wl_list pool;      /* az_avk_buffer.pool_link */

	/*
	 * ── SOMETHING TO DRAW WHILE A COPY IS IN FLIGHT ──────────────────────
	 *
	 * The last image this surface actually got onto the GPU. A frame that
	 * finds this surface's newest buffer still being copied draws this rather
	 * than blocking for up to 51ms.
	 *
	 * Per SURFACE and not per buffer, because per buffer was not enough: a
	 * client that allocates a fresh buffer every generation and destroys the
	 * old one leaves a pool in which every entry is either brand new or still
	 * copying. Measured live, that was every remaining stall --
	 * shm_stale_no_sibling and shm_async_join_waits were both exactly 41, of
	 * which 37 ran past 30ms, against a pool three deep every time.
	 *
	 * `owned` is the ownership handover. While the buffer that produced this
	 * image is alive the image belongs to its entry and this is only a
	 * borrowed pointer; when that entry is destroyed it hands the image over
	 * instead of retiring it, and from then on this surface retires it. Two
	 * owners would be a double destroy of a driver object, which is a double
	 * free of the driver's host memory.
	 */
	struct avk_image *last_good;
	bool owns_last_good;
	uint32_t last_good_width, last_good_height;
	/* Which generation `last_good` holds, so it can be COMPARED against the
	 * other candidates rather than only used when they are absent. An image
	 * without its generation cannot be ranked, and an unrankable fallback is
	 * how a stale picture wins over a fresh one. */
	uint64_t last_good_generation;
};

/* The image to draw when this buffer's own generation is not ready, and which
 * generation it holds. NULL if the surface has never completed an upload, or
 * did so at another size -- drawing that would be a stretched window rather
 * than a stale one. */
static struct avk_image *az_avk_surface_last_good(struct az_avk_buffer *entry,
		uint64_t *generation) {
	struct az_avk_surface *as = entry->as;
	if (as == NULL || as->last_good == NULL || entry->buffer == NULL) {
		return NULL;
	}
	if (as->last_good_width != (uint32_t)entry->buffer->width
			|| as->last_good_height != (uint32_t)entry->buffer->height) {
		return NULL;
	}
	if (generation != NULL) {
		*generation = as->last_good_generation;
	}
	return as->last_good;
}

/* Record a completed upload as this surface's fallback. */
static void az_avk_surface_note_good(struct az_avk_buffer *entry) {
	struct az_avk_surface *as = entry->as;
	if (as == NULL || entry->image == NULL || entry->buffer == NULL) {
		return;
	}
	if (as->last_good == entry->image) {
		return;
	}
	/* Only if this surface owns the outgoing one. If a live entry still owns
	 * it, that entry retires it when it goes. */
	if (as->owns_last_good && as->last_good != NULL) {
		avk_retire_push(&avk.importer.retire, avk.device,
			as->last_good->last_use, avk_image_destroy, as->last_good);
	}
	as->last_good = entry->image;
	as->owns_last_good = false;
	as->last_good_width = (uint32_t)entry->buffer->width;
	as->last_good_height = (uint32_t)entry->buffer->height;
	as->last_good_generation = entry->uploaded_generation;
}

/*
 * The entry is going away. If it owns the surface's fallback image, the
 * surface takes it over and the caller must not retire it.
 */
static void az_avk_surface_adopt_image(struct az_avk_buffer *entry) {
	struct az_avk_surface *as = entry->as;
	if (as == NULL || entry->image == NULL || as->last_good != entry->image) {
		return;
	}
	as->owns_last_good = true;
	/* Cleared so az_avk_buffer_destroy()'s retire is skipped: exactly one
	 * owner, and it is now the surface. */
	entry->image = NULL;
}

static struct wlr_surface *az_avk_surface_wlr(struct az_avk_buffer *entry) {
	return entry->as != NULL ? entry->as->surface : NULL;
}

/*
 * The view this output writes, made ready to be written.
 *
 * CLEARED HERE AND NOT WHERE IT IS FILLED IN, which is the whole reason this
 * function exists. A surface that no command draws is never reported to
 * az_avk_surface_note_visible() at all, and a view that could only be replaced
 * by a report would go on describing the last frame that could see it -- so a
 * window behind a fullscreen one would keep being copied forever. The frame
 * says "I am about to look" before it looks.
 */
static void az_avk_surface_begin_view(struct az_avk_surface *as,
		struct wlr_output *output) {
	if (as == NULL) {
		return;
	}
	struct az_avk_surface_view *slot = NULL, *oldest = &as->views[0];
	for (size_t i = 0; i < AZ_AVK_SURFACE_VIEWS; i++) {
		if (as->views[i].output == output) {
			slot = &as->views[i];
			break;
		}
		if (as->views[i].output == NULL) {
			slot = &as->views[i];
			break;
		}
		if (as->views[i].ns < oldest->ns) {
			oldest = &as->views[i];
		}
	}
	if (slot == NULL) {
		/* More outputs than views. The least recently rendered one loses its
		 * place, which means its contribution is forgotten and copies for this
		 * surface get larger -- never smaller. */
		slot = oldest;
	}
	slot->output = output;
	slot->ns = az_avk_now_ns();
	slot->width = 0;
	slot->height = 0;
	pixman_region32_clear(&slot->vis);
}

/* Fold what one command could show into this output's view. `vis` is in BUFFER
 * pixels; the caller has already undone the destination mapping. */
static void az_avk_surface_note_visible(struct az_avk_surface *as,
		struct wlr_output *output, int32_t width, int32_t height,
		const pixman_region32_t *vis) {
	if (as == NULL || width <= 0 || height <= 0) {
		return;
	}
	for (size_t i = 0; i < AZ_AVK_SURFACE_VIEWS; i++) {
		struct az_avk_surface_view *v = &as->views[i];
		if (v->output != output) {
			continue;
		}
		v->width = width;
		v->height = height;
		pixman_region32_union(&v->vis, &v->vis, (pixman_region32_t *)vis);
		return;
	}
}

/*
 * What every output that is still rendering can see of this surface, together.
 *
 * NULL means "no opinion", and every caller reads that as "copy the whole
 * thing". No opinion is the answer whenever the views cannot be trusted to be
 * a complete account: no frame has looked recently, or one of them looked at a
 * different buffer size and its region is stated in a raster this one is not.
 */
static const pixman_region32_t *az_avk_surface_hint(struct az_avk_surface *as,
		int32_t width, int32_t height) {
	if (as == NULL) {
		return NULL;
	}
	bool any = false;
	pixman_region32_clear(&as->hint);
	for (size_t i = 0; i < AZ_AVK_SURFACE_VIEWS; i++) {
		struct az_avk_surface_view *v = &as->views[i];
		if (v->output == NULL) {
			continue;
		}
		any = true;
		if (v->width == 0 && v->height == 0) {
			/* This output looked and saw none of it. A real answer, and the
			 * valuable one: it is what a window behind a fullscreen one, or on
			 * a tag that is not showing, looks like. */
			continue;
		}
		if (v->width != width || v->height != height) {
			/* Stated against a buffer the client has left. Nothing here can be
			 * intersected with a region in this raster. */
			return NULL;
		}
		pixman_region32_union(&as->hint, &as->hint, &v->vis);
	}
	return any ? &as->hint : NULL;
}

/* Give up the fallback. Called when the surface itself goes. */
static void az_avk_surface_drop_last_good(struct az_avk_surface *as) {
	if (as->owns_last_good && as->last_good != NULL) {
		avk_retire_push(&avk.importer.retire, avk.device,
			as->last_good->last_use, avk_image_destroy, as->last_good);
	}
	as->last_good = NULL;
	as->owns_last_good = false;
}

/*
 * Bring `entry` into `as`'s pool, moving it out of any pool it was in.
 *
 * A buffer normally belongs to one surface for its whole life, but nothing in
 * the protocol requires that, and a buffer sitting in two pools would be
 * corrupt in a way that only shows up much later.
 */
static void az_avk_pool_add(struct az_avk_surface *as,
		struct az_avk_buffer *entry) {
	if (!wl_list_empty(&entry->pool_link)) {
		if (entry->pool_link.next == &as->pool
				|| entry->pool_link.prev == &as->pool) {
			return;   /* already ours */
		}
		wl_list_remove(&entry->pool_link);
		wl_list_init(&entry->pool_link);
	}
	wl_list_insert(&as->pool, &entry->pool_link);
	entry->pool_head = &as->pool;
	entry->as = as;
}

/*
 * Give a commit's damage to every buffer in the pool.
 *
 * The committed buffer needs it because its pixels just changed. The others
 * need it because their cached images are now one commit further out of date,
 * and the next time one of them is committed the client will only report what
 * changed since THAT commit -- never the difference from the copy AVK holds.
 *
 * Each entry clears its own pending_damage when it uploads, so a buffer that
 * is committed every frame carries one frame's damage, and one that comes
 * round every fourth frame carries four frames' worth. That is precisely the
 * buffer-age accumulation the source side was missing.
 */
static void az_avk_pool_note_damage(struct az_avk_surface *as,
		const pixman_region32_t *damage) {
	struct az_avk_buffer *entry;
	wl_list_for_each(entry, &as->pool, pool_link) {
		if (entry->is_shm) {
			az_avk_note_source_damage(entry, damage);
		}
	}
}

static void az_avk_surface_commit_inner(struct az_avk_surface *as,
		struct wlr_buffer *buffer) {
	struct wlr_addon *addon = wlr_addon_find(&buffer->addons, &avk,
		&az_avk_buffer_addon_impl);
	if (addon != NULL) {
		/*
		 * Already ours -- but NOT necessarily unchanged.
		 *
		 * A client is entitled to reuse a wl_buffer: draw into it again,
		 * attach the same object, commit. wlroots' own test for "the texture
		 * needs re-uploading" is exactly this commit carrying a buffer
		 * (`invalid_buffer` in surface_commit_state), so it is the right test
		 * here too.
		 *
		 * This function used to return here and do nothing, and the only
		 * reason a reused buffer ever showed its new pixels was that the
		 * frame path re-uploaded unconditionally. Take that away without
		 * putting this in and a terminal freezes on whatever it drew first.
		 */
		struct az_avk_buffer *entry = wl_container_of(addon, entry, addon);
		az_avk_pool_add(as, entry);
		/*
		 * RE-ATTACHING A BUFFER MEANS ITS CONTENTS MAY HAVE MOVED, whatever
		 * kind of buffer it is -- see avk_image.content_seq.
		 *
		 * Outside the is_shm branch below on purpose. That branch is about
		 * whether AVK has to re-UPLOAD, which only the CPU path does; this is
		 * about whether anything caching a picture derived from the image can
		 * still trust it, and a GPU client that renders into a released dmabuf
		 * and re-commits it has changed every pixel without a single upload.
		 * Missing that would leave the M4I cache blurring the old contents,
		 * which is the defect this exists to close.
		 */
		if (entry->image != NULL) {
			entry->image->content_seq++;
		}
		if (entry->is_shm) {
			entry->content_generation++;
			entry->stat_generations++;
			avk.shm_commits++;
			/* WHICH pixels, straight from wlroots. surface->buffer_damage is
			 * already buffer-local, already clipped to the buffer, and already
			 * has surface-coordinate damage folded through the surface's
			 * scale, transform and viewport -- see surface_update_damage(),
			 * which runs before this signal is emitted. Recomputing any of
			 * that here would be a second implementation to keep in step.
			 *
			 * To the whole pool, not to this buffer alone: the damage is
			 * stated against the previous SURFACE content, so every buffer
			 * behind this surface is owed it. Giving it only to the committed
			 * buffer is correct exactly while a client reuses one buffer, and
			 * silently wrong the moment it rotates two -- which is what every
			 * Qt/KDE application does, and what made them flicker on their
			 * own recently-changed pixels while a single-buffer test client
			 * passed. */
			az_avk_pool_note_damage(as, &as->surface->buffer_damage);
			/*
			 * And START THE COPY, rather than doing it.
			 *
			 * This is the moment the client's mapping is guaranteed to hold
			 * the committed content -- wlr_compositor unlocks
			 * surface->current.buffer as soon as this signal returns -- so it
			 * is the moment the copy has to be *begun*. It is not the moment
			 * it has to be *finished*, and treating those as the same thing is
			 * what put a 6.5 MB memcpy on the event loop.
			 *
			 * Declining is normal and costs nothing: an entry with a copy
			 * already in flight keeps its damage and gets a second job when
			 * that one settles, and a build with no worker falls through to
			 * the frame path exactly as before.
			 */
			az_avk_shm_job_start(entry);
		}
		return;
	}
	if (az_avk_image_for_buffer_ex(buffer, true, as, NULL, NULL) != NULL) {
		addon = wlr_addon_find(&buffer->addons, &avk,
			&az_avk_buffer_addon_impl);
		if (addon != NULL) {
			struct az_avk_buffer *entry = wl_container_of(addon, entry, addon);
			entry->taken_at_commit = true;
			az_avk_pool_add(as, entry);
			if (entry->is_shm) {
				avk.shm_commits++;
			}
		}
		avk.commit_imports++;
	}
}

/*
 * ── THE MEASUREMENT ──────────────────────────────────────────────────────
 *
 * Call to return, around the whole handler, because that is the interval the
 * compositor is not in poll() on account of this client -- which is precisely
 * what libinput was complaining about, and which nothing in the compositor
 * could see. A fix without this number is a story.
 *
 * Timed here rather than inside the copy so it keeps counting whatever else
 * this handler grows: an instrument that measures only the thing it was built
 * for stops being an instrument the moment the cost moves.
 */
static void az_avk_surface_commit(struct wl_listener *listener, void *data) {
	(void)data;
	struct az_avk_surface *as = wl_container_of(listener, as, commit);
	struct wlr_buffer *buffer = as->surface->current.buffer;
	if (buffer == NULL) {
		return;
	}
	uint64_t t0 = az_avk_now_ns();
	az_avk_surface_commit_inner(as, buffer);
	uint64_t ns = az_avk_now_ns() - t0;
	avk.shm_commit_samples++;
	avk.shm_commit_ns_sum += ns;
	if (ns > avk.shm_commit_ns_max) {
		avk.shm_commit_ns_max = ns;
	}
	if (ns > 5000000ULL) {
		avk.shm_commit_over_5ms++;
	}
}

/*
 * The same question, asked for buffers that are not client surfaces.
 *
 * asteroidz draws its own titlebar text, icons and animation frames into cairo
 * buffers and hands them to the scene. Those have no wl_surface and therefore
 * no commit, so the hook above never sees them -- and without a second source
 * of generations they would be uploaded once and then frozen.
 *
 * Every one of today's producers (text-node.c, ufo-node.c)
 * happens to allocate a FRESH wlr_buffer per update and drop the old one,
 * which would make buffer identity a valid content version for them. That was
 * checked rather than assumed -- and it is still not what this hangs on,
 * because it is a property of three call sites that a fourth could quietly
 * break, with the symptom being a frozen visual and no error anywhere.
 * SceneFX announcing the change is a rule; surveying the producers is a
 * snapshot.
 *
 * Surfaces are skipped here: they are covered by the commit hook, which knows
 * about ownership as well as about content, and bumping in both places would
 * upload every client surface twice per commit.
 */
static void az_avk_scene_content_notify(
		const struct wlr_scene_buffer_content_event *event, void *user_data) {
	(void)user_data;
	struct wlr_addon *addon = wlr_addon_find(&event->buffer->addons, &avk,
		&az_avk_buffer_addon_impl);
	if (addon == NULL) {
		/* Never seen: the first lookup will import it and upload generation 1,
		 * which is the current content by definition. */
		return;
	}
	struct az_avk_buffer *entry = wl_container_of(addon, entry, addon);
	if (!entry->is_shm || entry->taken_at_commit) {
		return;
	}
	entry->content_generation++;
	entry->stat_generations++;
	avk.shm_commits++;
	az_avk_note_source_damage(entry, event->damage);
}

static void az_avk_surface_destroy(struct wl_listener *listener, void *data) {
	struct az_avk_surface *as = wl_container_of(listener, as, destroy);
	wl_list_remove(&as->commit.link);
	wl_list_remove(&as->destroy.link);
	/*
	 * Empty the pool before the head goes away. Buffers outlive the surface
	 * that committed them -- a client can destroy a surface and keep its
	 * wl_buffers -- and an entry still linked here would hold a pointer into
	 * freed memory until its own destroy walked it.
	 */
	struct az_avk_buffer *entry, *tmp;
	wl_list_for_each_safe(entry, tmp, &as->pool, pool_link) {
		wl_list_remove(&entry->pool_link);
		wl_list_init(&entry->pool_link);
		/* And the POINTERS to this surface, not just the link. Both outlive
		 * it otherwise: pool_head into a list head inside `as`, and `as`
		 * itself. Either one read afterwards is a use-after-free reached from
		 * the frame path, which is the worst place to find one. */
		entry->pool_head = NULL;
		entry->as = NULL;
	}
	az_avk_surface_drop_last_good(as);
	for (size_t i = 0; i < AZ_AVK_SURFACE_VIEWS; i++) {
		pixman_region32_fini(&as->views[i].vis);
	}
	pixman_region32_fini(&as->hint);
	free(as);
}

static void az_avk_new_surface(struct wl_listener *listener, void *data) {
	if (!avk.active) {
		return;
	}
	struct wlr_surface *surface = data;
	struct az_avk_surface *as = calloc(1, sizeof(*as));
	if (as == NULL) {
		return;
	}
	as->surface = surface;
	for (size_t i = 0; i < AZ_AVK_SURFACE_VIEWS; i++) {
		pixman_region32_init(&as->views[i].vis);
	}
	pixman_region32_init(&as->hint);
	wl_list_init(&as->pool);
	as->commit.notify = az_avk_surface_commit;
	wl_signal_add(&surface->events.commit, &as->commit);
	as->destroy.notify = az_avk_surface_destroy;
	wl_signal_add(&surface->events.destroy, &as->destroy);
}

static struct wl_listener az_avk_new_surface_listener = {
	.notify = az_avk_new_surface,
};
static bool az_avk_new_surface_attached = false;

/*
 * Detach from wlroots before the display goes away.
 *
 * wlr_compositor asserts that nothing is still listening to new_surface when
 * the display is destroyed, and it is right to: a listener outliving the
 * signal is a use-after-free waiting for the next client. This has to run
 * before wl_display_destroy(), which is earlier than az_avk_finish().
 */
static void az_avk_detach(void) {
	/*
	 * The upload worker's event source goes HERE, not in az_avk_finish().
	 *
	 * cleanup() calls this before wl_display_destroy() and az_avk_finish()
	 * after it, and wl_event_source_remove() on a loop that no longer exists
	 * is a use-after-free -- the kind that survives long enough to be blamed
	 * on whatever runs next. The copies are settled at the same time, while
	 * wlroots is still whole: each one holds a client buffer lock and an open
	 * data-ptr access, and giving those back after the display has gone would
	 * be giving them back to freed objects.
	 */
	az_avk_shm_drain_blocking();
	if (avk.upload_source != NULL) {
		wl_event_source_remove(avk.upload_source);
		avk.upload_source = NULL;
	}
	if (az_avk_new_surface_attached) {
		wl_list_remove(&az_avk_new_surface_listener.link);
		az_avk_new_surface_attached = false;
	}
	wlr_scene_set_buffer_content_observer(NULL, NULL);
}

#endif /* AZ_CLIENT_CONTENT_H */
