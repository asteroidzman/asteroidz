#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include "render/az_synced_retry.h"

struct wlr_output_state { bool tearing_page_flip; };
struct output { bool enabled; int refresh, scheduled; };
struct scene { int damage_ring; };
struct timer { int delay, arms; bool fail; };
typedef struct {
	struct output *wlr_output;
	struct scene *scene_output;
	struct timer *render_timer;
	bool iscleanuping;
	struct {
		struct az_synced_retry retry;
		uint64_t tear_busy_synced, frame_build_failures;
		bool frame_retry_pending, render_late_pending;
	} pres;
} Monitor;

static bool lost, build_ok, commit_ok;
static int exits, discards;
static bool avk_device_lost(void) { return lost; }
static void quit_now(void *data) { exits++; }
static void wlr_damage_ring_add_whole(int *ring) { (*ring)++; }
static void wlr_output_schedule_frame(struct output *out) { out->scheduled++; }
static int wl_event_source_timer_update(struct timer *t, int ms) {
	t->delay = ms;
	t->arms++;
	return t->fail ? -1 : 0;
}
static void az_output_feedback_discard(Monitor *m, bool all) {
	assert(!all);
	discards++;
}
static bool az_avk_build_frame(Monitor *m, struct wlr_output_state *s) {
	return build_ok;
}
static bool az_output_commit_frame(Monitor *m, struct wlr_output_state *s) {
	return commit_ok;
}
#define ASTEROIDZ_MIN(a,b) ((a) < (b) ? (a) : (b))
#define wlr_log(...) ((void)0)
#include "render/az_frame_attempt.h"

int main(void) {
	struct output output = {.enabled = true, .refresh = 60000};
	struct scene scene = {0};
	struct timer timer = {0};
	Monitor m = {.wlr_output = &output, .scene_output = &scene, .render_timer = &timer};
	struct wlr_output_state state = {0};

	/* Each failed build restores damage, with at most one timer outstanding. */
	const int delays[] = {17, 34, 68, 136, 250, 250};
	for (int i = 0; i < 6; i++) {
		m.pres.frame_retry_pending = m.pres.render_late_pending = false;
		assert(!az_output_build_frame(&m, &state));
		assert(timer.arms == i + 1 && timer.delay == delays[i]);
		assert(m.pres.frame_retry_pending && m.pres.render_late_pending);
		assert(scene.damage_ring == i + 1 && output.scheduled == 0);
	}
	assert(discards == 12);
	assert(!az_output_build_frame(&m, &state));
	assert(timer.arms == 6);

	/* Capture, pending colour and a synced scene share this commit path. */
	m.pres.frame_retry_pending = m.pres.render_late_pending = false;
	build_ok = true;
	assert(az_output_build_frame(&m, &state));
	assert(!az_present_commit(&m, &state, false));
	assert(timer.arms == 7 && timer.delay == 17 && scene.damage_ring == 8);
	assert(!m.pres.retry.pending);

	/* Scanout can go straight to commit. A failed timer must not stall it. */
	m.pres.frame_retry_pending = m.pres.render_late_pending = false;
	timer.fail = true;
	state.tearing_page_flip = true;
	assert(!az_present_commit(&m, &state, true));
	assert(m.pres.retry.pending && !m.pres.frame_retry_pending);
	assert(output.scheduled == 1 && scene.damage_ring == 9);
	state.tearing_page_flip = false;
	commit_ok = true;
	assert(az_present_commit(&m, &state, true));
	assert(m.pres.tear_busy_synced == 1 && !m.pres.retry.pending);
	assert(output.scheduled == 1 && scene.damage_ring == 9 && timer.arms == 8);

	m.render_timer = NULL;
	commit_ok = false;
	assert(!az_present_commit(&m, &state, false));
	assert(output.scheduled == 2);
	output.enabled = false;
	assert(!az_present_commit(&m, &state, false));
	assert(output.scheduled == 2);
	output.enabled = true;
	lost = true;
	assert(!az_output_build_frame(&m, &state));
	assert(!az_output_build_frame(&m, &state));
	assert(exits == 1 && output.scheduled == 2);
}
