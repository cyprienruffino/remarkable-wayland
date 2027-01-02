#pragma once

#include <gtk/gtk.h>

// The compositor's settings, as a page; the button goes back
GtkWidget *settings_page(GCallback back, gpointer data);
