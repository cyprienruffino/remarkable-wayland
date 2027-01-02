// The user's settings, which the launcher's settings page writes:
// ~/.config/remarkable-wayland-appload/settings.ini, "key=value" lines.
// Read at the start, and again whenever the file changes, so that they apply
// to what is on screen. What the command line sets wins over them.
#define _GNU_SOURCE
#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wlr/util/log.h>

#include "server.h"

#define FILE_NAME "settings.ini"

static bool settings_dir(char *path, size_t size) {
	const char *config = getenv("XDG_CONFIG_HOME");
	int n;
	if (config != NULL && config[0] == '/') {
		n = snprintf(path, size, "%s/remarkable-wayland-appload", config);
	} else {
		const char *home = getenv("HOME");
		if (home == NULL || home[0] == '\0') {
			struct passwd *user = getpwuid(getuid());
			home = user != NULL ? user->pw_dir : NULL;
		}
		if (home == NULL) {
			return false;
		}
		n = snprintf(path, size, "%s/.config/remarkable-wayland-appload", home);
	}
	return n > 0 && (size_t)n < size;
}

bool parse_scale(const char *text, float *scale) {
	char *end;
	float value = strtof(text, &end);
	if (end == text || *end != '\0' || !(value >= 1 && value <= 4)) {
		return false;
	}
	*scale = value;
	return true;
}

bool parse_refresh(const char *name, int *mode) {
	static const struct { const char *name; int mode; } modes[] = {
		{ "auto", -1 }, { "ui", QTFB_REFRESH_UI }, { "content", QTFB_REFRESH_CONTENT },
		{ "fast", QTFB_REFRESH_FAST }, { "animate", QTFB_REFRESH_ANIMATE },
		{ "ufast", QTFB_REFRESH_UFAST },
	};
	for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
		if (strcmp(name, modes[i].name) == 0) {
			*mode = modes[i].mode;
			return true;
		}
	}
	return false;
}

static bool parse_delay(const char *text, int *ms) {
	char *end;
	long value = strtol(text, &end, 10);
	if (end == text || *end != '\0' || value < 100 || value > 60000) {
		return false;
	}
	*ms = (int)value;
	return true;
}

static bool parse_layout(const char *text, char *layout, size_t size) {
	size_t n = strlen(text);
	if (n == 0 || n >= size ||
			strspn(text, "abcdefghijklmnopqrstuvwxyz0123456789_") != n) {
		return false;
	}
	memcpy(layout, text, n + 1);
	return true;
}

static bool set(struct rw_settings *s, const char *key, const char *value) {
	if (strcmp(key, "scale") == 0) {
		return strcmp(value, "auto") == 0 || parse_scale(value, &s->scale);
	} else if (strcmp(key, "refresh") == 0) {
		return parse_refresh(value, &s->refresh_mode);
	} else if (strcmp(key, "cleanup-delay") == 0) {
		return parse_delay(value, &s->cleanup_ms);
	} else if (strcmp(key, "typing-cleanup-delay") == 0) {
		return parse_delay(value, &s->typing_cleanup_ms);
	} else if (strcmp(key, "keyboard-layout") == 0) {
		return strcmp(value, "auto") == 0 ||
			parse_layout(value, s->layout, sizeof(s->layout));
	}
	return false;
}

static char *trim(char *text) {
	text += strspn(text, " \t");
	size_t n = strlen(text);
	while (n > 0 && strchr(" \t\r\n", text[n - 1]) != NULL) {
		text[--n] = '\0';
	}
	return text;
}

void settings_read(struct rw_settings *settings) {
	*settings = (struct rw_settings){
		.scale = 0,
		.refresh_mode = -1,
		.cleanup_ms = DEFAULT_CLEANUP_MS,
		.typing_cleanup_ms = DEFAULT_TYPING_CLEANUP_MS,
	};
	char dir[4096], path[4200];
	if (!settings_dir(dir, sizeof(dir))) {
		return;
	}
	snprintf(path, sizeof(path), "%s/" FILE_NAME, dir);
	FILE *f = fopen(path, "re");
	if (f == NULL) {
		if (errno != ENOENT) {
			wlr_log_errno(WLR_ERROR, "Can't read %s", path);
		}
		return;
	}
	char line[256];
	while (fgets(line, sizeof(line), f) != NULL) {
		char *key = trim(line);
		char *equals = strchr(key, '=');
		if (*key == '\0' || *key == '#' || *key == '[') {
			continue;
		}
		if (equals != NULL) {
			*equals = '\0';
		}
		if (equals == NULL || !set(settings, trim(key), trim(equals + 1))) {
			wlr_log(WLR_ERROR, "%s: ignored: %s", path, key);
		}
	}
	fclose(f);
}

static void make_dirs(const char *dir) {
	char path[4096];
	snprintf(path, sizeof(path), "%s", dir);
	for (char *p = path + 1; *p != '\0'; p++) {
		if (*p == '/') {
			*p = '\0';
			mkdir(path, 0755);
			*p = '/';
		}
	}
	mkdir(path, 0755);
}

// The folder is watched, not the file: writing it replaces it
int settings_watch(void) {
	char dir[4096];
	if (!settings_dir(dir, sizeof(dir))) {
		return -1;
	}
	make_dirs(dir);
	int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fd >= 0 && inotify_add_watch(fd, dir,
			IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0) {
		wlr_log_errno(WLR_ERROR, "Can't watch %s", dir);
		close(fd);
		return -1;
	}
	return fd;
}

bool settings_changed(int fd) {
	char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	ssize_t n;
	bool changed = false;
	while ((n = read(fd, buffer, sizeof(buffer))) > 0) {
		for (char *p = buffer; p < buffer + n;) {
			struct inotify_event *event = (struct inotify_event *)p;
			if (event->len > 0 && strcmp(event->name, FILE_NAME) == 0) {
				changed = true;
			}
			p += sizeof(*event) + event->len;
		}
	}
	return changed;
}
