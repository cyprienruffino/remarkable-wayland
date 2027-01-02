// The settings page. It writes the compositor's settings file
// (~/.config/remarkable-wayland-appload/settings.ini), which the compositor
// watches: a change shows at once, and holds for every app opened after.
#include <string.h>

#include "settings.h"

#define GROUP "settings"
#define MAX_CHOICES 32

struct choice {
	const char *value; // in the file; the first one is the default
	const char *label;
};

struct setting {
	const char *key;
	const char *name;
	const char *description;
	gboolean auto_only; // it changes nothing with a fixed refresh mode
	struct choice choices[MAX_CHOICES];
};

static const struct setting settings[] = {
	{ "scale", "Size", "How large apps draw. A smaller size shows more.", FALSE, {
		{ "auto", "Automatic" }, { "1", "100%" }, { "1.25", "125%" }, { "1.5", "150%" },
		{ "1.75", "175%" }, { "2", "200%" }, { "2.25", "225%" }, { "2.5", "250%" },
	} },
	{ "refresh", "Screen refresh",
		"Automatic is fast while things move, then clean once they stop. "
		"The others are used for everything.", FALSE, {
		{ "auto", "Automatic" }, { "ui", "Clean" }, { "content", "Content" },
		{ "animate", "Animation" }, { "fast", "Fast" }, { "ufast", "Fastest" },
	} },
	{ "cleanup-delay", "Clean refresh after moving",
		"How long after the last change. Longer flashes less often, but leaves "
		"traces on the screen meanwhile.", TRUE, {
		{ "1000", "1 second" }, { "500", "0.5 seconds" }, { "2000", "2 seconds" },
		{ "3000", "3 seconds" }, { "5000", "5 seconds" }, { "10000", "10 seconds" },
	} },
	{ "typing-cleanup-delay", "Clean refresh after typing",
		"How long after the last letter.", TRUE, {
		{ "2000", "2 seconds" }, { "1000", "1 second" }, { "3000", "3 seconds" },
		{ "5000", "5 seconds" }, { "10000", "10 seconds" },
	} },
	{ "keyboard-layout", "Keyboard layout",
		"Of the Type Folio, or another keyboard attached. Automatic is the one "
		"it reports. The on-screen keyboard has its own.", FALSE, {
		{ "auto", "Automatic" }, { "be", "Belgian" }, { "br", "Brazilian" },
		{ "ca", "Canadian" }, { "cz", "Czech" }, { "dk", "Danish" }, { "nl", "Dutch" },
		{ "gb", "English (UK)" }, { "us", "English (US)" }, { "fi", "Finnish" },
		{ "fr", "French" }, { "de", "German" }, { "it", "Italian" },
		{ "no", "Norwegian" }, { "pl", "Polish" }, { "pt", "Portuguese" },
		{ "es", "Spanish" }, { "se", "Swedish" }, { "ch", "Swiss" },
	} },
};

struct page {
	GKeyFile *file;
	char *path;
	GtkWidget *rows[G_N_ELEMENTS(settings)];
	GtkWidget *dropdowns[G_N_ELEMENTS(settings)];
	GtkWidget *error;
	gboolean loading;
};

static void page_free(gpointer data) {
	struct page *page = data;
	g_key_file_unref(page->file);
	g_free(page->path);
	g_free(page);
}

static guint count_choices(const struct setting *s) {
	guint n = 0;
	while (n < MAX_CHOICES && s->choices[n].value != NULL) {
		n++;
	}
	return n;
}

static char *value_of(struct page *page, const struct setting *s) {
	char *value = g_key_file_get_string(page->file, GROUP, s->key, NULL);
	return value != NULL ? g_strstrip(value) : g_strdup(s->choices[0].value);
}

static void update_sensitive(struct page *page) {
	char *refresh = NULL;
	for (gsize i = 0; i < G_N_ELEMENTS(settings); i++) {
		if (strcmp(settings[i].key, "refresh") == 0) {
			refresh = value_of(page, &settings[i]);
		}
	}
	for (gsize i = 0; i < G_N_ELEMENTS(settings); i++) {
		gtk_widget_set_sensitive(page->rows[i],
			!settings[i].auto_only || g_strcmp0(refresh, "auto") == 0);
	}
	g_free(refresh);
}

static void save(struct page *page) {
	char *dir = g_path_get_dirname(page->path);
	GError *error = NULL;
	g_mkdir_with_parents(dir, 0755);
	g_key_file_save_to_file(page->file, page->path, &error);
	if (error != NULL) {
		char *text = g_strdup_printf("Can't save the settings: %s", error->message);
		gtk_label_set_text(GTK_LABEL(page->error), text);
		g_free(text);
	}
	gtk_widget_set_visible(page->error, error != NULL);
	g_clear_error(&error);
	g_free(dir);
}

