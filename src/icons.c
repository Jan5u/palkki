#define _GNU_SOURCE
#include "icons.h"

#include <dirent.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#ifdef HAVE_GDK_PIXBUF
#include <gdk-pixbuf/gdk-pixbuf.h>
#endif

#include "util.h"

void icon_free(struct icon *icon) {
    free(icon->pixels);
    *icon = (struct icon){};
}

/* ---------- icon themes ---------- */

/*
 * <dir>/<sub> for each XDG data directory, most important first: XDG_DATA_HOME (default
 * ~/.local/share), then ~/<home_extra> if given (the legacy ~/.icons), then XDG_DATA_DIRS.
 */
static int xdg_data_subdirs(const char *sub, const char *home_extra, char dirs[][PATH_MAX],
                            int max) {
    int n = 0;
    const char *home = getenv("HOME");
    const char *data_home = getenv("XDG_DATA_HOME");
    if (n < max && data_home != nullptr && data_home[0] == '/') {
        n += path_fmt(dirs[n], "%s/%s", data_home, sub);
    } else if (n < max && home != nullptr && home[0] != '\0') {
        n += path_fmt(dirs[n], "%s/.local/share/%s", home, sub);
    }
    if (n < max && home_extra != nullptr && home != nullptr && home[0] != '\0') {
        n += path_fmt(dirs[n], "%s/%s", home, home_extra);
    }
    const char *data = getenv("XDG_DATA_DIRS");
    if (data == nullptr || data[0] == '\0') {
        data = "/usr/local/share:/usr/share";
    }
    while (*data != '\0' && n < max) {
        size_t len = strcspn(data, ":");
        if (len > 0) {
            n += path_fmt(dirs[n], "%.*s/%s", (int)len, data, sub);
        }
        data += len + (data[len] == ':');
    }
    return n;
}

/* Value of `key` in [section] of an ini-style file, trimmed. */
static bool read_ini(const char *path, const char *section, const char *key, char *out,
                     size_t size) {
    FILE *f = fopen(path, "r");
    if (f == nullptr) {
        return false;
    }
    char line[512];
    bool in_section = false, found = false;
    size_t key_len = strlen(key);
    while (!found && fgets(line, sizeof(line), f) != nullptr) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '[') {
            char *end = strchr(line, ']');
            in_section = end != nullptr && (size_t)(end - line - 1) == strlen(section) &&
                         strncmp(line + 1, section, strlen(section)) == 0;
            continue;
        }
        if (!in_section || strncmp(line, key, key_len) != 0) {
            continue;
        }
        const char *v = line + key_len;
        while (*v == ' ' || *v == '\t') {
            v++;
        }
        if (*v != '=') {
            continue;
        }
        v++;
        while (*v == ' ' || *v == '\t') {
            v++;
        }
        snprintf(out, size, "%s", v);
        found = out[0] != '\0';
    }
    fclose(f);
    return found;
}

static void add_icon_dir(struct icon_theme *t, const char *dir) {
    if (t->dir_count >= ICON_THEME_MAX_DIRS || !is_dir(dir)) {
        return;
    }
    for (int i = 0; i < t->dir_count; i++) {
        if (strcmp(t->dirs[i], dir) == 0) {
            return;
        }
    }
    t->dirs[t->dir_count++] = strdup(dir);
}

/* The user's icon theme (GTK settings, then KDE's), what it inherits, then hicolor. */
void icon_theme_init(struct icon_theme *t) {
    *t = (struct icon_theme){};
    char bases[16][PATH_MAX];
    int base_count = xdg_data_subdirs("icons", ".icons", bases, 16);

    char themes[8][128];
    int theme_count = 0;
    char path[PATH_MAX];
    const char *home = getenv("HOME");
    const char *config = getenv("XDG_CONFIG_HOME");
    char config_dir[PATH_MAX];
    if (config != nullptr && config[0] == '/') {
        snprintf(config_dir, sizeof(config_dir), "%s", config);
    } else {
        snprintf(config_dir, sizeof(config_dir), "%s/.config", home != nullptr ? home : "");
    }
    if (path_fmt(path, "%s/gtk-3.0/settings.ini", config_dir) &&
        read_ini(path, "Settings", "gtk-icon-theme-name", themes[0], sizeof(themes[0]))) {
        theme_count = 1;
    } else {
        if (path_fmt(path, "%s/kdeglobals", config_dir) &&
            read_ini(path, "Icons", "Theme", themes[0], sizeof(themes[0]))) {
            theme_count = 1;
        }
    }
    if (theme_count == 1) {
        // the bar is dark: use the theme's dark variant when there is one (breeze-dark,
        // Papirus-Dark); it inherits the light one for anything it lacks
        static const char *const suffixes[] = {"-dark", "-Dark"};
        bool found = false;
        for (size_t i = 0; i < 2 && !found; i++) {
            char dark[sizeof(themes[0])];
            int n = snprintf(dark, sizeof(dark), "%s%s", themes[0], suffixes[i]);
            for (int b = 0; b < base_count && !found && n > 0 && (size_t)n < sizeof(dark); b++) {
                found = path_fmt(path, "%s/%s", bases[b], dark) && is_dir(path);
            }
            if (found) {
                memcpy(themes[0], dark, sizeof(dark));
            }
        }
        char inherits[512] = "";
        for (int b = 0; b < base_count && inherits[0] == '\0'; b++) {
            if (path_fmt(path, "%s/%s/index.theme", bases[b], themes[0])) {
                read_ini(path, "Icon Theme", "Inherits", inherits, sizeof(inherits));
            }
        }
        for (char *s = inherits; *s != '\0' && theme_count < 7;) {
            size_t len = strcspn(s, ",");
            snprintf(themes[theme_count++], sizeof(themes[0]), "%.*s", (int)len, s);
            s += len + (s[len] == ',');
        }
    }
    snprintf(themes[theme_count++], sizeof(themes[0]), "hicolor");

    for (int i = 0; i < theme_count; i++) {
        for (int b = 0; b < base_count; b++) {
            if (path_fmt(path, "%s/%s", bases[b], themes[i])) {
                add_icon_dir(t, path);
            }
        }
    }
    add_icon_dir(t, "/usr/share/pixmaps");
}

