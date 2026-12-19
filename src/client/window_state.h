#ifndef AZ_WINDOW_STATE_H
#define AZ_WINDOW_STATE_H

/*
 * ── WINDOW STATE: PLACEMENT, SIZE MODE, AND THE RULES BETWEEN THEM ─────────
 *
 * A window's state is a placement (tiled or floating) plus a size mode
 * (normal, maximized or fullscreen -- exactly one), with a few attributes on
 * top. See GLOSSARY.md.
 *
 * This header is the rules and nothing else: no wlroots, no Client, so
 * tests/window-state.c can table-test every request. What a request DOES to
 * the scene, the client and the protocols is the adapter in asteroidz.c
 * (client_state_request / client_state_resync), driven by the effects
 * returned here.
 *
 * Why it exists: the setters used to be transitions AND reconcilers at once.
 * setmon() re-asserted a window's state by calling setfloating(c, 1), whose
 * transition side effects cleared maximize -- so a floating maximized window
 * lost its maximize on every monitor move, and an open-maximized rule on a
 * floating window did nothing. Here, changing placement never touches the
 * size mode, and a monitor change is a request of its own that changes no
 * state at all.
 */

#include <stdbool.h>
#include <stdint.h>

enum az_size_mode {
	AZ_SIZE_NORMAL,
	AZ_SIZE_MAXIMIZED,
	AZ_SIZE_FULLSCREEN,
};

struct az_window_state {
	bool floating;
	enum az_size_mode size;
	bool fake_fullscreen; /* told it is fullscreen, keeps its size */
	bool pinned;          /* implies floating */
	bool scratchpad;      /* a named scratchpad; implies floating */
};

enum az_ws_request {
	AZ_WS_FLOAT,
	AZ_WS_TILE,
	AZ_WS_MAXIMIZE,
	AZ_WS_UNMAXIMIZE,  /* only ends maximize; a fullscreen window stays */
	AZ_WS_FULLSCREEN,
	AZ_WS_UNFULLSCREEN, /* only ends fullscreen; a maximized window stays */
	AZ_WS_MONITOR_CHANGED,
	AZ_WS_PIN,
	AZ_WS_UNPIN,
	AZ_WS_FAKE_FULLSCREEN,
	AZ_WS_UNFAKE_FULLSCREEN,
};

enum az_ws_effect {
	AZ_WS_FX_LEAVE_STACK = 1u << 0, /* leave the scroller stack */
	AZ_WS_FX_PLACE_FLOAT = 1u << 1, /* restore the floating geometry here */
	AZ_WS_FX_RAISE = 1u << 2,       /* raise above its siblings */
	AZ_WS_FX_MAKE_ROOM = 1u << 3,   /* sized windows on its tag go normal */
};

struct az_ws_step {
	struct az_window_state next;
	uint32_t effects;
};

