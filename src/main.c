// remarkable-wayland-appload: a Wayland compositor inside an AppLoad window.
//
// wlroots composites the app's windows in software (pixman) on a headless
// output the size of the screen. Each frame, the changed rows are found by
// comparing the new frame with AppLoad's framebuffer (the last frame sent),
// copied there, and sent to AppLoad as rectangles, which xochitl refreshes.
//
// It shows one app at a time, maximised, with its dialogs and menus, and
// exits with it. Started from tinywl, wlroots' example compositor.
#define _GNU_SOURCE
#include <drm_fourcc.h>
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>

#include "server.h"

struct rw_toplevel {
	struct wl_list link;
	struct rw_server *server;
	struct wlr_xdg_toplevel *xdg_toplevel;
	struct wlr_scene_tree *scene_tree;
	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
};

struct rw_popup {
	struct wlr_xdg_popup *xdg_popup;
	struct wl_listener commit;
	struct wl_listener destroy;
};

// Frames: from the output to AppLoad's framebuffer

#define MAX_UPDATES 16
#define BAND_GAP 4 // unchanged rows a changed band may span

struct band {
	int y0, y1; // rows, y1 excluded
	int x0, x1;
	bool open;
};

struct updates {
	struct wlr_box boxes[MAX_UPDATES];
	int count;
	bool overflow;
	struct wlr_box all; // the bounding box of every change
};

static void updates_add(struct updates *u, int x0, int y0, int x1, int y1) {
	struct wlr_box box = { x0, y0, x1 - x0, y1 - y0 };
	if (u->count == 0 && !u->overflow) {
		u->all = box;
	} else {
		int ax1 = u->all.x + u->all.width, ay1 = u->all.y + u->all.height;
		u->all.x = u->all.x < x0 ? u->all.x : x0;
		u->all.y = u->all.y < y0 ? u->all.y : y0;
		u->all.width = (ax1 > x1 ? ax1 : x1) - u->all.x;
		u->all.height = (ay1 > y1 ? ay1 : y1) - u->all.y;
	}
	if (u->count < MAX_UPDATES) {
		u->boxes[u->count++] = box;
	} else {
		u->overflow = true;
	}
}

static void band_close(struct band *b, struct updates *u) {
	if (b->open) {
		updates_add(u, b->x0, b->y0, b->x1, b->y1);
		b->open = false;
	}
}

static inline uint16_t xrgb_to_565(uint32_t p) {
	return (uint16_t)(((p >> 8) & 0xf800) | ((p >> 5) & 0x07e0) | ((p >> 3) & 0x001f));
}

// One damaged rectangle of the frame: its changed rows, copied to the
// framebuffer, grouped into bands
static void push_rect(struct rw_server *server, const uint8_t *data, uint32_t format,
		size_t stride, const pixman_box32_t *r, struct updates *u) {
	struct qtfb *fb = &server->fb;
	int x0 = r->x1 < 0 ? 0 : r->x1, x1 = r->x2 > fb->width ? fb->width : r->x2;
	int y0 = r->y1 < 0 ? 0 : r->y1, y1 = r->y2 > fb->height ? fb->height : r->y2;
	if (x0 >= x1 || y0 >= y1) {
		return;
	}
	uint16_t row[x1 - x0];
	struct band band = { .open = false };
	int clean = 0;
	for (int y = y0; y < y1; y++) {
		const uint8_t *src = data + (size_t)y * stride;
		const uint16_t *line;
		if (format == DRM_FORMAT_RGB565) {
			line = (const uint16_t *)src + x0;
		} else {
			const uint32_t *px = (const uint32_t *)src;
			for (int x = x0; x < x1; x++) {
				row[x - x0] = xrgb_to_565(px[x]);
			}
			line = row;
		}
		uint16_t *dst = fb->pixels + (size_t)y * fb->width + x0;
		int first = -1, last = -1;
		for (int i = 0; i < x1 - x0; i++) {
			if (line[i] != dst[i]) {
				first = i;
				break;
			}
		}
		if (first >= 0) {
			for (int i = x1 - x0 - 1; i >= first; i--) {
				if (line[i] != dst[i]) {
					last = i;
					break;
				}
			}
			memcpy(dst + first, line + first, (size_t)(last - first + 1) * 2);
			int cx0 = x0 + first, cx1 = x0 + last + 1;
			if (band.open) {
				band.x0 = band.x0 < cx0 ? band.x0 : cx0;
				band.x1 = band.x1 > cx1 ? band.x1 : cx1;
				band.y1 = y + 1;
			} else {
				band = (struct band){ y, y + 1, cx0, cx1, true };
			}
			clean = 0;
		} else if (band.open && ++clean > BAND_GAP) {
			band_close(&band, u);
		}
	}
	band_close(&band, u);
}

// Refresh modes, in auto: once updates have kept coming for a while
// (scrolling, typing, animations), they're refreshed fast, and when they
// stop, what was refreshed fast is refreshed again cleanly, as the UI is. A
// tap's few frames stay in UI mode. A burst that redraws much of the screen
// (a scroll animation, a page sliding in) goes fast from its second frame:
// each of its frames in UI mode would be a full, flashing refresh. Apps draw
// slowly on the tablet's CPU, so their frames can be half a second apart.
// A large frame that starts a burst waits a little for the next one: if it
// comes, both are refreshed fast, otherwise it's refreshed as the UI is.
// What typing changes is refreshed fast at once, however little or much it is
// (a browser's suggestions, under its address bar, are redrawn with each
// letter), and cleanly only once the typing has stopped for good: a pause
// between two letters is often longer than the one that ends a burst.

#define BURST_GAP_MS 600 // updates closer than this are one burst
#define BURST_FAST_MS 400 // a burst this long is refreshed fast from then on
#define BURST_LARGE_DIV 4 // a burst updating a quarter of the screen is large
#define HOLD_MS 150 // how long a large first frame waits for a second one
#define TYPING_MS 1500 // updates this long after a letter come from typing it
#define TINY_DIV 500 // an update this small a part of the screen: a cursor's

