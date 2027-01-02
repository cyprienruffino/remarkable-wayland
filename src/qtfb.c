#define _GNU_SOURCE
#include "qtfb.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wlr/util/log.h>

// The Move is an i.MX 93, the Pro an i.MX 8M Mini
static bool is_move(void) {
	char compatible[256] = {0};
	FILE *f = fopen("/proc/device-tree/compatible", "r");
	if (f == NULL) {
		return false;
	}
	size_t n = fread(compatible, 1, sizeof(compatible) - 1, f);
	fclose(f);
	// The file is NUL-separated: search every entry
	for (size_t i = 0; i < n; i += strlen(compatible + i) + 1) {
		if (strstr(compatible + i, "imx93") != NULL) {
			return true;
		}
	}
	return false;
}

bool qtfb_open(struct qtfb *fb) {
	// AppLoad starts in its default mode (UI) without saying so
	*fb = (struct qtfb){ .fd = -1, .refresh_mode = QTFB_REFRESH_UI };
	const char *key = getenv("QTFB_KEY");
	if (key == NULL) {
		wlr_log(WLR_ERROR, "QTFB_KEY isn't set: start remarkable-wayland-appload from AppLoad");
		return false;
	}
	bool move = is_move();
	fb->width = move ? 954 : 1620;
	fb->height = move ? 1696 : 2160;

	fb->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fb->fd < 0) {
		wlr_log_errno(WLR_ERROR, "qtfb: socket");
		return false;
	}
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	strncpy(addr.sun_path, QTFB_SOCKET_PATH, sizeof(addr.sun_path) - 1);
	if (connect(fb->fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
		wlr_log_errno(WLR_ERROR, "qtfb: couldn't connect to AppLoad");
		goto fail;
	}

	struct qtfb_client_message init = { .type = QTFB_MESSAGE_INITIALIZE };
	init.init.framebuffer_key = atoi(key);
	init.init.framebuffer_type = move ? QTFB_FORMAT_RMPPM_RGB565 : QTFB_FORMAT_RMPP_RGB565;
	if (send(fb->fd, &init, sizeof(init), MSG_NOSIGNAL) < 0) {
		wlr_log_errno(WLR_ERROR, "qtfb: init");
		goto fail;
	}

	// The device state (the rotation) may come before the reply
	struct qtfb_server_message reply;
	for (;;) {
		if (recv(fb->fd, &reply, sizeof(reply), 0) < 1) {
			wlr_log_errno(WLR_ERROR, "qtfb: no reply from AppLoad");
			goto fail;
		}
		if (reply.type == QTFB_MESSAGE_INITIALIZE) {
			break;
		}
		if ((reply.type == QTFB_MESSAGE_DEVICE_STATE_INIT ||
				reply.type == QTFB_MESSAGE_DEVICE_STATE_CHANGED) &&
				reply.device_state.reason == QTFB_STATE_REASON_ROTATION) {
			fb->rotation = reply.device_state.rotation.rotation;
		}
	}

	char name[32];
	snprintf(name, sizeof(name), "/qtfb_%d", reply.init.shm_key_defined);
	int shm = shm_open(name, O_RDWR, 0);
	if (shm < 0) {
		wlr_log_errno(WLR_ERROR, "qtfb: shm_open %s", name);
		goto fail;
	}
	fb->size = reply.init.shm_size;
	void *memory = mmap(NULL, fb->size, PROT_READ | PROT_WRITE, MAP_SHARED, shm, 0);
	close(shm);
	if (memory == MAP_FAILED) {
		wlr_log_errno(WLR_ERROR, "qtfb: mmap");
		goto fail;
	}
	if (fb->size < (size_t)fb->width * fb->height * 2) {
		wlr_log(WLR_ERROR, "qtfb: framebuffer of %zu bytes, too small for %dx%d",
			fb->size, fb->width, fb->height);
		munmap(memory, fb->size);
		goto fail;
	}
	fb->pixels = memory;

	// Reads go through the Wayland event loop
	fcntl(fb->fd, F_SETFL, fcntl(fb->fd, F_GETFL) | O_NONBLOCK);
	wlr_log(WLR_INFO, "qtfb: %dx%d framebuffer, rotation %d", fb->width, fb->height,
		fb->rotation);
	return true;

fail:
	close(fb->fd);
	fb->fd = -1;
	return false;
}

void qtfb_update(struct qtfb *fb, int x, int y, int w, int h) {
	if (fb->gone) {
		return;
	}
	struct qtfb_client_message msg = { .type = QTFB_MESSAGE_UPDATE };
	msg.update = (struct qtfb_update_contents){
		.type = QTFB_UPDATE_PARTIAL, .x = x, .y = y, .w = w, .h = h,
	};
	if (send(fb->fd, &msg, sizeof(msg), MSG_NOSIGNAL) < 0 && errno != EAGAIN) {
		wlr_log_errno(WLR_ERROR, "qtfb: update");
	}
}

void qtfb_set_refresh_mode(struct qtfb *fb, int mode) {
	if (fb->gone || mode == fb->refresh_mode) {
		return;
	}
	struct qtfb_client_message msg = { .type = QTFB_MESSAGE_SET_REFRESH_MODE };
	msg.refresh_mode = mode;
	if (send(fb->fd, &msg, sizeof(msg), MSG_NOSIGNAL) < 0 && errno != EAGAIN) {
		wlr_log_errno(WLR_ERROR, "qtfb: refresh mode");
		return;
	}
	fb->refresh_mode = mode;
}

bool qtfb_read(struct qtfb *fb, struct qtfb_server_message *msg) {
	ssize_t n = recv(fb->fd, msg, sizeof(*msg), MSG_DONTWAIT);
	return n > 0;
}

void qtfb_close(struct qtfb *fb) {
	if (fb->fd < 0) {
		return;
	}
	struct qtfb_client_message msg = { .type = QTFB_MESSAGE_TERMINATE };
	send(fb->fd, &msg, sizeof(msg), MSG_NOSIGNAL);
	munmap(fb->pixels, fb->size);
	close(fb->fd);
	fb->fd = -1;
}