static inline struct az_ws_step az_ws_request(struct az_window_state s,
		enum az_ws_request r) {
	struct az_ws_step step = {s, 0};
	struct az_window_state *n = &step.next;

	switch (r) {
	case AZ_WS_FLOAT:
		if (!s.floating) {
			n->floating = true;
			step.effects |= AZ_WS_FX_LEAVE_STACK;
			if (s.size == AZ_SIZE_NORMAL)
				step.effects |= AZ_WS_FX_PLACE_FLOAT;
		}
		break;
	case AZ_WS_TILE:
		/* a tiled window cannot be pinned or in the scratchpad: tiling one
		 * drops those rather than refusing */
		n->floating = false;
		n->pinned = false;
		n->scratchpad = false;
		if (s.floating)
			step.effects |= AZ_WS_FX_MAKE_ROOM;
		break;
	case AZ_WS_MAXIMIZE:
		n->size = AZ_SIZE_MAXIMIZED;
		step.effects |= AZ_WS_FX_LEAVE_STACK | AZ_WS_FX_RAISE;
		break;
	case AZ_WS_FULLSCREEN:
		n->size = AZ_SIZE_FULLSCREEN;
		n->fake_fullscreen = false;
		step.effects |= AZ_WS_FX_LEAVE_STACK | AZ_WS_FX_RAISE;
		break;
	case AZ_WS_UNMAXIMIZE:
	case AZ_WS_UNFULLSCREEN:
		if (s.size == (r == AZ_WS_UNMAXIMIZE ? AZ_SIZE_MAXIMIZED
											 : AZ_SIZE_FULLSCREEN)) {
			n->size = AZ_SIZE_NORMAL;
			if (s.floating)
				step.effects |= AZ_WS_FX_PLACE_FLOAT;
		}
		break;
	case AZ_WS_PIN:
		n->pinned = true;
		step.effects |= AZ_WS_FX_RAISE;
		if (!s.floating) {
			step.effects |= AZ_WS_FX_LEAVE_STACK;
			if (s.size == AZ_SIZE_NORMAL)
				step.effects |= AZ_WS_FX_PLACE_FLOAT;
		}
		break;
	case AZ_WS_UNPIN:
		n->pinned = false;
		break;
	case AZ_WS_FAKE_FULLSCREEN:
		/* told it is fullscreen while it keeps its size: real fullscreen
		 * would contradict that, so it ends */
		n->fake_fullscreen = true;
		if (s.size == AZ_SIZE_FULLSCREEN) {
			n->size = AZ_SIZE_NORMAL;
			if (s.floating)
				step.effects |= AZ_WS_FX_PLACE_FLOAT;
		}
		break;
	case AZ_WS_UNFAKE_FULLSCREEN:
		n->fake_fullscreen = false;
		break;
	case AZ_WS_MONITOR_CHANGED:
		/* no state changes; a normal floating window's geometry belongs to
		 * the monitor it left */
		if (s.floating && s.size == AZ_SIZE_NORMAL)
			step.effects |= AZ_WS_FX_PLACE_FLOAT;
		break;
	}

	if (n->pinned || n->scratchpad)
		n->floating = true;
	return step;
}

enum az_ws_layer {
	AZ_WS_LAYER_TILE,
	AZ_WS_LAYER_TOP,
	AZ_WS_LAYER_MAXIMIZE,
	AZ_WS_LAYER_FULLSCREEN,
	AZ_WS_LAYER_OVERLAY,
};

/* The one answer to "which scene layer". Fullscreen has its own layer above
 * the top one so a bar (re)mapping there can never stack over it; overlay is
 * an explicit user choice and outranks everything. */
static inline enum az_ws_layer az_ws_layer(struct az_window_state s,
		bool overlay) {
	if (overlay)
		return AZ_WS_LAYER_OVERLAY;
	if (s.size == AZ_SIZE_FULLSCREEN)
		return AZ_WS_LAYER_FULLSCREEN;
	if (s.size == AZ_SIZE_MAXIMIZED)
		return AZ_WS_LAYER_MAXIMIZE;
	return s.floating ? AZ_WS_LAYER_TOP : AZ_WS_LAYER_TILE;
}

/* The size mode a window opens in. A rule that says (0 or 1) wins; a rule
 * that is silent (-1) defers to the app's own request and to the size the
 * window already carries -- a swallowing window inherits its terminal's.
 * `app_maximized` is the app's request only when it is not ignored.
 * Fullscreen beats maximized. */
static inline enum az_size_mode az_ws_opening_size(enum az_size_mode current,
												   int rule_fullscreen,
												   int rule_maximized,
												   bool app_fullscreen,
												   bool app_maximized) {
	bool fullscreen = rule_fullscreen >= 0
						  ? rule_fullscreen > 0
						  : app_fullscreen || current == AZ_SIZE_FULLSCREEN;
	if (fullscreen)
		return AZ_SIZE_FULLSCREEN;
	bool maximized = rule_maximized >= 0
						 ? rule_maximized > 0
						 : app_maximized || current == AZ_SIZE_MAXIMIZED;
	return maximized ? AZ_SIZE_MAXIMIZED : AZ_SIZE_NORMAL;
}

#endif
