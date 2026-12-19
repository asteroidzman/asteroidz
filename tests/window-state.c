#include <assert.h>
#include <stdio.h>

#include "client/window_state.h"

#define FLOAT_ true
#define TILED_ false

static struct az_window_state st(bool floating, enum az_size_mode size) {
	return (struct az_window_state){.floating = floating, .size = size};
}

/* One request, the state it must leave, and exactly the effects it must ask
 * for. Each row is a rule a caller used to have to know. */
static void row(const char *what, struct az_window_state from,
		enum az_ws_request r, bool floating, enum az_size_mode size,
		uint32_t effects) {
	struct az_ws_step s = az_ws_request(from, r);
	if (s.next.floating != floating || s.next.size != size ||
		s.effects != effects) {
		fprintf(stderr, "FAIL %s: floating %d size %d effects %#x\n", what,
				s.next.floating, s.next.size, s.effects);
		assert(0);
	}
}

int main(void) {
	const uint32_t LEAVE = AZ_WS_FX_LEAVE_STACK, PLACE = AZ_WS_FX_PLACE_FLOAT,
				   RAISE = AZ_WS_FX_RAISE, ROOM = AZ_WS_FX_MAKE_ROOM;

	/* the open-maximized / tagmon bug: a monitor change keeps the size mode */
	row("floating maximized moves monitor",
		st(FLOAT_, AZ_SIZE_MAXIMIZED), AZ_WS_MONITOR_CHANGED,
		FLOAT_, AZ_SIZE_MAXIMIZED, 0);
	row("tiled maximized moves monitor",
		st(TILED_, AZ_SIZE_MAXIMIZED), AZ_WS_MONITOR_CHANGED,
		TILED_, AZ_SIZE_MAXIMIZED, 0);
	row("floating normal moves monitor",
		st(FLOAT_, AZ_SIZE_NORMAL), AZ_WS_MONITOR_CHANGED,
		FLOAT_, AZ_SIZE_NORMAL, PLACE);
	row("tiled normal moves monitor",
		st(TILED_, AZ_SIZE_NORMAL), AZ_WS_MONITOR_CHANGED,
		TILED_, AZ_SIZE_NORMAL, 0);

	/* placement never touches the size mode */
	row("tile a maximized window", st(TILED_, AZ_SIZE_MAXIMIZED), AZ_WS_TILE,
		TILED_, AZ_SIZE_MAXIMIZED, 0);
	row("float a maximized tiled window",
		st(TILED_, AZ_SIZE_MAXIMIZED), AZ_WS_FLOAT,
		FLOAT_, AZ_SIZE_MAXIMIZED, LEAVE);
	row("float a tiled window", st(TILED_, AZ_SIZE_NORMAL), AZ_WS_FLOAT,
		FLOAT_, AZ_SIZE_NORMAL, LEAVE | PLACE);
	row("float a floating window", st(FLOAT_, AZ_SIZE_NORMAL), AZ_WS_FLOAT,
		FLOAT_, AZ_SIZE_NORMAL, 0);
	row("tile a floating window", st(FLOAT_, AZ_SIZE_NORMAL), AZ_WS_TILE,
		TILED_, AZ_SIZE_NORMAL, ROOM);
	row("tile a tiled window", st(TILED_, AZ_SIZE_NORMAL), AZ_WS_TILE,
		TILED_, AZ_SIZE_NORMAL, 0);

	/* the swallow bug: ending one size mode leaves the other alone */
	row("unfullscreen a maximized window",
		st(FLOAT_, AZ_SIZE_MAXIMIZED), AZ_WS_UNFULLSCREEN,
		FLOAT_, AZ_SIZE_MAXIMIZED, 0);
	row("unmaximize a fullscreen window",
		st(FLOAT_, AZ_SIZE_FULLSCREEN), AZ_WS_UNMAXIMIZE,
		FLOAT_, AZ_SIZE_FULLSCREEN, 0);
	row("unmaximize a floating window",
		st(FLOAT_, AZ_SIZE_MAXIMIZED), AZ_WS_UNMAXIMIZE,
		FLOAT_, AZ_SIZE_NORMAL, PLACE);
	row("unmaximize a tiled window", st(TILED_, AZ_SIZE_MAXIMIZED),
		AZ_WS_UNMAXIMIZE, TILED_, AZ_SIZE_NORMAL, 0);
	row("unfullscreen a floating window",
		st(FLOAT_, AZ_SIZE_FULLSCREEN), AZ_WS_UNFULLSCREEN,
		FLOAT_, AZ_SIZE_NORMAL, PLACE);

	/* one size mode at a time */
	row("maximize a fullscreen window", st(TILED_, AZ_SIZE_FULLSCREEN),
		AZ_WS_MAXIMIZE, TILED_, AZ_SIZE_MAXIMIZED, LEAVE | RAISE);
	row("fullscreen a maximized window", st(FLOAT_, AZ_SIZE_MAXIMIZED),
		AZ_WS_FULLSCREEN, FLOAT_, AZ_SIZE_FULLSCREEN, LEAVE | RAISE);

	/* real fullscreen ends fake fullscreen; maximize does not */
	struct az_window_state fake = st(TILED_, AZ_SIZE_NORMAL);
	fake.fake_fullscreen = true;
	assert(!az_ws_request(fake, AZ_WS_FULLSCREEN).next.fake_fullscreen);
	assert(az_ws_request(fake, AZ_WS_MAXIMIZE).next.fake_fullscreen);

	/* pinning floats a tiled window; unpinning leaves placement alone */
	row("pin a tiled window", st(TILED_, AZ_SIZE_NORMAL), AZ_WS_PIN, FLOAT_,
		AZ_SIZE_NORMAL, LEAVE | PLACE | RAISE);
	row("pin a floating window", st(FLOAT_, AZ_SIZE_NORMAL), AZ_WS_PIN, FLOAT_,
		AZ_SIZE_NORMAL, RAISE);
	assert(az_ws_request(st(FLOAT_, AZ_SIZE_NORMAL), AZ_WS_PIN).next.pinned);
	row("unpin", st(FLOAT_, AZ_SIZE_NORMAL), AZ_WS_UNPIN, FLOAT_,
		AZ_SIZE_NORMAL, 0);

	/* fake fullscreen ends real fullscreen */
	row("fake-fullscreen a fullscreen floating window",
		st(FLOAT_, AZ_SIZE_FULLSCREEN), AZ_WS_FAKE_FULLSCREEN, FLOAT_,
		AZ_SIZE_NORMAL, PLACE);
	row("fake-fullscreen a maximized window", st(TILED_, AZ_SIZE_MAXIMIZED),
		AZ_WS_FAKE_FULLSCREEN, TILED_, AZ_SIZE_MAXIMIZED, 0);
	assert(az_ws_request(st(TILED_, AZ_SIZE_NORMAL), AZ_WS_FAKE_FULLSCREEN)
			   .next.fake_fullscreen);
	assert(!az_ws_request(fake, AZ_WS_UNFAKE_FULLSCREEN).next.fake_fullscreen);

	/* pinned and scratchpad imply floating; tiling drops them */
	struct az_window_state pinned = st(FLOAT_, AZ_SIZE_NORMAL);
	pinned.pinned = true;
	struct az_ws_step s = az_ws_request(pinned, AZ_WS_TILE);
	assert(!s.next.pinned && !s.next.floating);
	struct az_window_state scratch = st(TILED_, AZ_SIZE_NORMAL);
	scratch.scratchpad = true; /* an inconsistent input is repaired */
	assert(az_ws_request(scratch, AZ_WS_MONITOR_CHANGED).next.floating);
	s = az_ws_request(scratch, AZ_WS_TILE);
	assert(!s.next.scratchpad && !s.next.floating);

	/* one layer answer */
	assert(az_ws_layer(st(TILED_, AZ_SIZE_NORMAL), false) == AZ_WS_LAYER_TILE);
	assert(az_ws_layer(st(FLOAT_, AZ_SIZE_NORMAL), false) == AZ_WS_LAYER_TOP);
	assert(az_ws_layer(st(TILED_, AZ_SIZE_MAXIMIZED), false) ==
		   AZ_WS_LAYER_MAXIMIZE);
	assert(az_ws_layer(st(FLOAT_, AZ_SIZE_FULLSCREEN), false) ==
		   AZ_WS_LAYER_FULLSCREEN);
	assert(az_ws_layer(st(FLOAT_, AZ_SIZE_FULLSCREEN), true) ==
		   AZ_WS_LAYER_OVERLAY);

	/* the opening size: rule wins, silent defers, fullscreen beats maximized */
	const enum az_size_mode N = AZ_SIZE_NORMAL, M = AZ_SIZE_MAXIMIZED,
							F = AZ_SIZE_FULLSCREEN;
	assert(az_ws_opening_size(N, -1, -1, false, false) == N);
	assert(az_ws_opening_size(N, 1, -1, false, false) == F);
	assert(az_ws_opening_size(N, -1, 1, false, false) == M);
	assert(az_ws_opening_size(N, 1, 1, false, false) == F);
	assert(az_ws_opening_size(N, -1, -1, true, false) == F);
	assert(az_ws_opening_size(N, 0, -1, true, false) == N); /* rule says no */
	assert(az_ws_opening_size(N, -1, -1, false, true) == M);
	assert(az_ws_opening_size(N, -1, 0, false, true) == N); /* rule says no */
	assert(az_ws_opening_size(N, -1, 1, true, false) == F); /* fs beats max */
	assert(az_ws_opening_size(F, -1, -1, false, false) == F); /* swallowed */
	assert(az_ws_opening_size(M, -1, -1, false, false) == M);
	assert(az_ws_opening_size(F, 0, -1, false, false) == N);

	printf("window-state: ok\n");
	return 0;
}
