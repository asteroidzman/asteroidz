#include <assert.h>
#include "render/az_output_color.h"

struct wlr_output { const char *name; bool headless, accept; };
struct wlr_output_state { uint64_t identity; };
typedef struct {
	struct wlr_output *wlr_output;
	bool hdr;
	float hdr_max_luminance, hdr_min_luminance, hdr_max_fall;
	struct az_display_color display_color, rendered;
} Monitor;
typedef struct { Monitor *mon; } Client, LayerSurface;
struct wlr_surface { Client client; };
enum { LayerShell = 1 };
static struct { float sdr_reference_luminance; } config = {203};

static int toplevel_from_wlr_surface(struct wlr_surface *s, Client **c, LayerSurface **l) {
	*c = &s->client;
	return 0;
}
#include "render/az_preferred.h"

static bool wlr_output_is_headless(struct wlr_output *out) { return out->headless; }
static bool wlr_output_commit_state(struct wlr_output *out, struct wlr_output_state *s) {
	return out->accept;
}
static uint64_t mon_state_apply_color(Monitor *m, struct wlr_output_state *s) {
	assert(!m->wlr_output->headless);
	return s->identity;
}
static void mon_derive_color_state(Monitor *m, const struct wlr_output_state *s,
		const struct az_display_color *color) {
	m->rendered = *color;
}

static struct az_preferred wp, frog;
static void resolve(Monitor *m, struct az_preferred *result) {
	struct wlr_surface surface = {.client.mon = m};
	az_preferred_resolve(&surface, result);
}
static void mon_send_preferred_descriptions(Monitor *m) { resolve(m, &wp); }
static void frog_send_preferred_metadata_all(Monitor *m) { resolve(m, &frog); }
#include "render/az_color_change.h"

int main(void) {
	struct wlr_output out = {.name = "DP-1", .accept = true};
	struct wlr_output_state state = {.identity = 1};
	Monitor m = {.wlr_output = &out, .hdr = true, .hdr_max_luminance = 400};
	assert(az_color_commit(&m, &state, false));
	assert(!wp.identity && !frog.identity);
	az_color_notify(&m);
	assert(wp.max_luminance == 400 && wp.identity == frog.identity);
	uint64_t previous = wp.identity;
	m.hdr_max_luminance = 1000;
	state.identity = 2;
	out.accept = false;
	assert(!az_color_commit(&m, &state, true));
	assert(m.rendered.max_luminance == 400 && m.display_color.content_identity == 1);
	az_color_notify(&m);
	assert(wp.identity == previous && frog.identity == previous);

	out.accept = true;
	assert(az_color_commit(&m, &state, true));
	assert(wp.identity != previous && wp.identity == frog.identity);
	assert(frog.max_luminance == 1000 && m.display_color.content_identity == 2);
	previous = wp.identity;
	assert(az_color_commit(&m, &state, true));
	assert(wp.identity == previous && frog.identity == previous);

	/* A frame can fail before reaching the display. */
	m.hdr = false;
	struct az_display_color change = az_color_prepare(&m, &state);
	assert(!m.rendered.hdr && m.display_color.hdr);
	az_color_notify(&m);
	assert(wp.hdr && frog.hdr);
	az_color_finish(&m, change, false, true);
	assert(m.rendered.hdr && m.display_color.hdr);
	assert(az_color_commit(&m, &state, true));
	assert(!wp.hdr && !frog.hdr && wp.max_luminance == 203);

	out.headless = true;
	m.rendered.max_luminance = 0;
	assert(az_color_commit(&m, &state, false));
	assert(m.rendered.max_luminance == 1000);
}