static long ms_between(const struct timespec *a, const struct timespec *b) {
	return (b->tv_sec - a->tv_sec) * 1000 + (b->tv_nsec - a->tv_nsec) / 1000000;
}

static void send_boxes(struct rw_server *server, const struct wlr_box *boxes, int count,
		const struct wlr_box *all, bool overflow) {
	if (overflow) {
		qtfb_update(&server->fb, all->x, all->y, all->width, all->height);
		return;
	}
	for (int i = 0; i < count; i++) {
		qtfb_update(&server->fb, boxes[i].x, boxes[i].y, boxes[i].width, boxes[i].height);
	}
}

static void send_region(struct rw_server *server, pixman_region32_t *region) {
	int n = 0;
	const pixman_box32_t *rects = pixman_region32_rectangles(region, &n);
	if (n == 0) {
		return;
	}
	struct wlr_box boxes[MAX_UPDATES];
	for (int i = 0; i < n && i < MAX_UPDATES; i++) {
		boxes[i] = (struct wlr_box){ rects[i].x1, rects[i].y1,
			rects[i].x2 - rects[i].x1, rects[i].y2 - rects[i].y1 };
	}
	const pixman_box32_t *e = pixman_region32_extents(region);
	struct wlr_box all = { e->x1, e->y1, e->x2 - e->x1, e->y2 - e->y1 };
	// Mostly one area, cut up by what was added to it: one refresh, rather
	// than one for each piece
	long area = 0;
	for (int i = 0; i < n; i++) {
		area += (long)(rects[i].x2 - rects[i].x1) * (rects[i].y2 - rects[i].y1);
	}
	send_boxes(server, boxes, n, &all,
		n > MAX_UPDATES || area >= (long)all.width * all.height / 2);
}

static void region_add_updates(pixman_region32_t *region, const struct updates *u) {
	if (u->overflow) {
		pixman_region32_union_rect(region, region,
			u->all.x, u->all.y, u->all.width, u->all.height);
		return;
	}
	for (int i = 0; i < u->count; i++) {
		pixman_region32_union_rect(region, region,
			u->boxes[i].x, u->boxes[i].y, u->boxes[i].width, u->boxes[i].height);
	}
}

static bool is_typing(struct rw_server *server, const struct timespec *now, long ms) {
	return server->last_typed.tv_sec != 0 && ms_between(&server->last_typed, now) < ms;
}

static void arm_cleanup(struct rw_server *server, const struct timespec *now) {
	const struct rw_settings *s = &server->settings;
	wl_event_source_timer_update(server->cleanup_timer,
		is_typing(server, now, s->typing_cleanup_ms) ? s->typing_cleanup_ms : s->cleanup_ms);
	server->cleanup_pending = true;
}

void refresh_key_pressed(struct rw_server *server, bool types) {
	if (!types) {
		server->last_typed = (struct timespec){ 0 };
		return;
	}
	clock_gettime(CLOCK_MONOTONIC, &server->last_typed);
	// Not between this letter and what it changes
	if (server->cleanup_pending) {
		arm_cleanup(server, &server->last_typed);
	}
}

static int cleanup_refresh(void *data) {
	struct rw_server *server = data;
	server->cleanup_pending = false;
	if (!pixman_region32_not_empty(&server->fast_area)) {
		return 0;
	}
	qtfb_set_refresh_mode(&server->fb, QTFB_REFRESH_UI);
	send_region(server, &server->fast_area);
	pixman_region32_clear(&server->fast_area);
	return 0;
}

// No second frame came: the held one is refreshed as the UI is
static int hold_expired(void *data) {
	struct rw_server *server = data;
	if (!pixman_region32_not_empty(&server->held_area)) {
		return 0;
	}
	qtfb_set_refresh_mode(&server->fb, QTFB_REFRESH_UI);
	send_region(server, &server->held_area);
	pixman_region32_clear(&server->held_area);
	return 0;
}

static void send_updates(struct rw_server *server, const struct updates *u) {
	if (u->count == 0 && !u->overflow) {
		return;
	}
	if (server->refresh_mode < 0) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		long area = 0, screen = (long)server->fb.width * server->fb.height;
		if (u->overflow) {
			area = (long)u->all.width * u->all.height;
		} else {
			for (int i = 0; i < u->count; i++) {
				area += (long)u->boxes[i].width * u->boxes[i].height;
			}
		}
		bool typing = is_typing(server, &now, TYPING_MS);
		if (!typing && area < screen / TINY_DIV) {
			// A blinking cursor: in the mode there is. Changing it
			// would refresh much more than a cursor
			if (server->fb.refresh_mode < 0) {
				qtfb_set_refresh_mode(&server->fb, QTFB_REFRESH_UI);
			}
			if (server->cleanup_pending) {
				region_add_updates(&server->fast_area, u);
			}
			send_boxes(server, u->boxes, u->count, &u->all, u->overflow);
			return;
		}
		if (server->last_update.tv_sec == 0 ||
				ms_between(&server->last_update, &now) >= BURST_GAP_MS) {
			server->burst_start = now;
			server->burst_frames = 0;
			server->burst_area = 0;
		}
		server->burst_frames++;
		server->burst_area += area;
		bool big = server->burst_area >= screen / BURST_LARGE_DIV;
		bool burst = typing ||
			(big && server->burst_frames >= 2) ||
			ms_between(&server->burst_start, &now) >= BURST_FAST_MS;
		server->last_update = now;
		if (!burst && big && server->burst_frames == 1) {
			region_add_updates(&server->held_area, u);
			wl_event_source_timer_update(server->hold_timer, HOLD_MS);
			return;
		}
		qtfb_set_refresh_mode(&server->fb, burst ? QTFB_REFRESH_FAST : QTFB_REFRESH_UI);
		if (pixman_region32_not_empty(&server->held_area)) {
			// The held frame, with this one
			wl_event_source_timer_update(server->hold_timer, 0);
			if (burst) {
				pixman_region32_union(&server->fast_area, &server->fast_area,
					&server->held_area);
			}
			send_region(server, &server->held_area);
			pixman_region32_clear(&server->held_area);
		}
		if (burst) {
			region_add_updates(&server->fast_area, u);
		}
		// An area refreshed in UI mode needs no second refresh, but one
		// refreshed fast before it still does, after this one too
		if (pixman_region32_not_empty(&server->fast_area)) {
			arm_cleanup(server, &now);
		}
	}
	send_boxes(server, u->boxes, u->count, &u->all, u->overflow);
}