#ifdef HAVE_GDK_PIXBUF

struct icon_match {
    char path[PATH_MAX];
    int32_t score;
};

/* Scalable beats raster; then the smallest size that is at least `want`, else the largest. */
static int32_t icon_score(bool svg, int32_t size_hint, int32_t want) {
    int32_t s = size_hint <= 0 ? 500 : size_hint >= want ? 2000 - size_hint : size_hint;
    return (svg ? 10000 : 0) + s;
}

static void icon_try(const char *dir, const char *name, int32_t hint, int32_t want,
                     struct icon_match *best) {
    static const char *const exts[] = {".svg", ".png"};
    char path[PATH_MAX];
    for (size_t i = 0; i < 2; i++) {
        int32_t score = icon_score(i == 0, hint, want);
        if (score > best->score && path_fmt(path, "%s/%s%s", dir, name, exts[i]) &&
            access(path, R_OK) == 0) {
            best->score = score;
            snprintf(best->path, sizeof(best->path), "%s", path);
        }
    }
}

/* Looks for name.{svg,png} in dir and its subdirectories down to `depth`; directory names
 * starting with a number ("48", "48x48") say the icon size. */
static void icon_search(const char *dir, const char *name, int32_t hint, int32_t want, int depth,
                        struct icon_match *best) {
    icon_try(dir, name, hint, want, best);
    if (depth == 0) {
        return;
    }
    DIR *d = opendir(dir);
    if (d == nullptr) {
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != nullptr) {
        if (e->d_name[0] == '.' ||
            (e->d_type != DT_DIR && e->d_type != DT_LNK && e->d_type != DT_UNKNOWN)) {
            continue;
        }
        char sub[PATH_MAX];
        if (!path_fmt(sub, "%s/%s", dir, e->d_name)) {
            continue;
        }
        int32_t h = (int32_t)strtol(e->d_name, nullptr, 10);
        icon_search(sub, name, h > 0 ? h : hint, want, depth - 1, best);
    }
    closedir(d);
}

static bool icon_load_file(const char *path, int32_t size, struct icon *out) {
    GError *err = nullptr;
    GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_size(path, size, size, &err);
    if (pb == nullptr) {
        g_clear_error(&err);
        return false;
    }
    int w = gdk_pixbuf_get_width(pb);
    int h = gdk_pixbuf_get_height(pb);
    int stride = gdk_pixbuf_get_rowstride(pb);
    int channels = gdk_pixbuf_get_n_channels(pb);
    bool alpha = gdk_pixbuf_get_has_alpha(pb);
    const guint8 *src = gdk_pixbuf_read_pixels(pb);
    uint32_t *pixels = malloc((size_t)w * (size_t)h * 4);
    if (pixels == nullptr || gdk_pixbuf_get_bits_per_sample(pb) != 8 || channels < 3) {
        free(pixels);
        g_object_unref(pb);
        return false;
    }
    for (int y = 0; y < h; y++) {
        const guint8 *row = src + (ptrdiff_t)y * stride;
        for (int x = 0; x < w; x++) {
            const guint8 *px = row + (ptrdiff_t)x * channels;
            uint32_t a = alpha ? px[3] : 255;
            uint32_t r = px[0] * a / 255, g = px[1] * a / 255, b = px[2] * a / 255;
            pixels[(size_t)y * (size_t)w + (size_t)x] = a << 24 | r << 16 | g << 8 | b;
        }
    }
    g_object_unref(pb);
    icon_free(out);
    *out = (struct icon){.pixels = pixels, .width = w, .height = h};
    return true;
}

