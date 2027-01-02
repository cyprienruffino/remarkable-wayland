// remarkable-wayland-appload-launcher: the GUI apps installed (their .desktop
// files, in the Nix profile too), as a list to tap. The app tapped
// replaces the launcher, in the same process: the compositor, which runs
// the launcher, then runs the app, and only it is in memory.
#define _GNU_SOURCE
#include <errno.h>
#include <gio/gdesktopappinfo.h>
#include <gtk/gtk.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "settings.h"

// The Nix profile's applications and binaries, which AppLoad's environment
// doesn't know about
static void add_profile_dirs(void) {
	const char *home = g_get_home_dir();
	const char *profiles[] = { ".nix-profile", ".local/state/nix/profile" };
	GString *data = g_string_new(NULL);
	GString *path = g_string_new(NULL);
	for (size_t i = 0; i < G_N_ELEMENTS(profiles); i++) {
		char *share = g_build_filename(home, profiles[i], "share", NULL);
		char *bin = g_build_filename(home, profiles[i], "bin", NULL);
		if (g_file_test(share, G_FILE_TEST_IS_DIR)) {
			g_string_append_printf(data, "%s:", share);
		}
		if (g_file_test(bin, G_FILE_TEST_IS_DIR)) {
			g_string_append_printf(path, "%s:", bin);
		}
		g_free(share);
		g_free(bin);
	}
	const char *old_data = g_getenv("XDG_DATA_DIRS");
	g_string_append(data, old_data && *old_data ? old_data : "/usr/local/share:/usr/share");
	g_setenv("XDG_DATA_DIRS", data->str, TRUE);
	const char *old_path = g_getenv("PATH");
	g_string_append(path, old_path ? old_path : "/usr/bin:/bin");
	g_setenv("PATH", path->str, TRUE);
	g_string_free(data, TRUE);
	g_string_free(path, TRUE);
}

// Data shipped next to the launcher, in its release archive, which the
// system doesn't have: GTK's settings schemas, icons, and a fontconfig
// config for the system's fonts. The variables set for it are put back
// before running an app, which brings its own.
static const char *const bundle_vars[] = { "GSETTINGS_SCHEMA_DIR", "FONTCONFIG_FILE" };
static char *saved_vars[G_N_ELEMENTS(bundle_vars)];
static char *bundled_share;

static void use_bundled_data(void) {
	char *exe = g_file_read_link("/proc/self/exe", NULL);
	if (exe == NULL) {
		return;
	}
	char *dir = g_path_get_dirname(exe);
	char *share = g_build_filename(dir, "..", "share", NULL);
	char *schemas = g_build_filename(share, "glib-2.0", "schemas", NULL);
	char *fonts = g_build_filename(dir, "..", "etc", "fonts", "fonts.conf", NULL);
	if (g_file_test(fonts, G_FILE_TEST_EXISTS)) {
		bundled_share = g_strdup_printf(":%s", share);
		for (size_t i = 0; i < G_N_ELEMENTS(bundle_vars); i++) {
			saved_vars[i] = g_strdup(g_getenv(bundle_vars[i]));
		}
		g_setenv("FONTCONFIG_FILE", fonts, TRUE);
		if (g_file_test(schemas, G_FILE_TEST_IS_DIR)) {
			g_setenv("GSETTINGS_SCHEMA_DIR", schemas, TRUE);
		}
		const char *data = g_getenv("XDG_DATA_DIRS");
		char *more = g_strdup_printf("%s%s", data && *data ? data : "/usr/local/share:/usr/share", bundled_share);
		g_setenv("XDG_DATA_DIRS", more, TRUE);
		g_free(more);
	}
	g_free(exe);
	g_free(dir);
	g_free(share);
	g_free(schemas);
	g_free(fonts);
}

static void restore_vars(void) {
	if (bundled_share == NULL) {
		return;
	}
	for (size_t i = 0; i < G_N_ELEMENTS(bundle_vars); i++) {
		if (saved_vars[i] != NULL) {
			g_setenv(bundle_vars[i], saved_vars[i], TRUE);
		} else {
			g_unsetenv(bundle_vars[i]);
		}
	}
	// The profiles' folders (add_profile_dirs) stay, the launcher's go
	const char *data = g_getenv("XDG_DATA_DIRS");
	if (data != NULL && g_str_has_suffix(data, bundled_share)) {
		char *kept = g_strndup(data, strlen(data) - strlen(bundled_share));
		g_setenv("XDG_DATA_DIRS", kept, TRUE);
		g_free(kept);
	}
}

// The command line, without the field codes (%f, %U...): no file is given
static char **app_argv(GAppInfo *info) {
	const char *exec = g_app_info_get_commandline(info);
	if (exec == NULL) {
		return NULL;
	}
	GString *line = g_string_new(NULL);
	for (const char *p = exec; *p != '\0'; p++) {
		if (*p == '%' && p[1] != '\0') {
			if (p[1] == '%') {
				g_string_append_c(line, '%');
			}
			p++;
			continue;
		}
		g_string_append_c(line, *p);
	}
	char **argv = NULL;
	if (!g_shell_parse_argv(line->str, NULL, &argv, NULL)) {
		argv = NULL;
	}
	g_string_free(line, TRUE);
	return argv;
}

