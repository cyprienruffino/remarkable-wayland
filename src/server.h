#pragma once

#include <stdbool.h>
#include <sys/types.h>
#include <wayland-server-core.h>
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
	// The output, in layout coordinates (the framebuffer over the scale)
	int width, height;

	struct wl_list toplevels;

	struct rw_touch_point touch[MAX_TOUCH_POINTS];
	bool pen_down;
	double pen_off_x, pen_off_y; // as for touch points, while the pen is down

	// The Type Folio (or any keyboard), read with evdev
	struct wlr_keyboard keyboard;
	bool keyboard_ready;
	struct wl_list keyboard_devices; // rw_keyboard_device
	int inotify_fd;
	struct wl_event_source *inotify_source;

	pid_t child;
	int exit_code;

	struct wl_listener new_output;
	struct wl_listener output_frame;
	struct wl_listener new_xdg_toplevel;
	struct wl_listener new_xdg_popup;
	struct wl_listener request_set_selection;
	struct wl_listener request_set_primary_selection;
	struct wl_listener keyboard_key;
	struct wl_listener keyboard_modifiers;
};

// input.c
void input_init(struct rw_server *server);
void input_finish(struct rw_server *server);
// A message from AppLoad: touch, pen
void input_handle_qtfb(struct rw_server *server, const struct qtfb_input_contents *in);
// The surface under a point in layout coordinates, and the point in its own
struct wlr_surface *surface_at(struct rw_server *server, double lx, double ly,
	double *sx, double *sy);
void focus_surface(struct rw_server *server, struct wlr_surface *surface);