bool icon_theme_load(const struct icon_theme *t, const char *name, const char *extra_dir,
                     int32_t size, struct icon *out) {
    if (name[0] == '/') {
        return icon_load_file(name, size, out);
    }
    struct icon_match best = {.score = -1};
    if (extra_dir != nullptr && extra_dir[0] != '\0') {
        icon_search(extra_dir, name, 0, size, 3, &best);
    }
    for (int i = 0; i < t->dir_count && best.score < 0; i++) {
        icon_search(t->dirs[i], name, 0, size, 2, &best);
    }
    return best.score >= 0 && icon_load_file(best.path, size, out);
}

#else

bool icon_theme_load([[maybe_unused]] const struct icon_theme *t,
                     [[maybe_unused]] const char *name, [[maybe_unused]] const char *extra_dir,
                     [[maybe_unused]] int32_t size, [[maybe_unused]] struct icon *out) {
    return false; // built without gdk-pixbuf
}

#endif

void icon_theme_finish(struct icon_theme *t) {
    for (int i = 0; i < t->dir_count; i++) {
        free(t->dirs[i]);
    }
    *t = (struct icon_theme){};
}

/* ---------- apps ---------- */

/* Icon= and StartupWMClass= of a .desktop file's [Desktop Entry]; false if it has no Icon. */
static bool read_desktop(const char *path, char *icon, size_t icon_size, char *wm_class,
                         size_t wm_class_size) {
    icon[0] = '\0';
    wm_class[0] = '\0';
    FILE *f = fopen(path, "r");
    if (f == nullptr) {
        return false;
    }
    char line[1024];
    bool in_entry = false;
    while (fgets(line, sizeof(line), f) != nullptr) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '[') {
            in_entry = strcmp(line, "[Desktop Entry]") == 0;
            continue;
        }
        if (!in_entry) {
            continue;
        }
        if (strncmp(line, "Icon=", 5) == 0) {
            snprintf(icon, icon_size, "%s", line + 5);
        } else if (strncmp(line, "StartupWMClass=", 15) == 0) {
            snprintf(wm_class, wm_class_size, "%s", line + 15);
        }
    }
    fclose(f);
    return icon[0] != '\0';
}

bool desktop_file_for_app(const char *app_id, char *path, size_t path_size) {
    if (app_id == nullptr || app_id[0] == '\0' || path_size < PATH_MAX) {
        return false;
    }
    char dirs[16][PATH_MAX];
    int count = xdg_data_subdirs("applications", nullptr, dirs, 16);
    char lower[256];
    snprintf(lower, sizeof(lower), "%s", app_id);
    str_lower(lower);
    char icon[PATH_MAX], wm_class[1024]; // as long as read_desktop's lines
    const char *names[] = {app_id, lower};
    for (int d = 0; d < count; d++) {
        for (int i = 0; i < 2; i++) {
            if (path_fmt(path, "%s/%s.desktop", dirs[d], names[i]) && access(path, R_OK) == 0) {
                return true;
            }
        }
    }
    for (int d = 0; d < count; d++) {
        DIR *dir = opendir(dirs[d]);
        if (dir == nullptr) {
            continue;
        }
        struct dirent *e;
        bool found = false;
        while (!found && (e = readdir(dir)) != nullptr) {
            size_t len = strlen(e->d_name);
            if (len < 9 || strcmp(e->d_name + len - 8, ".desktop") != 0 ||
                !path_fmt(path, "%s/%s", dirs[d], e->d_name)) {
                continue;
            }
            read_desktop(path, icon, sizeof(icon), wm_class, sizeof(wm_class));
            found = strcasecmp(wm_class, app_id) == 0;
        }
        closedir(dir);
        if (found) {
            return true;
        }
    }
    path[0] = '\0';
    return false;
}

/* The Icon of the .desktop file for app_id. */
static bool desktop_icon(const char *app_id, char *icon, size_t icon_size) {
    char path[PATH_MAX], wm_class[1024];
    icon[0] = '\0';
    return desktop_file_for_app(app_id, path, sizeof(path)) &&
           read_desktop(path, icon, icon_size, wm_class, sizeof(wm_class));
}

bool icon_for_app(const struct icon_theme *theme, const char *app_id, int32_t size,
                  struct icon *out) {
    if (app_id == nullptr || app_id[0] == '\0') {
        return false;
    }
    char name[PATH_MAX];
    if (desktop_icon(app_id, name, sizeof(name)) && icon_theme_load(theme, name, nullptr, size, out)) {
        return true;
    }
    if (icon_theme_load(theme, app_id, nullptr, size, out)) {
        return true;
    }
    snprintf(name, sizeof(name), "%s", app_id);
    str_lower(name);
    return icon_theme_load(theme, name, nullptr, size, out);
}
