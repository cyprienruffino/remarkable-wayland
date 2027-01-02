// Input: touch, the pen and the on-screen keyboard from AppLoad; keyboards
// (the Type Folio) from evdev, as AppLoad doesn't pass the folio's keys on.
//
// Touch is Wayland touch. The pen is a mouse: its tip is the left button,
// so dragging it selects text. AppLoad sends the pen only while it touches
// the screen, so there is no hover.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

#include "server.h"

struct rw_keyboard_device {
	struct wl_list link;
	struct rw_server *server;
	char path[300];
	int fd;
	bool iso; // an ISO folio (any language but US): two keys sit elsewhere
	struct wl_event_source *source;
};

static uint32_t now_msec(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

struct wlr_surface *surface_at(struct rw_server *server, double lx, double ly,
		double *sx, double *sy) {
	struct wlr_scene_node *node = wlr_scene_node_at(&server->scene->tree.node, lx, ly, sx, sy);
	if (node == NULL || node->type != WLR_SCENE_NODE_BUFFER) {
		return NULL;
	}
	struct wlr_scene_surface *scene_surface =
		wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
	return scene_surface ? scene_surface->surface : NULL;
}

void focus_surface(struct rw_server *server, struct wlr_surface *surface) {
	if (surface == NULL || !server->keyboard_ready) {
		return;
	}
	struct wlr_keyboard *kb = server->active_keyboard;
	wlr_seat_set_keyboard(server->seat, kb);
	wlr_seat_keyboard_notify_enter(server->seat, surface, kb->keycodes,
		kb->num_keycodes, &kb->modifiers);
}

// Touch and pen

static struct rw_touch_point *touch_point(struct rw_server *server, int id, bool add) {
	for (int i = 0; i < MAX_TOUCH_POINTS; i++) {
		if (server->touch[i].id == id) {
			return &server->touch[i];
		}
	}
	if (!add) {
		return NULL;
	}
	for (int i = 0; i < MAX_TOUCH_POINTS; i++) {
		if (server->touch[i].id == -1) {
			server->touch[i].id = id;
			return &server->touch[i];
		}
	}
	return NULL;
}

static void handle_touch(struct rw_server *server, const struct qtfb_input_contents *in,
		double lx, double ly) {
	uint32_t time = now_msec();
	if (in->input_type == QTFB_INPUT_TOUCH_PRESS) {
		double sx, sy;
		struct wlr_surface *surface = surface_at(server, lx, ly, &sx, &sy);
		if (surface == NULL) {
			return;
		}
		struct rw_touch_point *point = touch_point(server, in->dev_id, true);
		if (point == NULL) {
			return;
		}
		point->off_x = lx - sx;
		point->off_y = ly - sy;
		wlr_seat_touch_notify_down(server->seat, surface, time, in->dev_id, sx, sy);
	} else {
		struct rw_touch_point *point = touch_point(server, in->dev_id, false);
		if (point == NULL) {
			return;
		}
		if (in->input_type == QTFB_INPUT_TOUCH_UPDATE) {
			wlr_seat_touch_notify_motion(server->seat, time, in->dev_id,
				lx - point->off_x, ly - point->off_y);
		} else {
			wlr_seat_touch_notify_up(server->seat, time, in->dev_id);
			point->id = -1;
		}
	}
	wlr_seat_touch_notify_frame(server->seat);
}

static void handle_pen(struct rw_server *server, const struct qtfb_input_contents *in,
		double lx, double ly) {
	uint32_t time = now_msec();
	struct wlr_seat *seat = server->seat;
	if (in->input_type == QTFB_INPUT_PEN_PRESS || !server->pen_down) {
		// Over whatever is under the pen
		double sx, sy;
		struct wlr_surface *surface = surface_at(server, lx, ly, &sx, &sy);
		if (surface == NULL) {
			wlr_seat_pointer_clear_focus(seat);
			wlr_seat_pointer_notify_frame(seat);
			return;
		}
		wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
		wlr_seat_pointer_notify_motion(seat, time, sx, sy);
		if (in->input_type == QTFB_INPUT_PEN_PRESS) {
			server->pen_down = true;
			server->pen_off_x = lx - sx;
			server->pen_off_y = ly - sy;
			wlr_seat_pointer_notify_button(seat, time, BTN_LEFT,
				WL_POINTER_BUTTON_STATE_PRESSED);
			// A window tapped gets the keyboard
			struct wlr_xdg_surface *xdg = wlr_xdg_surface_try_from_wlr_surface(surface);
			if (xdg != NULL && xdg->role == WLR_XDG_SURFACE_ROLE_TOPLEVEL) {
				focus_surface(server, surface);
			}
		}
	} else {
		// While the tip is down, the surface it went down on keeps the pointer
		wlr_seat_pointer_notify_motion(seat, time,
			lx - server->pen_off_x, ly - server->pen_off_y);
		if (in->input_type == QTFB_INPUT_PEN_RELEASE) {
			server->pen_down = false;
			wlr_seat_pointer_notify_button(seat, time, BTN_LEFT,
				WL_POINTER_BUTTON_STATE_RELEASED);
			// No hover: the pointer leaves with the pen, or what it was over
			// would stay highlighted
			wlr_seat_pointer_notify_frame(seat);
			wlr_seat_pointer_clear_focus(seat);
		}
	}
	wlr_seat_pointer_notify_frame(seat);
}

// AppLoad's coordinates are the framebuffer's pixels; the layout's are
// turned with the screen
static void to_layout(struct rw_server *server, int x, int y, double *lx, double *ly) {
	int w = server->fb.width, h = server->fb.height;
	double tx = x, ty = y;
	switch (server->fb.rotation) {
	case QTFB_ROTATION_R90: // the screen's top is the framebuffer's left edge
		tx = h - y;
		ty = x;
		break;
	case QTFB_ROTATION_L90: // its right edge
		tx = y;
		ty = w - x;
		break;
	case QTFB_ROTATION_180:
		tx = w - x;
		ty = h - y;
		break;
	default:
		break;
	}
	*lx = tx / server->scale;
	*ly = ty / server->scale;
}

static void handle_vkb(struct rw_server *server, const struct qtfb_input_contents *in);

void input_handle_qtfb(struct rw_server *server, const struct qtfb_input_contents *in) {
	if (in->input_type == QTFB_INPUT_VKB_PRESS || in->input_type == QTFB_INPUT_VKB_RELEASE) {
		handle_vkb(server, in);
		return;
	}
	double lx, ly;
	to_layout(server, in->x, in->y, &lx, &ly);
	switch (in->input_type) {
	case QTFB_INPUT_TOUCH_PRESS:
	case QTFB_INPUT_TOUCH_UPDATE:
	case QTFB_INPUT_TOUCH_RELEASE:
		handle_touch(server, in, lx, ly);
		break;
	case QTFB_INPUT_PEN_PRESS:
	case QTFB_INPUT_PEN_UPDATE:
	case QTFB_INPUT_PEN_RELEASE:
		handle_pen(server, in, lx, ly);
		break;
	default:
		break;
	}
}

// Keyboards

// A keyboard always: AppLoad's on-screen one may show up any time
static void update_capabilities(struct rw_server *server) {
	wlr_seat_set_capabilities(server->seat, WL_SEAT_CAPABILITY_POINTER |
		WL_SEAT_CAPABILITY_TOUCH | WL_SEAT_CAPABILITY_KEYBOARD);
}

// The seat's keyboard becomes the one typed on: the focused window gets its
// keymap
static void use_keyboard(struct rw_server *server, struct wlr_keyboard *kb) {
	if (server->active_keyboard == kb) {
		return;
	}
	server->active_keyboard = kb;
	wlr_seat_set_keyboard(server->seat, kb);
}

// For the refresh modes: whether a key pressed types (a character, or deletes
// one). Shift and the like change nothing; shortcuts and other keys don't type
static void note_key(struct rw_server *server, struct wlr_keyboard *kb,
		const struct wlr_keyboard_key_event *event) {
	uint32_t c = event->keycode;
	if (event->state != WL_KEYBOARD_KEY_STATE_PRESSED || c == KEY_LEFTSHIFT ||
			c == KEY_RIGHTSHIFT || c == KEY_CAPSLOCK || c == KEY_RIGHTALT) {
		return;
	}
	bool shortcut = wlr_keyboard_get_modifiers(kb) &
		(WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO);
	bool types = (c >= KEY_1 && c <= KEY_BACKSPACE) || (c >= KEY_Q && c <= KEY_RIGHTBRACE) ||
		(c >= KEY_A && c <= KEY_GRAVE) || (c >= KEY_BACKSLASH && c <= KEY_SLASH) ||
		c == KEY_SPACE || c == KEY_102ND || c == KEY_DELETE;
	refresh_key_pressed(server, types && !shortcut);
}

static void keyboard_handle_key(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, keyboard_key);
	struct wlr_keyboard_key_event *event = data;
	use_keyboard(server, &server->keyboard);
	note_key(server, &server->keyboard, event);
	wlr_seat_keyboard_notify_key(server->seat, event->time_msec, event->keycode, event->state);
}

