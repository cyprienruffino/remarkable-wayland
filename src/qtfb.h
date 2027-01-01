// AppLoad's framebuffer (qtfb): the window AppLoad gives an app inside
// xochitl. The app draws into shared memory and tells AppLoad which
// rectangles changed; xochitl refreshes them on the e-ink screen. AppLoad
// sends back the pen, touch and keys over the same socket.
//
// The messages mirror AppLoad's src/qtfb/common.h, field for field: both
// sides send these structs as they are laid out in memory.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define QTFB_SOCKET_PATH "/tmp/qtfb.sock"

enum {
	QTFB_MESSAGE_INITIALIZE = 0,
	QTFB_MESSAGE_UPDATE = 1,
	QTFB_MESSAGE_CUSTOM_INITIALIZE = 2,
	QTFB_MESSAGE_TERMINATE = 3,
	QTFB_MESSAGE_USERINPUT = 4,
	QTFB_MESSAGE_SET_REFRESH_MODE = 5,
	QTFB_MESSAGE_REQUEST_FULL_REFRESH = 6,
	QTFB_MESSAGE_DEVICE_STATE_CHANGED = 7,
	QTFB_MESSAGE_DEVICE_STATE_INIT = 8,
};

// RGB565, at the screen's size
enum {
	QTFB_FORMAT_RMPP_RGB565 = 3,  // Paper Pro, 1620x2160
	QTFB_FORMAT_RMPPM_RGB565 = 6, // Paper Pro Move, 954x1696
};

enum {
	QTFB_UPDATE_ALL = 0,
	QTFB_UPDATE_PARTIAL = 1,
};

enum {
	QTFB_REFRESH_UFAST = 0,
	QTFB_REFRESH_FAST = 1,
	QTFB_REFRESH_ANIMATE = 2,
	QTFB_REFRESH_CONTENT = 3,
	QTFB_REFRESH_UI = 4,
};

enum {
	QTFB_INPUT_TOUCH_PRESS = 0x10,
	QTFB_INPUT_TOUCH_RELEASE = 0x11,
	QTFB_INPUT_TOUCH_UPDATE = 0x12,
	QTFB_INPUT_PEN_PRESS = 0x20,
	QTFB_INPUT_PEN_RELEASE = 0x21,
	QTFB_INPUT_PEN_UPDATE = 0x22,
	QTFB_INPUT_VKB_PRESS = 0x40, // AppLoad's on-screen keyboard: x is a Qt key
	QTFB_INPUT_VKB_RELEASE = 0x41,
};

// AppLoad's rotations: how AppLoad turns the framebuffer to counter
// xochitl's own rotation. On R90 the screen's top is the framebuffer's left
// edge, on L90 its right edge.
enum {
	QTFB_ROTATION_0 = 0,
	QTFB_ROTATION_L90 = 1,
	QTFB_ROTATION_R90 = 2,
	QTFB_ROTATION_180 = 3,
};

enum {
	QTFB_STATE_REASON_ROTATION = 0,
};

struct qtfb_init_contents {
	int framebuffer_key;
	uint8_t framebuffer_type;
};

struct qtfb_custom_init_contents {
	int framebuffer_key;
	uint8_t framebuffer_type;
	uint16_t width;
	uint16_t height;
};

struct qtfb_init_response_contents {
	int shm_key_defined;
	size_t shm_size;
};

struct qtfb_update_contents {
	int type;
	int x, y, w, h;
};

struct qtfb_input_contents {
	int input_type;
	int dev_id;
	int x, y, d;
};

struct qtfb_device_state_contents {
	int reason;
	union {
		struct {
			int rotation;
		} rotation;
	};
};

struct qtfb_client_message {
	uint8_t type;
	union {
		struct qtfb_init_contents init;
		struct qtfb_update_contents update;
		struct qtfb_custom_init_contents custom_init;
		int refresh_mode;
	};
};

struct qtfb_server_message {
	uint8_t type;
	union {
		struct qtfb_init_response_contents init;
		struct qtfb_input_contents input;
		struct qtfb_device_state_contents device_state;
	};
};

struct qtfb {
	int fd; // the socket, for updates out and input in
	uint16_t *pixels; // RGB565, width * height
	size_t size;
	int width, height;
	int rotation; // AppLoad's, as it last said
	int refresh_mode; // the mode AppLoad was last asked for, or -1
	bool gone; // AppLoad closed the window: nothing more is sent
};

// Connects to AppLoad (QTFB_KEY in the environment) and maps the
// framebuffer, at the screen's size
bool qtfb_open(struct qtfb *fb);

// Tells AppLoad that this rectangle changed
void qtfb_update(struct qtfb *fb, int x, int y, int w, int h);

// Sets the waveform xochitl refreshes the window with, from the next update
void qtfb_set_refresh_mode(struct qtfb *fb, int mode);

// Reads one message, without blocking: false when there is none
bool qtfb_read(struct qtfb *fb, struct qtfb_server_message *msg);

void qtfb_close(struct qtfb *fb);