static void row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data) {
	GAppInfo *info = g_object_get_data(G_OBJECT(row), "app");
	char **argv = app_argv(info);
	if (argv == NULL || argv[0] == NULL) {
		g_printerr("remarkable-wayland-appload-launcher: no command for %s\n",
			g_app_info_get_name(info));
		return;
	}
	// The app takes the launcher's place: its Wayland connection closes
	// (close-on-exec), and the app's opens
	restore_vars();
	execvp(argv[0], argv);
	g_printerr("remarkable-wayland-appload-launcher: can't run %s: %s\n", argv[0], g_strerror(errno));
	g_strfreev(argv);
}

static gboolean shown(GAppInfo *info) {
	if (!g_app_info_should_show(info)) {
		return FALSE;
	}
	// Command-line programs need a terminal: reTerm, not this
	if (G_IS_DESKTOP_APP_INFO(info) &&
			g_desktop_app_info_get_boolean(G_DESKTOP_APP_INFO(info), "Terminal")) {
		return FALSE;
	}
	return TRUE;
}

static int by_name(gconstpointer a, gconstpointer b) {
	return g_utf8_collate(g_app_info_get_name(G_APP_INFO((gpointer)a)),
		g_app_info_get_name(G_APP_INFO((gpointer)b)));
}

static GtkWidget *app_row(GAppInfo *info) {
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	gtk_widget_set_margin_start(box, 16);
	gtk_widget_set_margin_end(box, 16);
	gtk_widget_set_margin_top(box, 12);
	gtk_widget_set_margin_bottom(box, 12);

	GIcon *icon = g_app_info_get_icon(info);
	GtkWidget *image = icon ? gtk_image_new_from_gicon(icon)
		: gtk_image_new_from_icon_name("application-x-executable");
	gtk_image_set_pixel_size(GTK_IMAGE(image), 48);
	gtk_box_append(GTK_BOX(box), image);

	GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
	GtkWidget *name = gtk_label_new(g_app_info_get_name(info));
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_widget_add_css_class(name, "title-3");
	gtk_box_append(GTK_BOX(texts), name);
	const char *description = g_app_info_get_description(info);
	if (description != NULL && *description != '\0') {
		GtkWidget *label = gtk_label_new(description);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
		gtk_widget_add_css_class(label, "dim-label");
		gtk_box_append(GTK_BOX(texts), label);
	}
	gtk_box_append(GTK_BOX(box), texts);

	GtkWidget *row = gtk_list_box_row_new();
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
	g_object_set_data_full(G_OBJECT(row), "app", g_object_ref(info), g_object_unref);
	return row;
}

static void show_apps(GtkButton *button, gpointer stack) {
	gtk_stack_set_visible_child_name(GTK_STACK(stack), "apps");
}

static void show_settings(GtkButton *button, gpointer stack) {
	gtk_stack_set_visible_child_name(GTK_STACK(stack), "settings");
}

static void activate(GtkApplication *gtk_app, gpointer data) {
	GtkWidget *window = gtk_application_window_new(gtk_app);
	gtk_window_set_title(GTK_WINDOW(window), "Apps");
	// AppLoad has a title bar already
	gtk_window_set_decorated(GTK_WINDOW(window), FALSE);

	GtkWidget *list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list), TRUE);
	g_signal_connect(list, "row-activated", G_CALLBACK(row_activated), NULL);

	GList *apps = g_list_sort(g_app_info_get_all(), by_name);
	int count = 0;
	for (GList *l = apps; l != NULL; l = l->next) {
		if (shown(l->data)) {
			gtk_list_box_append(GTK_LIST_BOX(list), app_row(l->data));
			count++;
		}
	}
	g_list_free_full(apps, g_object_unref);
	if (count == 0) {
		GtkWidget *empty = gtk_label_new(
			"No GUI app is installed.\nAdd an app's .desktop file to ~/.local/share/applications,\nor install one with Nix: nix profile install nixpkgs#featherpad");
		gtk_label_set_justify(GTK_LABEL(empty), GTK_JUSTIFY_CENTER);
		gtk_list_box_set_placeholder(GTK_LIST_BOX(list), empty);
	}

	GtkWidget *scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER,
		GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), list);
	gtk_widget_set_vexpand(scrolled, TRUE);

	GtkWidget *stack = gtk_stack_new(); // no transition: e-ink
	GtkWidget *bar = gtk_center_box_new();
	gtk_widget_add_css_class(bar, "toolbar");
	GtkWidget *title = gtk_label_new("Apps");
	gtk_widget_add_css_class(title, "title-3");
	gtk_center_box_set_center_widget(GTK_CENTER_BOX(bar), title);
	GtkWidget *button = gtk_button_new_with_label("Settings");
	g_signal_connect(button, "clicked", G_CALLBACK(show_settings), stack);
	gtk_center_box_set_end_widget(GTK_CENTER_BOX(bar), button);

	GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(page), bar);
	gtk_box_append(GTK_BOX(page), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	gtk_box_append(GTK_BOX(page), scrolled);
	gtk_stack_add_named(GTK_STACK(stack), page, "apps");
	gtk_stack_add_named(GTK_STACK(stack), settings_page(G_CALLBACK(show_apps), stack),
		"settings");
	gtk_window_set_child(GTK_WINDOW(window), stack);
	gtk_window_present(GTK_WINDOW(window));
}

int main(int argc, char *argv[]) {
	use_bundled_data();
	add_profile_dirs();
	GtkApplication *app = gtk_application_new(NULL, G_APPLICATION_NON_UNIQUE);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	int status = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return status;
}