static void keyboard_handle_modifiers(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, keyboard_modifiers);
	use_keyboard(server, &server->keyboard);
	wlr_seat_keyboard_notify_modifiers(server->seat, &server->keyboard.modifiers);
}

static void vkb_handle_key(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, vkb_key);
	struct wlr_keyboard_key_event *event = data;
	use_keyboard(server, &server->vkb);
	note_key(server, &server->vkb, event);
	wlr_seat_keyboard_notify_key(server->seat, event->time_msec, event->keycode, event->state);
}

static void vkb_handle_modifiers(struct wl_listener *listener, void *data) {
	struct rw_server *server = wl_container_of(listener, server, vkb_modifiers);
	use_keyboard(server, &server->vkb);
	wlr_seat_keyboard_notify_modifiers(server->seat, &server->vkb.modifiers);
}

// AppLoad's on-screen keyboard sends Qt keys: the characters its keys show,
// in ASCII (letters in upper case), and Qt's codes for the others. They
// become a US keyboard's keys, with Shift pressed or released around them
// as the character needs.

struct vkb_key {
	uint16_t code;
	bool shift;
};

static struct vkb_key vkb_ascii(int c) {
	static const uint16_t letters[26] = {
		KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K,
		KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V,
		KEY_W, KEY_X, KEY_Y, KEY_Z,
	};
	static const uint16_t digits[10] = {
		KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
	};
	if (c >= 'A' && c <= 'Z') {
		return (struct vkb_key){ letters[c - 'A'], false }; // Shift as it is
	}
	if (c >= 'a' && c <= 'z') {
		return (struct vkb_key){ letters[c - 'a'], false };
	}
	if (c >= '0' && c <= '9') {
		return (struct vkb_key){ digits[c - '0'], false };
	}
	switch (c) {
	case ' ': return (struct vkb_key){ KEY_SPACE, false };
	case '!': return (struct vkb_key){ KEY_1, true };
	case '@': return (struct vkb_key){ KEY_2, true };
	case '#': return (struct vkb_key){ KEY_3, true };
	case '$': return (struct vkb_key){ KEY_4, true };
	case '%': return (struct vkb_key){ KEY_5, true };
	case '^': return (struct vkb_key){ KEY_6, true };
	case '&': return (struct vkb_key){ KEY_7, true };
	case '*': return (struct vkb_key){ KEY_8, true };
	case '(': return (struct vkb_key){ KEY_9, true };
	case ')': return (struct vkb_key){ KEY_0, true };
	case '-': return (struct vkb_key){ KEY_MINUS, false };
	case '_': return (struct vkb_key){ KEY_MINUS, true };
	case '=': return (struct vkb_key){ KEY_EQUAL, false };
	case '+': return (struct vkb_key){ KEY_EQUAL, true };
	case '[': return (struct vkb_key){ KEY_LEFTBRACE, false };
	case '{': return (struct vkb_key){ KEY_LEFTBRACE, true };
	case ']': return (struct vkb_key){ KEY_RIGHTBRACE, false };
	case '}': return (struct vkb_key){ KEY_RIGHTBRACE, true };
	case '\\': return (struct vkb_key){ KEY_BACKSLASH, false };
	case '|': return (struct vkb_key){ KEY_BACKSLASH, true };
	case ';': return (struct vkb_key){ KEY_SEMICOLON, false };
	case ':': return (struct vkb_key){ KEY_SEMICOLON, true };
	case '\'': return (struct vkb_key){ KEY_APOSTROPHE, false };
	case '"': return (struct vkb_key){ KEY_APOSTROPHE, true };
	case '`': return (struct vkb_key){ KEY_GRAVE, false };
	case '~': return (struct vkb_key){ KEY_GRAVE, true };
	case ',': return (struct vkb_key){ KEY_COMMA, false };
	case '<': return (struct vkb_key){ KEY_COMMA, true };
	case '.': return (struct vkb_key){ KEY_DOT, false };
	case '>': return (struct vkb_key){ KEY_DOT, true };
	case '/': return (struct vkb_key){ KEY_SLASH, false };
	case '?': return (struct vkb_key){ KEY_SLASH, true };
	default: return (struct vkb_key){ 0, false };
	}
}

