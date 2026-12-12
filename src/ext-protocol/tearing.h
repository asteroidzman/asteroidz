#include <wlr/types/wlr_tearing_control_v1.h>

struct tearing_controller {
	struct wlr_tearing_control_v1 *tearing_control;
	struct wl_listener set_hint;
	struct wl_listener destroy;
};

struct wlr_tearing_control_manager_v1 *tearing_control;
struct wl_listener tearing_new_object;

static void handle_controller_set_hint(struct wl_listener *listener,
									   void *data) {
	struct tearing_controller *controller =
		wl_container_of(listener, controller, set_hint);
	Client *c = NULL;

	toplevel_from_wlr_surface(controller->tearing_control->surface, &c, NULL);

	if (c) {
		/*
		 * tearing_control->current is actually an enum:
		 * WP_TEARING_CONTROL_V1_PRESENTATION_HINT_VSYNC = 0
		 * WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC = 1
		 *
		 * Using it as a bool here allows us to not ship the XML.
		 */
		c->tearing_hint = controller->tearing_control->current;
	}
}

static void handle_controller_destroy(struct wl_listener *listener,
									  void *data) {
	struct tearing_controller *controller =
		wl_container_of(listener, controller, destroy);
	wl_list_remove(&controller->set_hint.link);
	wl_list_remove(&controller->destroy.link);
	free(controller);
}

void handle_tearing_new_object(struct wl_listener *listener, void *data) {
	struct wlr_tearing_control_v1 *new_tearing_control = data;

	enum wp_tearing_control_v1_presentation_hint hint =
		wlr_tearing_control_manager_v1_surface_hint_from_surface(
			tearing_control, new_tearing_control->surface);
	wlr_log(WLR_DEBUG, "New presentation hint %d received for surface %p", hint,
			new_tearing_control->surface);

	struct tearing_controller *controller =
		ecalloc(1, sizeof(struct tearing_controller));
	controller->tearing_control = new_tearing_control;

	controller->set_hint.notify = handle_controller_set_hint;
	wl_signal_add(&new_tearing_control->events.set_hint, &controller->set_hint);

	controller->destroy.notify = handle_controller_destroy;
	wl_signal_add(&new_tearing_control->events.destroy, &controller->destroy);
}

/*
 * ── DOES THIS CLIENT ASK TO TEAR? ─────────────────────────────────────────
 *
 * M13. Per-client and nothing else: no focus in it, no output, no global
 * setting. Extracted because check_tearing_frame_allow() answers a different
 * question -- "is the compositor going to tear THIS frame" -- which depends on
 * which window is focused, and the inspector needs the per-window half to
 * report anything truthful about a window that is not currently focused.
 *
 * VIDEO NEVER TEARS, in both modes. It used to be excluded only in the
 * fullscreen-only mode: with `allow_tearing 1` a video client that set a
 * tearing hint would tear, despite the comment two lines away saying video
 * players must never. Unifying the two branches fixes that, and it is a
 * behaviour change rather than a refactor -- stated here because it is one.
 *
 * An explicit force_tearing still wins over everything, including VIDEO: it is
 * the operator overriding the classification on purpose.
 */
static inline bool client_tearing_eligible(Client *c) {
	if (c == NULL) {
		return false;
	}
	if (c->force_tearing != STATE_UNSPECIFIED) {
		return c->force_tearing == STATE_ENABLED;
	}
	enum az_present_class pc = az_present_class_of(c, NULL);
	if (pc == AZ_PRESENT_CLASS_VIDEO) {
		return false;
	}
	/* A tearing hint is the client asking through the protocol; GAME is the
	 * class asking on its behalf. Either counts as a request. */
	return c->tearing_hint || pc == AZ_PRESENT_CLASS_GAME;
}

bool check_tearing_frame_allow(Monitor *m) {
	/* never allow tearing when disabled */
	if (!config.allow_tearing) {
		return false;
	}

	Client *c = selmon != NULL ? selmon->sel : NULL;

	/* tearing is only allowed for the output with the active client */
	if (!c || c->mon != m) {
		return false;
	}

	/* TEARING_FULLSCREEN_ONLY additionally requires fullscreen; TEARING_ENABLED
	 * allows any window that asks. */
	if (config.allow_tearing != TEARING_ENABLED && !c->isfullscreen) {
		return false;
	}

	return client_tearing_eligible(c);
}
