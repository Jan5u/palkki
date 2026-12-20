#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Icons by name from the user's icon theme (GTK settings, else KDE's; its dark variant when
 * installed, since the bar is dark; what it inherits; hicolor; /usr/share/pixmaps), and the
 * icon of an app by its Wayland app id, through its .desktop file. Loading needs gdk-pixbuf;
 * without it every lookup fails.
 */

struct icon {
    uint32_t *pixels; // premultiplied 0xAARRGGBB, width * height
    int32_t width;
    int32_t height;
};

void icon_free(struct icon *icon);

constexpr int ICON_THEME_MAX_DIRS = 48;

struct icon_theme {
    char *dirs[ICON_THEME_MAX_DIRS]; // theme directories, in lookup order
    int dir_count;
};

void icon_theme_init(struct icon_theme *theme);
void icon_theme_finish(struct icon_theme *theme);

/* name: an icon name, or an absolute path. extra_dir (may be nullptr) is searched first. */
bool icon_theme_load(const struct icon_theme *theme, const char *name, const char *extra_dir,
                     int32_t size, struct icon *out);

/* The icon of the app with this app id (Wayland app_id / X11 class): the Icon of its .desktop
 * file, found by file name or StartupWMClass; else an icon named like the app id. */
bool icon_for_app(const struct icon_theme *theme, const char *app_id, int32_t size,
                  struct icon *out);

/* The .desktop file of the app with this app id: <app_id>.desktop (also lowercased) in the XDG
 * applications directories, else the one whose StartupWMClass is app_id. path_size >= PATH_MAX. */
bool desktop_file_for_app(const char *app_id, char *path, size_t path_size);
