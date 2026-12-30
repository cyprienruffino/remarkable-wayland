// remarkable-wayland: a Wayland compositor inside an AppLoad window.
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
#include <wlr/types/wlr_viewporter.h>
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

	if (u.overflow) {
		qtfb_update(&server->fb, u.all.x, u.all.y, u.all.width, u.all.height);
	} else {
		for (int i = 0; i < u.count; i++) {
			qtfb_update(&server->fb, u.boxes[i].x, u.boxes[i].y,
				u.boxes[i].width, u.boxes[i].height);
		}
	}
}

static void output_frame(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, output_frame);
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	if (wlr_scene_output_build_state(server->scene_output, &state, NULL)) {
		if (state.committed & WLR_OUTPUT_STATE_BUFFER) {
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

// AppLoad: input, and its window closing

static int handle_qtfb(int fd, uint32_t mask, void *data) {
	struct rw_server *server = data;
	if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) {
		wlr_log(WLR_INFO, "AppLoad closed the window");
		wl_display_terminate(server->display);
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
				server->fb.rotation = msg.device_state.rotation.rotation;
				wlr_log(WLR_INFO, "AppLoad rotation: %d (not followed yet)",
					server->fb.rotation);
			}
			break;
		default:
			break;
		}
	}
	return 0;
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
	wl_display_terminate(server->display);
	return 0;
}

static void set_default_env(const char *name, const char *value) {
	if (getenv(name) == NULL) {
		setenv(name, value, 0);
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
		fprintf(stderr, "remarkable-wayland: can't run %s: %s\n", argv[0], strerror(errno));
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
	snprintf(path, sizeof(path), "/tmp/remarkable-wayland-%d", getuid());
	mkdir(path, 0700);
	setenv("XDG_RUNTIME_DIR", path, 1);
}

static void usage(const char *argv0) {
	fprintf(stderr,
		"Usage: %s [-s scale] [-v] [--] app [args...]\n"
		"  A Wayland compositor in an AppLoad window, for the app given, which\n"
		"  it starts and exits with. -s: the output's scale (default 2).\n", argv0);
}

int main(int argc, char *argv[]) {
	struct rw_server server = { .scale = 2, .inotify_fd = -1 };
	bool verbose = false;
	int c;
	while ((c = getopt(argc, argv, "+s:vh")) != -1) {
		switch (c) {
		case 's':
			server.scale = strtof(optarg, NULL);
			if (server.scale < 1 || server.scale > 4) {
				usage(argv[0]);
				return 1;
			}
			break;
		case 'v':
			verbose = true;
			break;
		default:
			usage(argv[0]);
			return c == 'h' ? 0 : 1;
		}
	}
	if (optind >= argc) {
		usage(argv[0]);
		return 1;
	}
	wlr_log_init(verbose ? WLR_DEBUG : WLR_INFO, NULL);

	if (!qtfb_open(&server.fb)) {
		return 1;
	}
	server.width = (int)(server.fb.width / server.scale);
	server.height = (int)(server.fb.height / server.scale);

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

	server.seat = wlr_seat_create(server.display, "seat0");
	server.request_set_selection.notify = request_set_selection;
	wl_signal_add(&server.seat->events.request_set_selection, &server.request_set_selection);
	server.request_set_primary_selection.notify = request_set_primary_selection;
	wl_signal_add(&server.seat->events.request_set_primary_selection,
		&server.request_set_primary_selection);
	input_init(&server);

	const char *socket = wl_display_add_socket_auto(server.display);
	if (socket == NULL) {
		wlr_log(WLR_ERROR, "Can't create the Wayland socket");
		return 1;
	}
	if (!wlr_backend_start(server.backend)) {
		wlr_log(WLR_ERROR, "Can't start the backend");
		return 1;
	}

	struct wl_event_source *qtfb_source = wl_event_loop_add_fd(server.loop, server.fb.fd,
		WL_EVENT_READABLE, handle_qtfb, &server);
	struct wl_event_source *sigchld = wl_event_loop_add_signal(server.loop, SIGCHLD,
		handle_sigchld, &server);
	struct wl_event_source *sigterm = wl_event_loop_add_signal(server.loop, SIGTERM,
		handle_sigterm, &server);
	struct wl_event_source *sigint = wl_event_loop_add_signal(server.loop, SIGINT,
		handle_sigterm, &server);

	// The app's environment: Wayland, and toolkits drawing without OpenGL
	setenv("WAYLAND_DISPLAY", socket, 1);
	unsetenv("DISPLAY");
	set_default_env("GDK_BACKEND", "wayland");
	set_default_env("GSK_RENDERER", "cairo");
	set_default_env("QT_QPA_PLATFORM", "wayland");
	set_default_env("SDL_VIDEODRIVER", "wayland");
	set_default_env("MOZ_ENABLE_WAYLAND", "1");
	set_default_env("LIBGL_ALWAYS_SOFTWARE", "1");
	server.child = spawn(argv + optind);
	wlr_log(WLR_INFO, "remarkable-wayland on %s (%dx%d at scale %.2g): %s", socket,
		server.width, server.height, server.scale, argv[optind]);

	wl_display_run(server.display);

	if (server.child > 0) {
		kill(-server.child, SIGTERM);
	}
	wl_event_source_remove(qtfb_source);
	wl_event_source_remove(sigchld);
	wl_event_source_remove(sigterm);
	wl_event_source_remove(sigint);
	wl_display_destroy_clients(server.display);
	// wlroots wants every listener gone before it destroys what they listen to
	wl_list_remove(&server.new_output.link);
	if (server.output != NULL) {
		wl_list_remove(&server.output_frame.link);
	}
	wl_list_remove(&server.new_xdg_toplevel.link);
	wl_list_remove(&server.new_xdg_popup.link);
	wl_list_remove(&server.request_set_selection.link);
	wl_list_remove(&server.request_set_primary_selection.link);
	input_finish(&server);
	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_allocator_destroy(server.allocator);
	wlr_renderer_destroy(server.renderer);
	wlr_backend_destroy(server.backend);
	wl_display_destroy(server.display);
	qtfb_close(&server.fb);
	return server.exit_code;
}