static void push_frame(struct rw_server *server, struct wlr_buffer *buffer,
		const pixman_region32_t *damage) {
	void *data;
	uint32_t format;
	size_t stride;
	if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ,
			&data, &format, &stride)) {
		wlr_log(WLR_ERROR, "Can't read the output's buffer");
		return;
	}
	if (format != DRM_FORMAT_RGB565 && format != DRM_FORMAT_XRGB8888 &&
			format != DRM_FORMAT_ARGB8888) {
		wlr_log(WLR_ERROR, "Unexpected output format 0x%08x", format);
		wlr_buffer_end_data_ptr_access(buffer);
		return;
	}
	struct updates u = { .count = 0 };
	int n = 0;
	const pixman_box32_t *rects = damage ? pixman_region32_rectangles(
		(pixman_region32_t *)damage, &n) : NULL;
	if (damage == NULL) {
		pixman_box32_t all = { 0, 0, server->fb.width, server->fb.height };
		push_rect(server, data, format, stride, &all, &u);
	} else {
		for (int i = 0; i < n; i++) {
			push_rect(server, data, format, stride, &rects[i], &u);
		}
	}
	wlr_buffer_end_data_ptr_access(buffer);

	send_updates(server, &u);
}

// The next frame. wlroots passes on the buffer of a window that covers the
// screen, rather than drawing it, but meant to be scaled: at a fractional
// scale, it may be a pixel smaller than the screen, or larger by the next
// integer scale. It's copied as it is, so it has to be the screen's size.
static bool build_frame(struct rw_server *server, struct wlr_output_state *state) {
	wlr_output_state_init(state);
	if (!wlr_scene_output_build_state(server->scene_output, state, NULL)) {
		return false;
	}
	if (!(state->committed & WLR_OUTPUT_STATE_BUFFER) ||
			(state->buffer->width == server->fb.width &&
			state->buffer->height == server->fb.height)) {
		return true;
	}
	wlr_output_state_finish(state);
	wlr_output_lock_attach_render(server->output, true); // from now on, drawn
	wlr_output_state_init(state);
	return wlr_scene_output_build_state(server->scene_output, state, NULL);
}

static void output_frame(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, output_frame);
	struct wlr_output_state state;
	if (build_frame(server, &state)) {
		if ((state.committed & WLR_OUTPUT_STATE_BUFFER) && !server->fb.gone) {
			push_frame(server, state.buffer,
				(state.committed & WLR_OUTPUT_STATE_DAMAGE) ? &state.damage : NULL);
		}
		wlr_output_commit_state(server->output, &state);
	}
	wlr_output_state_finish(&state);

	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(server->scene_output, &now);
}

static void server_new_output(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, new_output);
	struct wlr_output *output = data;
	wlr_output_init_render(output, server->allocator, server->renderer);

	// RGB565, as AppLoad's framebuffer, if the renderer agrees; at most
	// 20 frames a second, more than e-ink shows
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, server->fb.width, server->fb.height, 20000);
	wlr_output_state_set_scale(&state, server->scale);
	wlr_output_state_set_transform(&state, server->transform);
	wlr_output_state_set_render_format(&state, DRM_FORMAT_RGB565);
	if (!wlr_output_commit_state(output, &state)) {
		wlr_log(WLR_INFO, "No RGB565 rendering: converting from XRGB8888");
		wlr_output_state_set_render_format(&state, DRM_FORMAT_XRGB8888);
		wlr_output_commit_state(output, &state);
	}
	wlr_output_state_finish(&state);

	server->output = output;
	server->output_frame.notify = output_frame;
	wl_signal_add(&output->events.frame, &server->output_frame);

	struct wlr_output_layout_output *l_output =
		wlr_output_layout_add_auto(server->output_layout, output);
	server->scene_output = wlr_scene_output_create(server->scene, output);
	wlr_scene_output_layout_add_output(server->scene_layout, l_output, server->scene_output);
}

// Windows: one app, maximised; its dialogs centred

static bool is_dialog(struct wlr_xdg_toplevel *toplevel) {
	return toplevel->parent != NULL;
}

static void toplevel_map(struct wl_listener *listener, void *data) {
	struct rw_toplevel *toplevel = wl_container_of(listener, toplevel, map);
	struct rw_server *server = toplevel->server;
	wl_list_insert(&server->toplevels, &toplevel->link);
	if (is_dialog(toplevel->xdg_toplevel)) {
		struct wlr_box *geo = &toplevel->xdg_toplevel->base->geometry;
		int x = (server->width - geo->width) / 2, y = (server->height - geo->height) / 2;
		wlr_scene_node_set_position(&toplevel->scene_tree->node,
			(x > 0 ? x : 0) - geo->x, (y > 0 ? y : 0) - geo->y);
	} else {
		struct wlr_box *geo = &toplevel->xdg_toplevel->base->geometry;
		wlr_scene_node_set_position(&toplevel->scene_tree->node, -geo->x, -geo->y);
	}
	wlr_scene_node_raise_to_top(&toplevel->scene_tree->node);
	wlr_xdg_toplevel_set_activated(toplevel->xdg_toplevel, true);
	focus_surface(server, toplevel->xdg_toplevel->base->surface);
}

static void toplevel_unmap(struct wl_listener *listener, void *data) {
	struct rw_toplevel *toplevel = wl_container_of(listener, toplevel, unmap);
	wl_list_remove(&toplevel->link);
	// Back to the window below, if any
	struct rw_server *server = toplevel->server;
	if (!wl_list_empty(&server->toplevels)) {
		struct rw_toplevel *next = wl_container_of(server->toplevels.next, next, link);
		focus_surface(server, next->xdg_toplevel->base->surface);
	}
}

