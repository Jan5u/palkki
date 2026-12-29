#define _GNU_SOURCE
#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void config_defaults(struct palkki_config *cfg) {
    *cfg = (struct palkki_config){
        .all_monitors = true,
        .all_windows = true,
        .current_workspace = true,
        .workspaces = true,
        .thumbnails = true,
        .blur = true,
        .calendar_transparency = true,
        .wifi_transparency = true,
        .wifi = true,
        .battery = true,
        .battery_warn_low = 20,
        .battery_warn_critical = 5,
        .battery_warn_high = 90,
        .battery_notify_full = true,
        .battery_sounds = true,
        .audio = true,
        .volume_osd = true,
        .audio_transparency = true,
        .brightness = true,
        .brightness_osd = true,
        .menu_transparency = true,
        .menu_opacity = -1,
        .thumbnail_transparency = true,
        .background = 0xff000000,
        .border = 0xff89b4fa,
        .show_border = false,
        .accent = 0xff89b4fa,
        .underline = 0xff89b4fa,
        .show_underline = true,
        .button = 0xff313244,
        .button_active = 0xff45475a,
        .text = 0xffcdd6f4,
        .text_dim = 0xff7f849c,
    };
    snprintf(cfg->wallpaper_command, sizeof(cfg->wallpaper_command), "%s",
             CONFIG_DEFAULT_WALLPAPER_COMMAND);
    snprintf(cfg->battery_sound_low, PATH_MAX, "%s", CONFIG_SOUND_LOW);
    snprintf(cfg->battery_sound_critical, PATH_MAX, "%s", CONFIG_SOUND_LOW);
    const char *charged = access(CONFIG_SOUND_CHARGED, R_OK) == 0 ? CONFIG_SOUND_CHARGED
                                                                  : CONFIG_SOUND_CHARGED_FALLBACK;
    snprintf(cfg->battery_sound_high, PATH_MAX, "%s", charged);
    snprintf(cfg->battery_sound_full, PATH_MAX, "%s", charged);
    snprintf(cfg->battery_sound_plug, PATH_MAX, "%s",
             access(CONFIG_SOUND_PLUG, R_OK) == 0 ? CONFIG_SOUND_PLUG : CONFIG_SOUND_PLUG_FALLBACK);
    snprintf(cfg->battery_sound_unplug, PATH_MAX, "%s",
             access(CONFIG_SOUND_UNPLUG, R_OK) == 0 ? CONFIG_SOUND_UNPLUG
                                                    : CONFIG_SOUND_UNPLUG_FALLBACK);
}

bool config_wants_monitor(const struct palkki_config *cfg, const char *name) {
    if (cfg->all_monitors) {
        return true;
    }
    if (name == nullptr) {
        return false;
    }
    for (int i = 0; i < cfg->monitor_count; i++) {
        if (strcmp(cfg->monitors[i], name) == 0) {
            return true;
        }
    }
    return false;
}

/* "all", or names separated by spaces/commas; a # comment may follow. */
static bool parse_monitors(char *value, struct palkki_config *cfg, const char *path, int lineno) {
    char *hash = strchr(value, '#');
    if (hash != nullptr) {
        *hash = '\0';
    }
    bool all = false;
    int count = 0;
    char names[CONFIG_MAX_MONITORS][64];
    for (char *tok = strtok(value, " \t,"); tok != nullptr; tok = strtok(nullptr, " \t,")) {
        if (strcmp(tok, "all") == 0) {
            all = true;
        } else if (count == CONFIG_MAX_MONITORS || strlen(tok) >= sizeof(names[0])) {
            fprintf(stderr, "palkki: %s:%d: monitors: too many or too long names\n", path, lineno);
            return false;
        } else {
            snprintf(names[count++], sizeof(names[0]), "%s", tok);
        }
    }
    if (!all && count == 0) {
        fprintf(stderr, "palkki: %s:%d: monitors: expected all or monitor names\n", path, lineno);
        return false;
    }
    cfg->all_monitors = all;
    cfg->monitor_count = all ? 0 : count;
    memcpy(cfg->monitors, names, sizeof(names));
    return true;
}

bool config_paths(char file[PATH_MAX], char dir[PATH_MAX]) {
    const char *config = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    int n;
    if (config != nullptr && config[0] == '/') {
        n = snprintf(dir, PATH_MAX, "%s/palkki", config);
    } else if (home != nullptr && home[0] != '\0') {
        n = snprintf(dir, PATH_MAX, "%s/.config/palkki", home);
    } else {
        return false;
    }
    if (n < 0 || n >= PATH_MAX) {
        return false;
    }
    n = snprintf(file, PATH_MAX, "%s/config", dir);
    return n >= 0 && n < PATH_MAX;
}