// Qt's codes for the keys that aren't characters
static uint16_t vkb_special(int key) {
	switch (key) {
	case 0x01000000: return KEY_ESC;
	case 0x01000001: return KEY_TAB;
	case 0x01000003: return KEY_BACKSPACE;
	case 0x01000004: return KEY_ENTER; // Return
	case 0x01000005: return KEY_KPENTER;
	case 0x01000006: return KEY_INSERT;
	case 0x01000007: return KEY_DELETE;
	case 0x01000010: return KEY_HOME;
	case 0x01000011: return KEY_END;
	case 0x01000012: return KEY_LEFT;
	case 0x01000013: return KEY_UP;
	case 0x01000014: return KEY_RIGHT;
	case 0x01000015: return KEY_DOWN;
	case 0x01000016: return KEY_PAGEUP;
	case 0x01000017: return KEY_PAGEDOWN;
	case 0x01000020: return KEY_LEFTSHIFT;
	case 0x01000021: return KEY_LEFTCTRL;
	case 0x01000022: return KEY_LEFTMETA;
	case 0x01000023: return KEY_LEFTALT;
	default: return 0;
	}
}

static void vkb_send(struct rw_server *server, uint32_t code, bool pressed) {
	struct wlr_keyboard_key_event key = {
		.time_msec = now_msec(),
		.keycode = code,
		.update_state = true,
		.state = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
	};
	wlr_keyboard_notify_key(&server->vkb, &key);
}