static void toplevel_commit(struct wl_listener *listener, void *data) {
	struct rw_toplevel *toplevel = wl_container_of(listener, toplevel, commit);
	struct rw_server *server = toplevel->server;
	struct wlr_xdg_toplevel *xdg = toplevel->xdg_toplevel;
	if (!xdg->base->initial_commit) {
		return;
	}
	if (is_dialog(xdg)) {
		wlr_xdg_toplevel_set_size(xdg, 0, 0);
	} else {
		wlr_xdg_toplevel_set_size(xdg, server->width, server->height);
		wlr_xdg_toplevel_set_maximized(xdg, true);
		wlr_xdg_toplevel_set_tiled(xdg, WLR_EDGE_TOP | WLR_EDGE_BOTTOM |
			WLR_EDGE_LEFT | WLR_EDGE_RIGHT);
	}
}

static void toplevel_request_state(struct wl_listener *listener, void *data) {
	// Windows stay as they are: a configure answers the request
	struct rw_toplevel *toplevel = wl_container_of(listener, toplevel, request_maximize);
	if (toplevel->xdg_toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(toplevel->xdg_toplevel->base);
	}
}

static void toplevel_request_fullscreen(struct wl_listener *listener, void *data) {
	struct rw_toplevel *toplevel = wl_container_of(listener, toplevel, request_fullscreen);
	if (toplevel->xdg_toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(toplevel->xdg_toplevel->base);
	}
}

static void toplevel_destroy(struct wl_listener *listener, void *data) {
	struct rw_toplevel *toplevel = wl_container_of(listener, toplevel, destroy);
	wl_list_remove(&toplevel->map.link);
	wl_list_remove(&toplevel->unmap.link);
	wl_list_remove(&toplevel->commit.link);
	wl_list_remove(&toplevel->destroy.link);
	wl_list_remove(&toplevel->request_maximize.link);
	wl_list_remove(&toplevel->request_fullscreen.link);
	free(toplevel);
}

static void server_new_xdg_toplevel(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, new_xdg_toplevel);
	struct wlr_xdg_toplevel *xdg = data;
	struct rw_toplevel *toplevel = calloc(1, sizeof(*toplevel));
	toplevel->server = server;
	toplevel->xdg_toplevel = xdg;
	toplevel->scene_tree = wlr_scene_xdg_surface_create(&server->scene->tree, xdg->base);
	toplevel->scene_tree->node.data = toplevel;
	xdg->base->data = toplevel->scene_tree;

	toplevel->map.notify = toplevel_map;
	wl_signal_add(&xdg->base->surface->events.map, &toplevel->map);
	toplevel->unmap.notify = toplevel_unmap;
	wl_signal_add(&xdg->base->surface->events.unmap, &toplevel->unmap);
	toplevel->commit.notify = toplevel_commit;
	wl_signal_add(&xdg->base->surface->events.commit, &toplevel->commit);
	toplevel->destroy.notify = toplevel_destroy;
	wl_signal_add(&xdg->events.destroy, &toplevel->destroy);
	toplevel->request_maximize.notify = toplevel_request_state;
	wl_signal_add(&xdg->events.request_maximize, &toplevel->request_maximize);
	toplevel->request_fullscreen.notify = toplevel_request_fullscreen;
	wl_signal_add(&xdg->events.request_fullscreen, &toplevel->request_fullscreen);
}

// Menus and popups: kept on the screen
static void popup_commit(struct wl_listener *listener, void *data) {
	struct rw_popup *popup = wl_container_of(listener, popup, commit);
	if (!popup->xdg_popup->base->initial_commit) {
		return;
	}
	// The screen, in the coordinates of the popup's toplevel
	struct wlr_surface *parent = popup->xdg_popup->parent;
	struct wlr_xdg_popup *p;
	while ((p = wlr_xdg_popup_try_from_wlr_surface(parent)) != NULL) {
		parent = p->parent;
	}
	struct wlr_xdg_toplevel *top = wlr_xdg_toplevel_try_from_wlr_surface(parent);
	struct rw_toplevel *toplevel = NULL;
	if (top != NULL && top->base->data != NULL) {
		struct wlr_scene_tree *tree = top->base->data;
		toplevel = tree->node.data;
	}
	if (toplevel != NULL) {
		struct rw_server *server = toplevel->server;
		int tx = toplevel->scene_tree->node.x + top->base->geometry.x;
		int ty = toplevel->scene_tree->node.y + top->base->geometry.y;
		struct wlr_box box = { -tx, -ty, server->width, server->height };
		wlr_xdg_popup_unconstrain_from_box(popup->xdg_popup, &box);
	}
	wlr_xdg_surface_schedule_configure(popup->xdg_popup->base);
}

static void popup_destroy(struct wl_listener *listener, void *data) {
	struct rw_popup *popup = wl_container_of(listener, popup, destroy);
	wl_list_remove(&popup->commit.link);
	wl_list_remove(&popup->destroy.link);
	free(popup);
}

static void server_new_xdg_popup(struct wl_listener *listener, void *data) {
	struct wlr_xdg_popup *xdg_popup = data;
	struct wlr_xdg_surface *parent = wlr_xdg_surface_try_from_wlr_surface(xdg_popup->parent);
	if (parent == NULL || parent->data == NULL) {
		return;
	}
	struct rw_popup *popup = calloc(1, sizeof(*popup));
	popup->xdg_popup = xdg_popup;
	xdg_popup->base->data = wlr_scene_xdg_surface_create(parent->data, xdg_popup->base);
	popup->commit.notify = popup_commit;
	wl_signal_add(&xdg_popup->base->surface->events.commit, &popup->commit);
	popup->destroy.notify = popup_destroy;
	wl_signal_add(&xdg_popup->events.destroy, &popup->destroy);
}

// Rotation: the output turns with the screen, and the windows fit it again

// The output's transform for AppLoad's rotation: on R90 the screen's top is
// the framebuffer's left edge, on L90 its right edge
static enum wl_output_transform transform_for(int rotation) {
	switch (rotation) {
	case QTFB_ROTATION_R90: return WL_OUTPUT_TRANSFORM_90;
	case QTFB_ROTATION_L90: return WL_OUTPUT_TRANSFORM_270;
	case QTFB_ROTATION_180: return WL_OUTPUT_TRANSFORM_180;
	default: return WL_OUTPUT_TRANSFORM_NORMAL;
	}
}