/* "#rrggbb" -> 0xffrrggbb; with allow_alpha also "#rrggbbaa" -> 0xaarrggbb */
static bool parse_color(const char *s, uint32_t *out, bool allow_alpha) {
    size_t len = strlen(s);
    if (s[0] != '#' || (len != 7 && !(allow_alpha && len == 9))) {
        return false;
    }
    for (size_t i = 1; i < len; i++) {
        if (!isxdigit((unsigned char)s[i])) {
            return false;
        }
    }
    uint32_t v = (uint32_t)strtoul(s + 1, nullptr, 16);
    *out = len == 7 ? 0xff000000 | v : (v & 0xff) << 24 | v >> 8;
    return true;
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) {
        s++;
    }
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) {
        end--;
    }
    *end = '\0';
    return s;
}

/* The path of an include or a sound: `~/` is the home directory, a relative path is relative to the
 * directory of the file it is set in. False if it doesn't fit. */
static bool include_path(char out[PATH_MAX], const char *value, const char *from) {
    const char *home = getenv("HOME");
    int n;
    if (value[0] == '/') {
        n = snprintf(out, PATH_MAX, "%s", value);
    } else if (value[0] == '~' && value[1] == '/' && home != nullptr) {
        n = snprintf(out, PATH_MAX, "%s%s", home, value + 1);
    } else {
        const char *slash = strrchr(from, '/');
        int dir_len = slash != nullptr ? (int)(slash - from) : 1;
        n = snprintf(out, PATH_MAX, "%.*s/%s", dir_len, slash != nullptr ? from : ".", value);
    }
    return n >= 0 && n < PATH_MAX;
}

/* `battery_sound_* = path`, or none. A file that can't be read is reported and not used. */
static void parse_sound(char *value, char out[PATH_MAX], const char *key, const char *path,
                        int lineno) {
    char *hash = strchr(value, '#');
    if (hash != nullptr) {
        *hash = '\0';
    }
    value = trim(value);
    char file[PATH_MAX];
    if (*value == '\0') {
        fprintf(stderr, "palkki: %s:%d: %s: expected a sound file or none\n", path, lineno, key);
    } else if (strcmp(value, "none") == 0) {
        out[0] = '\0';
    } else if (!include_path(file, value, path)) {
        fprintf(stderr, "palkki: %s:%d: %s: path too long\n", path, lineno, key);
    } else if (access(file, R_OK) != 0) {
        fprintf(stderr, "palkki: %s:%d: %s: can't read %s: %s\n", path, lineno, key, file,
                strerror(errno));
    } else {
        memcpy(out, file, PATH_MAX);
    }
}

static void load_file(struct palkki_config *cfg, const char *path, int depth, bool *underline_set);

/* `include = path`: that file's settings, read in place of the line. */
static void parse_include(char *value, struct palkki_config *cfg, const char *path, int lineno,
                          int depth, bool *underline_set) {
    char *hash = strchr(value, '#');
    if (hash != nullptr) {
        *hash = '\0';
    }
    value = trim(value);
    char file[PATH_MAX];
    if (*value == '\0') {
        fprintf(stderr, "palkki: %s:%d: include: expected a file\n", path, lineno);
    } else if (!include_path(file, value, path)) {
        fprintf(stderr, "palkki: %s:%d: include: path too long\n", path, lineno);
    } else if (depth >= CONFIG_MAX_INCLUDE_DEPTH) {
        fprintf(stderr, "palkki: %s:%d: include: nested too deep\n", path, lineno);
    } else {
        if (cfg->include_count < CONFIG_MAX_INCLUDES) {
            memcpy(cfg->includes[cfg->include_count++], file, PATH_MAX);
        }
        load_file(cfg, file, depth + 1, underline_set);
    }
}

/* The config's own `matugen` setting (the last valid one), read ahead of the rest because its
 * colour file goes first. Bad values are reported by load_file. */
static bool matugen_wanted(const char *path) {
    FILE *f = fopen(path, "r");
    if (f == nullptr) {
        return false;
    }
    bool on = false;
    char *line = nullptr;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        char *eq = strchr(line, '=');
        if (eq == nullptr) {
            continue;
        }
        *eq = '\0';
        if (strcmp(trim(line), "matugen") != 0) {
            continue;
        }
        char *value = trim(eq + 1);
        value[strcspn(value, " \t#")] = '\0';
        if (strcmp(value, "on") == 0 || strcmp(value, "off") == 0) {
            on = strcmp(value, "on") == 0;
        }
    }
    free(line);
    fclose(f);
    return on;
}

