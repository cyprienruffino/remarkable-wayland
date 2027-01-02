#pragma once

#include <stdbool.h>
#include <pixman.h>
#include <sys/types.h>
#include <time.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <wlr/types/wlr_keyboard.h>

#include "qtfb.h"

#define MAX_TOUCH_POINTS 16

struct rw_touch_point {
	int id; // AppLoad's, -1 when free
	double off_x, off_y; // layout minus surface coordinates, at touch down
};

struct rw_server {
	struct wl_display *display;
	struct wl_event_loop *loop;
	struct wlr_backend *backend;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;
	struct wlr_output_layout *output_layout;
	struct wlr_output *output;
	struct wlr_scene_output *scene_output;
	struct wlr_scene_rect *background;
	struct wlr_seat *seat;
	struct wlr_xdg_shell *xdg_shell;

	struct qtfb fb;
	float scale;
	enum wl_output_transform transform; // following AppLoad's rotation
	// The output, in layout coordinates (the framebuffer, turned, over the
	// scale)
	int width, height;

	// Refresh modes: a fixed one, or -1 for auto: fast while updates follow
	// each other quickly, then the area refreshed fast again, cleanly
	int refresh_mode;
	struct timespec last_update, burst_start;
	int burst_frames; // frames in the current burst
	long burst_area; // pixels they updated, overlaps counted again
	pixman_region32_t fast_area;
	struct wl_event_source *cleanup_timer;
	bool cleanup_pending;
	struct timespec last_typed; // the last key that types, 0 for none
	// A large first frame, held back in case it starts an animation
	pixman_region32_t held_area;
	struct wl_event_source *hold_timer;

	struct wl_list toplevels;

	struct rw_touch_point touch[MAX_TOUCH_POINTS];
	bool pen_down;
	double pen_off_x, pen_off_y; // as for touch points, while the pen is down

	// The Type Folio (or any keyboard), read with evdev
	struct wlr_keyboard keyboard;
	bool keyboard_ready;
	// AppLoad's on-screen keyboard, US: the seat's keyboard is the one last
	// typed on
	struct wlr_keyboard vkb;
	bool vkb_shift; // its Shift, held
	struct wlr_keyboard *active_keyboard;
	struct wl_list keyboard_devices; // rw_keyboard_device
	int inotify_fd;
	struct wl_event_source *inotify_source;

	pid_t child;
	int exit_code;
	// Closing: the windows were asked to close, the app is given time to
	// exit (to save its state) before it's stopped
	bool closing;
	int close_stage;
	struct wl_event_source *close_timer;
	struct wl_event_source *qtfb_source;

	// On a socket given (-L, by a terminal): no app of its own, the
	// compositor exits once no client is left
	bool session;
	bool grab_keyboards; // the terminal mustn't get the keys meanwhile
	int clients;
	struct wl_listener client_created;
	struct wl_event_source *idle_timer;

	struct wl_listener new_output;
	struct wl_listener output_frame;
	struct wl_listener new_xdg_toplevel;
	struct wl_listener new_xdg_popup;
	struct wl_listener new_decoration;
	struct wl_listener request_set_selection;
	struct wl_listener request_set_primary_selection;
	struct wl_listener keyboard_key;
	struct wl_listener keyboard_modifiers;
	struct wl_listener vkb_key;
	struct wl_listener vkb_modifiers;
};

// input.c
void input_init(struct rw_server *server);
void input_finish(struct rw_server *server);
// A message from AppLoad: touch, pen, its keyboard
void input_handle_qtfb(struct rw_server *server, const struct qtfb_input_contents *in);
// The surface under a point in layout coordinates, and the point in its own
struct wlr_surface *surface_at(struct rw_server *server, double lx, double ly,
	double *sx, double *sy);
void focus_surface(struct rw_server *server, struct wlr_surface *surface);

// A key that types was pressed (or one that ends typing: Return, arrows...):
// what follows it is refreshed for typing (main.c)
void refresh_key_pressed(struct rw_server *server, bool types);