static void handle_vkb(struct rw_server *server, const struct qtfb_input_contents *in) {
	bool pressed = in->input_type == QTFB_INPUT_VKB_PRESS;
	uint16_t special = vkb_special(in->x);
	if (special != 0) {
		if (special == KEY_LEFTSHIFT) {
			server->vkb_shift = pressed;
		}
		vkb_send(server, special, pressed);
		return;
	}
	struct vkb_key key = vkb_ascii(in->x & 0xff);
	if (key.code == 0) {
		wlr_log(WLR_DEBUG, "On-screen keyboard: no key for Qt key 0x%x", in->x);
		return;
	}
	if (!pressed) {
		vkb_send(server, key.code, false);
		return;
	}
	// Letters take Shift as it is; other characters as they need it
	bool letter = (in->x >= 'A' && in->x <= 'Z') || (in->x >= 'a' && in->x <= 'z');
	bool flip = !letter && key.shift != server->vkb_shift;
	if (flip) {
		vkb_send(server, KEY_LEFTSHIFT, key.shift);
	}
	vkb_send(server, key.code, true);
	if (flip) {
		vkb_send(server, KEY_LEFTSHIFT, server->vkb_shift);
	}
}

// xkeyboard-config names layouts by country, but for a few
static void layout_for_language(const char *language, char *layout, size_t size) {
	size_t i = 0;
	for (; language[i] != '\0' && language[i] != '\n' && i + 1 < size; i++) {
		layout[i] = (char)(language[i] >= 'A' && language[i] <= 'Z'
			? language[i] - 'A' + 'a' : language[i]);
	}
	layout[i] = '\0';
	if (strcmp(layout, "uk") == 0 || strcmp(layout, "en") == 0) {
		snprintf(layout, size, "gb");
	} else if (layout[0] == '\0') {
		snprintf(layout, size, "us");
	}
}

// The language a folio reports, in sysfs; empty for other keyboards
static void keyboard_language(const char *path, char *language, size_t size) {
	language[0] = '\0';
	const char *name = strrchr(path, '/');
	char sys[400];
	snprintf(sys, sizeof(sys), "/sys/class/input/%s/device/device/language",
		name ? name + 1 : path);
	FILE *f = fopen(sys, "r");
	if (f != NULL) {
		if (fgets(language, (int)size, f) == NULL) {
			language[0] = '\0';
		}
		fclose(f);
	}
	language[strcspn(language, "\n")] = '\0';
}

static void set_keymap(struct rw_server *server) {
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_rule_names names = { .layout = getenv("XKB_DEFAULT_LAYOUT") };
	if (names.layout == NULL || names.layout[0] == '\0') {
		names.layout = server->settings.layout[0] != '\0' ? server->settings.layout
			: server->reported_layout;
	}
	struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, &names,
		XKB_KEYMAP_COMPILE_NO_FLAGS);
	if (keymap == NULL) {
		wlr_log(WLR_ERROR, "No keymap for layout %s: using us", names.layout);
		names.layout = "us";
		keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
	}
	if (keymap != NULL) {
		wlr_keyboard_set_keymap(&server->keyboard, keymap);
		xkb_keymap_unref(keymap);
		wlr_log(WLR_INFO, "Keyboard layout: %s", names.layout);
	}
	xkb_context_unref(context);
}