void config_load(struct palkki_config *cfg, const char *path) {
    config_defaults(cfg);
    bool underline_set = false; // else the underline follows accent
    if (matugen_wanted(path)) {
        // first, so every colour the config itself sets overrides matugen's
        char colors[PATH_MAX];
        if (include_path(colors, CONFIG_MATUGEN_COLORS, path)) {
            if (cfg->include_count < CONFIG_MAX_INCLUDES) {
                memcpy(cfg->includes[cfg->include_count++], colors, PATH_MAX);
            }
            load_file(cfg, colors, 1, &underline_set);
        }
    }
    load_file(cfg, path, 0, &underline_set);
    if (!underline_set) {
        cfg->underline = cfg->accent;
    }
}

static void load_file(struct palkki_config *cfg, const char *path, int depth, bool *underline_set) {
    FILE *f = fopen(path, "r");
    if (f == nullptr) {
        // a missing config means defaults; a missing include (matugen not run yet) is worth a word
        if (errno != ENOENT || depth > 0) {
            fprintf(stderr, "palkki: %s: %s\n", path, strerror(errno));
        }
        return;
    }

    struct {
        const char *key;
        uint32_t *color;
        bool alpha; // #rrggbbaa allowed
    } colors[] = {
        {"background", &cfg->background, true},
        {"accent", &cfg->accent, false},
        {"button", &cfg->button, false},
        {"button_active", &cfg->button_active, false},
        {"text", &cfg->text, false},
        {"text_dim", &cfg->text_dim, false},
    };

    // `key = on|off` settings (`windows` says all or monitor, `window_workspaces` current or all)
    struct {
        const char *key;
        bool *value;
        const char *on, *off;
    } switches[] = {
        {"thumbnails", &cfg->thumbnails, "on", "off"},
        {"blur", &cfg->blur, "on", "off"},
        {"calendar_transparency", &cfg->calendar_transparency, "on", "off"},
        {"wifi_transparency", &cfg->wifi_transparency, "on", "off"},
        {"wifi", &cfg->wifi, "on", "off"},
        {"battery", &cfg->battery, "on", "off"},
        {"battery_notify_full", &cfg->battery_notify_full, "on", "off"},
        {"battery_sounds", &cfg->battery_sounds, "on", "off"},
        {"audio", &cfg->audio, "on", "off"},
        {"volume_osd", &cfg->volume_osd, "on", "off"},
        {"audio_transparency", &cfg->audio_transparency, "on", "off"},
        {"brightness", &cfg->brightness, "on", "off"},
        {"brightness_osd", &cfg->brightness_osd, "on", "off"},
        {"menu_transparency", &cfg->menu_transparency, "on", "off"},
        {"thumbnail_transparency", &cfg->thumbnail_transparency, "on", "off"},
        {"windows", &cfg->all_windows, "all", "monitor"},
        {"window_workspaces", &cfg->current_workspace, "current", "all"},
        {"workspaces", &cfg->workspaces, "on", "off"},
        {"matugen", &cfg->matugen, "on", "off"},
    };

    // whole numbers from 0 to 100
    struct {
        const char *key;
        int *value;
    } numbers[] = {
        {"corner_radius", &cfg->corner_radius},
        {"menu_opacity", &cfg->menu_opacity},
        {"battery_warn_low", &cfg->battery_warn_low},
        {"battery_warn_critical", &cfg->battery_warn_critical},
        {"battery_warn_high", &cfg->battery_warn_high},
    };

    // sound files, or none
    struct {
        const char *key;
        char *file; // PATH_MAX
    } sounds[] = {
        {"battery_sound_low", cfg->battery_sound_low},
        {"battery_sound_critical", cfg->battery_sound_critical},
        {"battery_sound_high", cfg->battery_sound_high},
        {"battery_sound_full", cfg->battery_sound_full},
        {"battery_sound_plug", cfg->battery_sound_plug},
        {"battery_sound_unplug", cfg->battery_sound_unplug},
    };

    // lines drawn in a colour, or not at all with `none`
    struct {
        const char *key;
        uint32_t *color;
        bool *show;
    } lines[] = {
        {"underline", &cfg->underline, &cfg->show_underline},
        {"border", &cfg->border, &cfg->show_border},
    };

    char *line = nullptr;
    size_t cap = 0;
    int lineno = 0;
    while (getline(&line, &cap, f) > 0) {
        lineno++;
        char *s = trim(line);
        if (*s == '\0' || *s == '#') {
            continue;
        }
        char *eq = strchr(s, '=');
        if (eq == nullptr) {
            fprintf(stderr, "palkki: %s:%d: expected `key = value`\n", path, lineno);
            continue;
        }
        *eq = '\0';
        const char *key = trim(s);
        if (strcmp(key, "monitors") == 0) {
            parse_monitors(eq + 1, cfg, path, lineno); // a list: more than one word
            continue;
        }
        if (strcmp(key, "wallpaper_command") == 0) {
            // a shell command: the whole rest of the line, `#` included
            const char *cmd = trim(eq + 1);
            if (*cmd == '\0') {
                fprintf(stderr, "palkki: %s:%d: wallpaper_command: expected a command or none\n",
                        path, lineno);
            } else if (strlen(cmd) >= sizeof(cfg->wallpaper_command)) {
                fprintf(stderr, "palkki: %s:%d: wallpaper_command: too long\n", path, lineno);
            } else {
                snprintf(cfg->wallpaper_command, sizeof(cfg->wallpaper_command), "%s",
                         strcmp(cmd, "none") == 0 ? "" : cmd);
            }
            continue;
        }
        if (strcmp(key, "include") == 0) {
            parse_include(eq + 1, cfg, path, lineno, depth, underline_set);
            continue;
        }
        bool is_sound = false;
        for (size_t i = 0; !is_sound && i < sizeof(sounds) / sizeof(sounds[0]); i++) {
            if (strcmp(key, sounds[i].key) == 0) {
                is_sound = true; // a path: may have spaces
                parse_sound(eq + 1, sounds[i].file, key, path, lineno);
            }
        }
        if (is_sound) {
            continue;
        }
        // the value is one word; a # comment may follow it
        char *value = eq + 1;
        while (isspace((unsigned char)*value)) {
            value++;
        }
        char *rest = value;
        while (*rest != '\0' && !isspace((unsigned char)*rest)) {
            rest++;
        }
        if (*rest != '\0') {
            *rest++ = '\0';
            while (isspace((unsigned char)*rest)) {
                rest++;
            }
            if (*rest != '\0' && *rest != '#') {
                fprintf(stderr, "palkki: %s:%d: %s: unexpected `%s` after the value\n", path,
                        lineno, key, rest);
                continue;
            }
        }

        bool known = false;
        for (size_t i = 0; !known && i < sizeof(numbers) / sizeof(numbers[0]); i++) {
            if (strcmp(key, numbers[i].key) != 0) {
                continue;
            }
            known = true;
            char *end;
            errno = 0;
            long n = strtol(value, &end, 10);
            if (errno != 0 || end == value || *end != '\0' || n < 0 || n > 100) {
                fprintf(stderr, "palkki: %s:%d: %s: expected 0 to 100, got `%s`\n", path, lineno,
                        key, value);
            } else {
                *numbers[i].value = (int)n;
            }
        }
        for (size_t i = 0; !known && i < sizeof(switches) / sizeof(switches[0]); i++) {
            if (strcmp(key, switches[i].key) != 0) {
                continue;
            }
            known = true;
            if (strcmp(value, switches[i].on) == 0 || strcmp(value, switches[i].off) == 0) {
                *switches[i].value = strcmp(value, switches[i].on) == 0;
            } else {
                fprintf(stderr, "palkki: %s:%d: %s: expected %s or %s, got `%s`\n", path, lineno,
                        key, switches[i].on, switches[i].off, value);
            }
        }
        for (size_t i = 0; !known && i < sizeof(lines) / sizeof(lines[0]); i++) {
            if (strcmp(key, lines[i].key) != 0) {
                continue;
            }
            known = true;
            if (strcmp(value, "none") == 0) {
                *lines[i].show = false;
            } else if (parse_color(value, lines[i].color, false)) {
                *lines[i].show = true;
            } else {
                fprintf(stderr, "palkki: %s:%d: %s: expected #rrggbb or none, got `%s`\n", path,
                        lineno, key, value);
                continue;
            }
            *underline_set = *underline_set || lines[i].color == &cfg->underline;
        }
        // title bar colours: read by the palkki-titlebars Hyprland plugin, only checked here
        static const char *const titlebar_keys[] = {
            "titlebar",       "titlebar_inactive", "titlebar_text",     "titlebar_text_inactive",
            "titlebar_close", "titlebar_maximize", "titlebar_minimize",
        };
        for (size_t i = 0; !known && i < sizeof(titlebar_keys) / sizeof(titlebar_keys[0]); i++) {
            uint32_t unused;
            if (strcmp(key, titlebar_keys[i]) == 0) {
                known = true;
                if (!parse_color(value, &unused, false)) {
                    fprintf(stderr, "palkki: %s:%d: %s: expected #rrggbb, got `%s`\n", path, lineno,
                            key, value);
                }
                break;
            }
        }
        for (size_t i = 0; !known && i < sizeof(colors) / sizeof(colors[0]); i++) {
            if (strcmp(key, colors[i].key) == 0) {
                known = true;
                if (!parse_color(value, colors[i].color, colors[i].alpha)) {
                    fprintf(stderr, "palkki: %s:%d: %s: expected #rrggbb%s, got `%s`\n", path,
                            lineno, key, colors[i].alpha ? " or #rrggbbaa" : "", value);
                }
                break;
            }
        }
        if (!known) {
            fprintf(stderr, "palkki: %s:%d: unknown setting `%s`\n", path, lineno, key);
        }
    }
    free(line);
    fclose(f);
}