static void set_layout_size(struct rw_server *server) {
	bool turned = server->transform == WL_OUTPUT_TRANSFORM_90 ||
		server->transform == WL_OUTPUT_TRANSFORM_270;
	int w = turned ? server->fb.height : server->fb.width;
	int h = turned ? server->fb.width : server->fb.height;
	server->width = (int)(w / server->scale);
	server->height = (int)(h / server->scale);
}

static void arrange(struct rw_server *server) {
	wlr_scene_rect_set_size(server->background, server->width, server->height);
	struct rw_toplevel *toplevel;
	wl_list_for_each(toplevel, &server->toplevels, link) {
		struct wlr_xdg_toplevel *xdg = toplevel->xdg_toplevel;
		struct wlr_box *geo = &xdg->base->geometry;
		if (is_dialog(xdg)) {
			int x = (server->width - geo->width) / 2, y = (server->height - geo->height) / 2;
			wlr_scene_node_set_position(&toplevel->scene_tree->node,
				(x > 0 ? x : 0) - geo->x, (y > 0 ? y : 0) - geo->y);
		} else {
			wlr_xdg_toplevel_set_size(xdg, server->width, server->height);
		}
	}
}

static void set_rotation(struct rw_server *server, int rotation) {
	server->fb.rotation = rotation;
	enum wl_output_transform transform = transform_for(rotation);
	if (transform == server->transform) {
		return;
	}
	server->transform = transform;
	set_layout_size(server);
	wlr_log(WLR_INFO, "Rotation %d: %dx%d", rotation, server->width, server->height);
	if (server->output != NULL) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_transform(&state, transform);
		wlr_output_commit_state(server->output, &state);
		wlr_output_state_finish(&state);
	}
	arrange(server);
}

// The default scale: 2, except on narrow screens (the Paper Pro Move's is 954
// pixels), where 1.75 leaves apps like Firefox the ~500 pixels they need
static float default_scale(const struct qtfb *fb) {
	int narrow = fb->width < fb->height ? fb->width : fb->height;
	return narrow < 1200 ? 1.75f : 2.0f;
}

// Settings changed while running: they apply to what is on screen

static void set_scale(struct rw_server *server, float scale) {
	if (scale == server->scale) {
		return;
	}
	server->scale = scale;
	set_layout_size(server);
	wlr_log(WLR_INFO, "Scale %.3g: %dx%d", scale, server->width, server->height);
	if (server->output != NULL) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_scale(&state, scale);
		wlr_output_commit_state(server->output, &state);
		wlr_output_state_finish(&state);
	}
	arrange(server);
}

static void set_refresh(struct rw_server *server, int mode) {
	if (mode == server->refresh_mode) {
		return;
	}
	// What auto still had to refresh, now: a fixed mode has no cleanup
	wl_event_source_timer_update(server->hold_timer, 0);
	wl_event_source_timer_update(server->cleanup_timer, 0);
	hold_expired(server);
	cleanup_refresh(server);
	server->refresh_mode = mode;
	qtfb_set_refresh_mode(&server->fb, mode >= 0 ? mode : QTFB_REFRESH_UI);
}

static int handle_settings(int fd, uint32_t mask, void *data) {
	struct rw_server *server = data;
	if (!settings_changed(fd)) {
		return 0;
	}
	char layout[sizeof(server->settings.layout)];
	memcpy(layout, server->settings.layout, sizeof(layout));
	settings_read(&server->settings);
	if (!server->fixed_refresh) {
		set_refresh(server, server->settings.refresh_mode);
	}
	if (!server->fixed_scale) {
		set_scale(server, server->settings.scale > 0 ? server->settings.scale
			: default_scale(&server->fb));
	}
	if (strcmp(layout, server->settings.layout) != 0) {
		input_update_layout(server);
	}
	return 0;
}

// Decorations: none, but apps that would draw their own (Qt's) are told
// the compositor does; AppLoad's title bar is the window's

struct rw_decoration {
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	struct wl_listener request_mode;
	struct wl_listener commit;
	struct wl_listener destroy;
};

static void decoration_set_mode(struct rw_decoration *d) {
	if (d->decoration->toplevel->base->initialized) {
		wlr_xdg_toplevel_decoration_v1_set_mode(d->decoration,
			WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	}
}

static void decoration_request_mode(struct wl_listener *listener, void *data) {
	struct rw_decoration *d = wl_container_of(listener, d, request_mode);
	decoration_set_mode(d);
}

static void decoration_commit(struct wl_listener *listener, void *data) {
	struct rw_decoration *d = wl_container_of(listener, d, commit);
	if (d->decoration->toplevel->base->initial_commit) {
		decoration_set_mode(d);
	}
}

static void decoration_destroy(struct wl_listener *listener, void *data) {
	struct rw_decoration *d = wl_container_of(listener, d, destroy);
	wl_list_remove(&d->request_mode.link);
	wl_list_remove(&d->commit.link);
	wl_list_remove(&d->destroy.link);
	free(d);
}

static void server_new_decoration(struct wl_listener *listener, void *data) {
	struct wlr_xdg_toplevel_decoration_v1 *decoration = data;
	struct rw_decoration *d = calloc(1, sizeof(*d));
	d->decoration = decoration;
	d->request_mode.notify = decoration_request_mode;
	wl_signal_add(&decoration->events.request_mode, &d->request_mode);
	d->commit.notify = decoration_commit;
	wl_signal_add(&decoration->toplevel->base->surface->events.commit, &d->commit);
	d->destroy.notify = decoration_destroy;
	wl_signal_add(&decoration->events.destroy, &d->destroy);
	decoration_set_mode(d);
}

// Copy and paste, within the app

static void request_set_selection(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, request_set_selection);
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(server->seat, event->source, event->serial);
}

static void request_set_primary_selection(struct wl_listener *listener, void *data) {
	struct rw_server *server =
		wl_container_of(listener, server, request_set_primary_selection);
	struct wlr_seat_request_set_primary_selection_event *event = data;
	wlr_seat_set_primary_selection(server->seat, event->source, event->serial);
}