void input_update_layout(struct rw_server *server) {
	set_keymap(server);
}

static void remove_keyboard(struct rw_keyboard_device *dev) {
	struct rw_server *server = dev->server;
	wlr_log(WLR_INFO, "Keyboard gone: %s", dev->path);
	wl_event_source_remove(dev->source);
	close(dev->fd);
	wl_list_remove(&dev->link);
	free(dev);
	update_capabilities(server);
}

static int handle_keyboard_fd(int fd, uint32_t mask, void *data) {
	struct rw_keyboard_device *dev = data;
	struct rw_server *server = dev->server;
	struct input_event events[32];
	for (;;) {
		ssize_t n = read(fd, events, sizeof(events));
		if (n < 0) {
			if (errno == EAGAIN) {
				break;
			}
			remove_keyboard(dev); // unplugged (ENODEV)
			return 0;
		}
		if (n == 0) {
			break;
		}
		for (size_t i = 0; i < (size_t)n / sizeof(events[0]); i++) {
			const struct input_event *ev = &events[i];
			// Repeats are the clients' own business
			if (ev->type != EV_KEY || ev->value == 2) {
				continue;
			}
			uint32_t code = ev->code;
			if (dev->iso) {
				// The ISO folios have no key left of 1 (Esc is there): they
				// send its code for the key left of Enter, whose own code goes
				// to the key right of left Shift
				if (code == KEY_GRAVE) {
					code = KEY_BACKSLASH;
				} else if (code == KEY_BACKSLASH) {
					code = KEY_102ND;
				}
			}
			struct wlr_keyboard_key_event key = {
				.time_msec = now_msec(),
				.keycode = code,
				.update_state = true,
				.state = ev->value ? WL_KEYBOARD_KEY_STATE_PRESSED
					: WL_KEYBOARD_KEY_STATE_RELEASED,
			};
			wlr_keyboard_notify_key(&server->keyboard, &key);
		}
	}
	if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) {
		remove_keyboard(dev);
	}
	return 0;
}

static bool has_bit(const unsigned long *bits, int bit) {
	return (bits[bit / (8 * sizeof(long))] >> (bit % (8 * sizeof(long)))) & 1;
}

// A device with letter keys and no axes: a keyboard, not the pen, the
// touchscreen or the power button
static void try_add_keyboard(struct rw_server *server, const char *path) {
	struct rw_keyboard_device *existing;
	wl_list_for_each(existing, &server->keyboard_devices, link) {
		if (strcmp(existing->path, path) == 0) {
			return;
		}
	}
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		return;
	}
	unsigned long evbits[1] = {0};
	unsigned long keybits[KEY_MAX / (8 * sizeof(long)) + 1] = {0};
	if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) < 0 ||
			!has_bit(evbits, EV_KEY) || has_bit(evbits, EV_ABS) ||
			ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0 ||
			!has_bit(keybits, KEY_A) || !has_bit(keybits, KEY_Z)) {
		close(fd);
		return;
	}
	// Started from a terminal: its keys are the app's alone
	if (server->grab_keyboards && ioctl(fd, EVIOCGRAB, 1) < 0) {
		wlr_log_errno(WLR_ERROR, "Can't grab %s", path);
	}
	struct rw_keyboard_device *dev = calloc(1, sizeof(*dev));
	dev->server = server;
	dev->fd = fd;
	snprintf(dev->path, sizeof(dev->path), "%s", path);
	char language[16];
	keyboard_language(path, language, sizeof(language));
	dev->iso = language[0] != '\0' && strcmp(language, "US") != 0;
	layout_for_language(language, server->reported_layout, sizeof(server->reported_layout));
	set_keymap(server);
	dev->source = wl_event_loop_add_fd(server->loop, fd, WL_EVENT_READABLE,
		handle_keyboard_fd, dev);
	wl_list_insert(&server->keyboard_devices, &dev->link);
	wlr_log(WLR_INFO, "Keyboard: %s (language %s)", path, language[0] ? language : "none");
	update_capabilities(server);
	// The focused window gets the new keymap
	struct wlr_surface *focused = server->seat->keyboard_state.focused_surface;
	if (focused != NULL) {
		focus_surface(server, focused);
	}
}

