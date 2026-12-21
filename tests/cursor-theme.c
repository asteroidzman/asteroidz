#include <assert.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_xcursor_manager.h>

typedef struct {
	struct wl_list link;
	struct wlr_output *wlr_output;
} Monitor;
static struct wl_list mons;
static struct wl_display *dpy;
static struct wl_event_source *hide_cursor_source;
static struct wlr_cursor *cursor;
static struct wlr_xcursor_manager *cursor_mgr;
static bool cursor_hidden, fail_scale, fail_timer;
static Monitor *xytomon(double x, double y) { return NULL; }
static int hidecursor(void *data) { return 0; }

static bool load_scale(struct wlr_xcursor_manager *mgr, float scale) {
	return !(fail_scale && scale == 2) && wlr_xcursor_manager_load(mgr, scale);
}
static struct wl_event_source *add_timer(struct wl_event_loop *loop,
		wl_event_loop_timer_func_t cb, void *data) {
	return fail_timer ? NULL : wl_event_loop_add_timer(loop, cb, data);
}
#define wlr_xcursor_manager_load load_scale
#define wl_event_loop_add_timer add_timer
#include "render/az_cursor.h"

int main(void) {
	dpy = wl_display_create();
	cursor = wlr_cursor_create();
	wl_list_init(&mons);
	Monitor m = {.wlr_output = &(struct wlr_output){.enabled = true, .scale = 2}};
	wl_list_insert(&mons, &m.link);
	assert(az_cursor_apply_style(NULL, 24, 1000));
	az_cursor_set_xcursor("left_ptr");
	assert(az_cursor.image_pushed && az_cursor.buffer);
	struct wlr_buffer *image = az_cursor.buffer;
	struct wl_event_source *timer = hide_cursor_source;
	fail_scale = true;
	assert(!az_cursor_apply_style(NULL, 32, 0));
	fail_scale = false;
	fail_timer = true;
	assert(!az_cursor_apply_style(NULL, 32, 0));
	fail_timer = false;
	assert(az_cursor.buffer == image && timer == hide_cursor_source);
	assert(az_cursor_mgr_generation == 2);
	assert(az_cursor_hide_ms == 1000);
	az_cursor_hide();
	cursor_hidden = true;
	az_cursor.xcursor_index = 99;
	assert(az_cursor_apply_style(NULL, 32, 0));
	assert(!az_cursor.image_pushed && az_cursor.xcursor_index == 0);
	assert(az_cursor.xcursor_scale == 2);
	assert(wlr_xcursor_manager_get_xcursor(cursor_mgr, "left_ptr", 1));
	cursor_hidden = false;
	az_cursor_show();
	assert(az_cursor.image_pushed && az_cursor.buffer);
	assert(strcmp(az_cursor.xcursor_name, "left_ptr") == 0);
	struct wlr_surface surface = {0};
	wl_signal_init(&surface.events.commit);
	wl_signal_init(&surface.events.destroy);
	wlr_addon_set_init(&surface.addons);
	az_cursor_set_surface(&surface, 4, 5);
	assert(az_cursor_apply_style(NULL, 24, 0));
	assert(az_cursor.surface == &surface && az_cursor.surface_listening);
	assert(az_cursor.surface_hotspot_x == 4);
	az_cursor_set_surface(NULL, 0, 0);
	wlr_addon_set_finish(&surface.addons);
	assert(az_cursor_apply_style(NULL, 24, 0));
	assert(!az_cursor.image_pushed);
	az_cursor_finish();
	wl_event_source_remove(hide_cursor_source);
	wlr_cursor_destroy(cursor);
	wlr_xcursor_manager_destroy(cursor_mgr);
	wl_display_destroy(dpy);
}