// Closing, when AppLoad closes the window (SIGTERM, and its socket hangs
// up): the windows are asked to close, as a window manager's close button
// does, so the app can save its state (Firefox its session). If it's still
// there after a while, it gets SIGTERM, then SIGKILL.

#define CLOSE_GRACE_MS 5000 // for the app to close its windows and exit
#define CLOSE_TERM_MS 3000 // then after SIGTERM

static int close_step(void *data) {
	struct rw_server *server = data;
	if (server->child <= 0) {
		wl_display_terminate(server->display);
		return 0;
	}
	if (server->close_stage == 0) {
		wlr_log(WLR_INFO, "The app is still running: stopping it");
		kill(-server->child, SIGTERM);
		server->close_stage = 1;
		wl_event_source_timer_update(server->close_timer, CLOSE_TERM_MS);
	} else {
		wlr_log(WLR_INFO, "The app didn't stop: killing it");
		kill(-server->child, SIGKILL);
		wl_display_terminate(server->display);
	}
	return 0;
}

static void begin_close(struct rw_server *server) {
	if (server->closing) {
		return;
	}
	server->closing = true;
	struct rw_toplevel *toplevel;
	int windows = 0;
	wl_list_for_each(toplevel, &server->toplevels, link) {
		wlr_xdg_toplevel_send_close(toplevel->xdg_toplevel);
		windows++;
	}
	if (server->child <= 0 && windows == 0) {
		wl_display_terminate(server->display);
		return;
	}
	if (windows == 0) {
		// Nothing to close: straight to SIGTERM
		close_step(server);
		return;
	}
	wlr_log(WLR_INFO, "Asking %d window%s to close", windows, windows > 1 ? "s" : "");
	// In a session (no app of its own), it ends when the clients are gone,
	// or at the latest here
	wl_event_source_timer_update(server->close_timer, CLOSE_GRACE_MS);
}

// AppLoad: input, and its window closing

static int handle_qtfb(int fd, uint32_t mask, void *data) {
	struct rw_server *server = data;
	if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) {
		wlr_log(WLR_INFO, "AppLoad closed the window");
		// Nothing more comes from it, and nothing more goes to it
		wl_event_source_remove(server->qtfb_source);
		server->qtfb_source = NULL;
		server->fb.gone = true;
		begin_close(server);
		return 0;
	}
	struct qtfb_server_message msg;
	while (qtfb_read(&server->fb, &msg)) {
		switch (msg.type) {
		case QTFB_MESSAGE_USERINPUT:
			input_handle_qtfb(server, &msg.input);
			break;
		case QTFB_MESSAGE_DEVICE_STATE_INIT:
		case QTFB_MESSAGE_DEVICE_STATE_CHANGED:
			if (msg.device_state.reason == QTFB_STATE_REASON_ROTATION) {
				set_rotation(server, msg.device_state.rotation.rotation);
			}
			break;
		default:
			break;
		}
	}
	return 0;
}

// A session (-L): it ends once the last client is gone, after a moment,
// should another follow (an app restarting, a script's next one)

#define IDLE_EXIT_MS 1500
#define FIRST_CLIENT_MS 10000 // the client that started it, at the latest

struct rw_client {
	struct rw_server *server;
	struct wl_listener destroy;
};

static int handle_idle(void *data) {
	struct rw_server *server = data;
	if (server->clients == 0) {
		wlr_log(WLR_INFO, "No client left");
		wl_display_terminate(server->display);
	}
	return 0;
}

static void client_destroy(struct wl_listener *listener, void *data) {
	struct rw_client *client = wl_container_of(listener, client, destroy);
	struct rw_server *server = client->server;
	wl_list_remove(&client->destroy.link);
	free(client);
	if (--server->clients == 0 && server->session) {
		wl_event_source_timer_update(server->idle_timer, IDLE_EXIT_MS);
	}
}

static void client_created(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, client_created);
	struct wl_client *wl_client = data;
	struct rw_client *client = calloc(1, sizeof(*client));
	client->server = server;
	client->destroy.notify = client_destroy;
	wl_client_add_destroy_listener(wl_client, &client->destroy);
	server->clients++;
	if (server->session) {
		wl_event_source_timer_update(server->idle_timer, 0);
	}
}

// The app: started once the compositor is up; its end is the compositor's

static int handle_sigchld(int signal, void *data) {
	struct rw_server *server = data;
	int status;
	pid_t pid;
	while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
		if (pid == server->child) {
			server->exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
			wlr_log(WLR_INFO, "The app exited (%d)", server->exit_code);
			server->child = 0;
			wl_display_terminate(server->display);
		}
	}
	return 0;
}

static int handle_sigterm(int signal, void *data) {
	struct rw_server *server = data;
	if (server->closing) {
		// Asked again: now
		wl_display_terminate(server->display);
		return 0;
	}
	begin_close(server);
	return 0;
}

static void set_default_env(const char *name, const char *value) {
	if (getenv(name) == NULL) {
		setenv(name, value, 0);
	}
}

// The keyboard layouts shipped next to the compositor (share/X11/xkb, in
// its release archive), for its own keyboards and its apps' toolkits: the
// system has none
static void use_bundled_xkb(void) {
	char exe[4096];
	ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (n <= 0) {
		return;
	}
	exe[n] = '\0';
	char *slash = strrchr(exe, '/');
	if (slash == NULL) {
		return;
	}
	*slash = '\0';
	char xkb[4200];
	snprintf(xkb, sizeof(xkb), "%s/../share/X11/xkb", exe);
	if (access(xkb, R_OK) == 0) {
		set_default_env("XKB_CONFIG_ROOT", xkb);
	}
}

static void unset_if(const char *name, const char *value) {
	const char *current = getenv(name);
	if (current != NULL && strcmp(current, value) == 0) {
		unsetenv(name);
	}
}