static void scan_keyboards(struct rw_server *server) {
	DIR *dir = opendir("/dev/input");
	if (dir == NULL) {
		return;
	}
	struct dirent *entry;
	while ((entry = readdir(dir)) != NULL) {
		if (strncmp(entry->d_name, "event", 5) == 0) {
			char path[300];
			snprintf(path, sizeof(path), "/dev/input/%s", entry->d_name);
			try_add_keyboard(server, path);
		}
	}
	closedir(dir);
}

// A keyboard attached (the folio) shows up in /dev/input
static int handle_inotify(int fd, uint32_t mask, void *data) {
	struct rw_server *server = data;
	char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	ssize_t n;
	bool rescan = false;
	while ((n = read(fd, buffer, sizeof(buffer))) > 0) {
		for (char *p = buffer; p < buffer + n;) {
			struct inotify_event *event = (struct inotify_event *)p;
			if (event->len > 0 && strncmp(event->name, "event", 5) == 0) {
				rescan = true;
			}
			p += sizeof(*event) + event->len;
		}
	}
	if (rescan) {
		// udev may set the permissions a moment later; root needn't wait
		scan_keyboards(server);
	}
	return 0;
}

void input_init(struct rw_server *server) {
	for (int i = 0; i < MAX_TOUCH_POINTS; i++) {
		server->touch[i].id = -1;
	}
	wl_list_init(&server->keyboard_devices);

	static const struct wlr_keyboard_impl impl = { .name = "remarkable-wayland-appload-keyboard" };
	wlr_keyboard_init(&server->keyboard, &impl, "keyboard");
	wlr_keyboard_set_repeat_info(&server->keyboard, 25, 600);
	snprintf(server->reported_layout, sizeof(server->reported_layout), "us");
	set_keymap(server);
	server->keyboard_key.notify = keyboard_handle_key;
	wl_signal_add(&server->keyboard.events.key, &server->keyboard_key);
	server->keyboard_modifiers.notify = keyboard_handle_modifiers;
	wl_signal_add(&server->keyboard.events.modifiers, &server->keyboard_modifiers);
	server->active_keyboard = &server->keyboard;

	static const struct wlr_keyboard_impl vkb_impl = { .name = "remarkable-wayland-appload-vkb" };
	wlr_keyboard_init(&server->vkb, &vkb_impl, "on-screen keyboard");
	wlr_keyboard_set_repeat_info(&server->vkb, 25, 600);
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_rule_names us = { .layout = "us" };
	struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, &us,
		XKB_KEYMAP_COMPILE_NO_FLAGS);
	if (keymap != NULL) {
		wlr_keyboard_set_keymap(&server->vkb, keymap);
		xkb_keymap_unref(keymap);
	}
	xkb_context_unref(context);
	server->vkb_key.notify = vkb_handle_key;
	wl_signal_add(&server->vkb.events.key, &server->vkb_key);
	server->vkb_modifiers.notify = vkb_handle_modifiers;
	wl_signal_add(&server->vkb.events.modifiers, &server->vkb_modifiers);
	server->keyboard_ready = true;

	server->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (server->inotify_fd >= 0 &&
			inotify_add_watch(server->inotify_fd, "/dev/input", IN_CREATE | IN_ATTRIB) >= 0) {
		server->inotify_source = wl_event_loop_add_fd(server->loop, server->inotify_fd,
			WL_EVENT_READABLE, handle_inotify, server);
	}
	scan_keyboards(server);
	update_capabilities(server);
}

void input_finish(struct rw_server *server) {
	struct rw_keyboard_device *dev, *tmp;
	wl_list_for_each_safe(dev, tmp, &server->keyboard_devices, link) {
		wl_event_source_remove(dev->source);
		close(dev->fd);
		wl_list_remove(&dev->link);
		free(dev);
	}
	if (server->inotify_source != NULL) {
		wl_event_source_remove(server->inotify_source);
	}
	if (server->inotify_fd >= 0) {
		close(server->inotify_fd);
	}
	wl_list_remove(&server->keyboard_key.link);
	wl_list_remove(&server->keyboard_modifiers.link);
	wl_list_remove(&server->vkb_key.link);
	wl_list_remove(&server->vkb_modifiers.link);
	wlr_keyboard_finish(&server->vkb);
	wlr_keyboard_finish(&server->keyboard);
}