static void selected(GtkDropDown *dropdown, GParamSpec *spec, gpointer data) {
	struct page *page = data;
	if (page->loading) {
		return;
	}
	gsize i = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(dropdown), "setting"));
	const struct setting *s = &settings[i];
	guint n = gtk_drop_down_get_selected(dropdown);
	if (n >= count_choices(s)) {
		return; // the file's own value, kept
	}
	if (n == 0) {
		g_key_file_remove_key(page->file, GROUP, s->key, NULL);
	} else {
		g_key_file_set_string(page->file, GROUP, s->key, s->choices[n].value);
	}
	save(page);
	update_sensitive(page);
}

// The dropdowns, as the file is
static void show_values(struct page *page) {
	page->loading = TRUE;
	for (gsize i = 0; i < G_N_ELEMENTS(settings); i++) {
		const struct setting *s = &settings[i];
		char *value = value_of(page, s);
		GtkStringList *labels = gtk_string_list_new(NULL);
		guint n = count_choices(s), current = n;
		for (guint c = 0; c < n; c++) {
			gtk_string_list_append(labels, s->choices[c].label);
			if (strcmp(s->choices[c].value, value) == 0) {
				current = c;
			}
		}
		if (current == n) {
			// Written by hand, and not one of the choices
			gtk_string_list_append(labels, value);
		}
		gtk_drop_down_set_model(GTK_DROP_DOWN(page->dropdowns[i]), G_LIST_MODEL(labels));
		gtk_drop_down_set_selected(GTK_DROP_DOWN(page->dropdowns[i]), current);
		g_object_unref(labels);
		g_free(value);
	}
	page->loading = FALSE;
	update_sensitive(page);
}

static void reset(GtkButton *button, gpointer data) {
	struct page *page = data;
	for (gsize i = 0; i < G_N_ELEMENTS(settings); i++) {
		g_key_file_remove_key(page->file, GROUP, settings[i].key, NULL);
	}
	save(page);
	show_values(page);
}

static GtkWidget *text(const char *content, const char *class) {
	GtkWidget *label = gtk_label_new(content);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	if (class != NULL) {
		gtk_widget_add_css_class(label, class);
	}
	return label;
}

GtkWidget *settings_page(GCallback back, gpointer data) {
	struct page *page = g_new0(struct page, 1);
	page->file = g_key_file_new();
	page->path = g_build_filename(g_get_user_config_dir(), "remarkable-wayland-appload",
		"settings.ini", NULL);
	g_key_file_load_from_file(page->file, page->path, G_KEY_FILE_KEEP_COMMENTS, NULL);

	GtkWidget *bar = gtk_center_box_new();
	gtk_widget_add_css_class(bar, "toolbar");
	GtkWidget *back_button = gtk_button_new_with_label("Back");
	g_signal_connect(back_button, "clicked", back, data);
	gtk_center_box_set_start_widget(GTK_CENTER_BOX(bar), back_button);
	GtkWidget *title = gtk_label_new("Settings");
	gtk_widget_add_css_class(title, "title-3");
	gtk_center_box_set_center_widget(GTK_CENTER_BOX(bar), title);
	GtkWidget *reset_button = gtk_button_new_with_label("Reset");
	g_signal_connect(reset_button, "clicked", G_CALLBACK(reset), page);
	gtk_center_box_set_end_widget(GTK_CENTER_BOX(bar), reset_button);

	GtkWidget *list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
	gtk_widget_set_margin_start(list, 16);
	gtk_widget_set_margin_end(list, 16);
	gtk_widget_set_margin_top(list, 16);
	gtk_widget_set_margin_bottom(list, 16);
	page->error = text("", "error");
	gtk_widget_set_visible(page->error, FALSE);
	gtk_box_append(GTK_BOX(list), page->error);
	for (gsize i = 0; i < G_N_ELEMENTS(settings); i++) {
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
		GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		gtk_widget_set_hexpand(texts, TRUE);
		gtk_box_append(GTK_BOX(texts), text(settings[i].name, "heading"));
		gtk_box_append(GTK_BOX(texts), text(settings[i].description, NULL));
		gtk_box_append(GTK_BOX(row), texts);
		GtkWidget *dropdown = gtk_drop_down_new(NULL, NULL);
		gtk_widget_set_valign(dropdown, GTK_ALIGN_CENTER);
		gtk_widget_set_size_request(dropdown, 150, -1);
		g_object_set_data(G_OBJECT(dropdown), "setting", GSIZE_TO_POINTER(i));
		g_signal_connect(dropdown, "notify::selected", G_CALLBACK(selected), page);
		gtk_box_append(GTK_BOX(row), dropdown);
		page->rows[i] = row;
		page->dropdowns[i] = dropdown;
		gtk_box_append(GTK_BOX(list), row);
	}
	gtk_box_append(GTK_BOX(list),
		text("An app with its own AppLoad entry may set its own size and refresh there.",
			"dim-label"));
	show_values(page);

	GtkWidget *scrolled = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER,
		GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), list);
	gtk_widget_set_vexpand(scrolled, TRUE);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(box), bar);
	gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	gtk_box_append(GTK_BOX(box), scrolled);
	g_object_set_data_full(G_OBJECT(box), "page", page, page_free);
	return box;
}