// AppLoad passes xochitl's environment on: its Qt settings (its own
// platform and input method, which the app's Qt doesn't have) and
// systemd's for xochitl. Values set otherwise (the app's AppLoad entry)
// stay.
static void clean_xochitl_env(void) {
	unset_if("QT_QPA_PLATFORM", "epaper");
	unset_if("QT_IM_MODULES", "xochitl");
	unset_if("QT_IM_MODULE", "xochitl");
	unset_if("QT_QPA_FONTDIR", "/usr/share/fonts/ttf/");
	unset_if("QT_QPA_EVDEV_TOUCHSCREEN_PARAMETERS", "");
	const char *systemd[] = { "NOTIFY_SOCKET", "WATCHDOG_PID", "WATCHDOG_USEC",
		"INVOCATION_ID", "SYSTEMD_EXEC_PID", "XOVI_ROOT" };
	for (size_t i = 0; i < sizeof(systemd) / sizeof(systemd[0]); i++) {
		unsetenv(systemd[i]);
	}
}

static pid_t spawn(char **argv) {
	pid_t pid = fork();
	if (pid == 0) {
		sigset_t set;
		sigemptyset(&set);
		sigprocmask(SIG_SETMASK, &set, NULL);
		setsid();
		execvp(argv[0], argv);
		fprintf(stderr, "remarkable-wayland-appload: can't run %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	return pid;
}

// Clients need a runtime directory, which AppLoad's environment may lack
static void ensure_runtime_dir(void) {
	const char *dir = getenv("XDG_RUNTIME_DIR");
	struct stat st;
	if (dir != NULL && stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) {
		return;
	}
	if (stat("/run/user/0", &st) == 0 && S_ISDIR(st.st_mode) && getuid() == 0) {
		setenv("XDG_RUNTIME_DIR", "/run/user/0", 1);
		return;
	}
	char path[256];
	snprintf(path, sizeof(path), "/tmp/remarkable-wayland-appload-%d", getuid());
	mkdir(path, 0700);
	setenv("XDG_RUNTIME_DIR", path, 1);
}

static void usage(const char *argv0) {
	fprintf(stderr,
		"Usage: %s [-s scale] [-r refresh] [-v] [--] app [args...]\n"
		"       %s [-s scale] [-r refresh] [-v] -L fd\n"
		"  A Wayland compositor in an AppLoad window, for the app given, which\n"
		"  it starts and exits with; or, with -L, for the clients of the\n"
		"  listening socket given (a terminal's), until none is left.\n"
		"  -s: the output's scale, 1 to 4, fractional too (default 2,\n"
		"      or 1.75 on a narrow screen like the Paper Pro Move's)\n"
		"  -r: the refresh mode: auto (default), ui, content, fast, animate, ufast\n"
		"  -L: the socket, an open file descriptor; the keyboards are grabbed\n"
		"  -v: verbose\n"
		"  Without -s or -r, the scale or the refresh mode is the one in\n"
		"  ~/.config/remarkable-wayland-appload/settings.ini, if it's set there.\n",
		argv0, argv0);
}

int main(int argc, char *argv[]) {
	struct rw_server server = { .scale = 0, .inotify_fd = -1, .settings_fd = -1 };
	bool verbose = false;
	int c;
	int listen_fd = -1;
	while ((c = getopt(argc, argv, "+s:r:L:vh")) != -1) {
		switch (c) {
		case 'L':
			listen_fd = atoi(optarg);
			server.session = true;
			server.grab_keyboards = true;
			break;
		case 'r':
			if (!parse_refresh(optarg, &server.refresh_mode)) {
				usage(argv[0]);
				return 1;
			}
			server.fixed_refresh = true;
			break;
		case 's':
			if (!parse_scale(optarg, &server.scale)) {
				usage(argv[0]);
				return 1;
			}
			server.fixed_scale = true;
			break;
		case 'v':
			verbose = true;
			break;
		default:
			usage(argv[0]);
			return c == 'h' ? 0 : 1;
		}
	}
	if (optind >= argc && !server.session) {
		usage(argv[0]);
		return 1;
	}
	wlr_log_init(verbose ? WLR_DEBUG : WLR_INFO, NULL);
	use_bundled_xkb();

	if (!qtfb_open(&server.fb)) {
		return 1;
	}
	settings_read(&server.settings);
	if (!server.fixed_scale) {
		server.scale = server.settings.scale > 0 ? server.settings.scale
			: default_scale(&server.fb);
	}
	if (!server.fixed_refresh) {
		server.refresh_mode = server.settings.refresh_mode;
	}
	server.transform = transform_for(server.fb.rotation);
	set_layout_size(&server);
	pixman_region32_init(&server.fast_area);
	pixman_region32_init(&server.held_area);
	if (server.refresh_mode >= 0) {
		qtfb_set_refresh_mode(&server.fb, server.refresh_mode);
	}

	ensure_runtime_dir();
	server.display = wl_display_create();
	server.loop = wl_display_get_event_loop(server.display);

	server.backend = wlr_headless_backend_create(server.loop);
	server.renderer = wlr_pixman_renderer_create();
	if (server.backend == NULL || server.renderer == NULL) {
		wlr_log(WLR_ERROR, "Can't create the backend or the renderer");
		return 1;
	}
	wlr_renderer_init_wl_display(server.renderer, server.display);
	server.allocator = wlr_allocator_autocreate(server.backend, server.renderer);
	if (server.allocator == NULL) {
		wlr_log(WLR_ERROR, "Can't create an allocator");
		return 1;
	}

	wlr_compositor_create(server.display, 6, server.renderer);
	wlr_subcompositor_create(server.display);
	wlr_data_device_manager_create(server.display);
	wlr_primary_selection_v1_device_manager_create(server.display);
	wlr_viewporter_create(server.display);
	// Apps that support it draw at a fractional scale (-s 1.75) themselves,
	// sharp, instead of being scaled down from the next integer
	wlr_fractional_scale_manager_v1_create(server.display, 1);
	wlr_single_pixel_buffer_manager_v1_create(server.display);

	server.output_layout = wlr_output_layout_create(server.display);
	wlr_xdg_output_manager_v1_create(server.display, server.output_layout);
	server.scene = wlr_scene_create();
	server.scene_layout = wlr_scene_attach_output_layout(server.scene, server.output_layout);
	// White behind everything
	const float white[4] = { 1, 1, 1, 1 };
	server.background = wlr_scene_rect_create(&server.scene->tree,
		server.width, server.height, white);

	server.new_output.notify = server_new_output;
	wl_signal_add(&server.backend->events.new_output, &server.new_output);
	wlr_headless_add_output(server.backend, server.fb.width, server.fb.height);

	wl_list_init(&server.toplevels);
	server.xdg_shell = wlr_xdg_shell_create(server.display, 6);
	server.new_xdg_toplevel.notify = server_new_xdg_toplevel;
	wl_signal_add(&server.xdg_shell->events.new_toplevel, &server.new_xdg_toplevel);
	server.new_xdg_popup.notify = server_new_xdg_popup;
	wl_signal_add(&server.xdg_shell->events.new_popup, &server.new_xdg_popup);

	struct wlr_xdg_decoration_manager_v1 *decorations =
		wlr_xdg_decoration_manager_v1_create(server.display);
	server.new_decoration.notify = server_new_decoration;
	wl_signal_add(&decorations->events.new_toplevel_decoration, &server.new_decoration);

	server.seat = wlr_seat_create(server.display, "seat0");
	server.request_set_selection.notify = request_set_selection;
	wl_signal_add(&server.seat->events.request_set_selection, &server.request_set_selection);
	server.request_set_primary_selection.notify = request_set_primary_selection;
	wl_signal_add(&server.seat->events.request_set_primary_selection,
		&server.request_set_primary_selection);
	input_init(&server);

	server.client_created.notify = client_created;
	wl_display_add_client_created_listener(server.display, &server.client_created);
	const char *socket = NULL;
	if (server.session) {
		if (wl_display_add_socket_fd(server.display, listen_fd) != 0) {
			wlr_log(WLR_ERROR, "Can't listen on file descriptor %d", listen_fd);
			return 1;
		}
		socket = getenv("WAYLAND_DISPLAY");
	} else {
		socket = wl_display_add_socket_auto(server.display);
		if (socket == NULL) {
			wlr_log(WLR_ERROR, "Can't create the Wayland socket");
			return 1;
		}
	}
	if (!wlr_backend_start(server.backend)) {
		wlr_log(WLR_ERROR, "Can't start the backend");
		return 1;
	}

	server.cleanup_timer = wl_event_loop_add_timer(server.loop, cleanup_refresh, &server);
	server.hold_timer = wl_event_loop_add_timer(server.loop, hold_expired, &server);
	server.close_timer = wl_event_loop_add_timer(server.loop, close_step, &server);
	server.qtfb_source = wl_event_loop_add_fd(server.loop, server.fb.fd,
		WL_EVENT_READABLE, handle_qtfb, &server);
	server.settings_fd = settings_watch();
	if (server.settings_fd >= 0) {
		server.settings_source = wl_event_loop_add_fd(server.loop, server.settings_fd,
			WL_EVENT_READABLE, handle_settings, &server);
	}
	struct wl_event_source *sigchld = wl_event_loop_add_signal(server.loop, SIGCHLD,
		handle_sigchld, &server);
	struct wl_event_source *sigterm = wl_event_loop_add_signal(server.loop, SIGTERM,
		handle_sigterm, &server);
	struct wl_event_source *sigint = wl_event_loop_add_signal(server.loop, SIGINT,
		handle_sigterm, &server);

	// The app's environment: Wayland, and toolkits drawing without OpenGL
	server.idle_timer = wl_event_loop_add_timer(server.loop, handle_idle, &server);
	if (server.session) {
		wl_event_source_timer_update(server.idle_timer, FIRST_CLIENT_MS);
	}

	clean_xochitl_env();
	if (socket != NULL) {
		setenv("WAYLAND_DISPLAY", socket, 1);
	}
	unsetenv("DISPLAY");
	set_default_env("GDK_BACKEND", "wayland");
	set_default_env("GSK_RENDERER", "cairo");
	set_default_env("QT_QPA_PLATFORM", "wayland");
	set_default_env("SDL_VIDEODRIVER", "wayland");
	set_default_env("MOZ_ENABLE_WAYLAND", "1");
	set_default_env("LIBGL_ALWAYS_SOFTWARE", "1");
	if (optind < argc) {
		server.child = spawn(argv + optind);
	}
	wlr_log(WLR_INFO, "remarkable-wayland-appload on %s (%dx%d at scale %.3g, rotation %d): %s",
		socket ? socket : "?", server.width, server.height, server.scale,
		server.fb.rotation, optind < argc ? argv[optind] : "the socket's clients");

	wl_display_run(server.display);

	if (server.child > 0) {
		kill(-server.child, SIGTERM);
	}
	if (server.qtfb_source != NULL) {
		wl_event_source_remove(server.qtfb_source);
	}
	if (server.settings_source != NULL) {
		wl_event_source_remove(server.settings_source);
		close(server.settings_fd);
	}
	wl_event_source_remove(server.close_timer);
	wl_event_source_remove(server.cleanup_timer);
	wl_event_source_remove(server.hold_timer);
	wl_event_source_remove(server.idle_timer);
	wl_event_source_remove(sigchld);
	wl_event_source_remove(sigterm);
	wl_event_source_remove(sigint);
	server.session = false; // no idle timer for the clients destroyed now
	wl_display_destroy_clients(server.display);
	wl_list_remove(&server.client_created.link);
	// wlroots wants every listener gone before it destroys what they listen to
	wl_list_remove(&server.new_output.link);
	if (server.output != NULL) {
		wl_list_remove(&server.output_frame.link);
	}
	wl_list_remove(&server.new_xdg_toplevel.link);
	wl_list_remove(&server.new_xdg_popup.link);
	wl_list_remove(&server.new_decoration.link);
	wl_list_remove(&server.request_set_selection.link);
	wl_list_remove(&server.request_set_primary_selection.link);
	input_finish(&server);
	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_allocator_destroy(server.allocator);
	wlr_renderer_destroy(server.renderer);
	wlr_backend_destroy(server.backend);
	wl_display_destroy(server.display);
	qtfb_close(&server.fb);
	pixman_region32_fini(&server.fast_area);
	pixman_region32_fini(&server.held_area);
	return server.exit_code;
}
