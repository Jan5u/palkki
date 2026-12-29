#pragma once

#include <limits.h>
#include <stdint.h>

/*
 * User settings from $XDG_CONFIG_HOME/palkki/config (default ~/.config/palkki/config):
 * `key = value` lines, `#` starts a comment. Colors are #rrggbb (`background` may be #rrggbbaa);
 * `monitors` is `all` or output names separated by spaces or commas; `windows` is `all` (default)
 * or `monitor`; `window_workspaces` is `current` (default) or `all`; `workspaces`, `thumbnails`, `blur`, `calendar_transparency`, `menu_transparency`,
 * `thumbnail_transparency`, `wifi`, `wifi_transparency`, `audio`, `volume_osd`,
 * `audio_transparency`, `brightness`, `brightness_osd`, `battery`, `battery_notify_full` and
 * `battery_sounds` are `on` (default) or `off`; `battery_sound_low`, `battery_sound_critical`,
 * `battery_sound_high`, `battery_sound_full`, `battery_sound_plug` and `battery_sound_unplug` are
 * sound files (paths as `include`'s) or `none`; `corner_radius` (pixels), `battery_warn_low`,
 * `battery_warn_critical`, `battery_warn_high` and `menu_opacity` (percent) are whole numbers from
 * 0 to 100.
 * `wallpaper_command` is a shell command, the rest of the line, that gets the chosen image as "$1"
 * (`none`: no "Change wallpaper…" row). `matugen = on` (default off) reads the matugen colour file
 * `colors` beside the config before the config's own lines, wherever in the config the switch
 * stands, and runs CONFIG_MATUGEN_COMMAND after wallpaper_command; it counts only in the config
 * itself, not in an included file. `include = path` reads another file in place of the line (`~/`
 * is home, a relative path is relative to the including file), so a generated colour file (matugen)
 * can sit beside hand-written settings; later lines win. The `titlebar_*` colors belong to the
 * palkki-titlebars Hyprland plugin, which reads this file too; here they are only checked. Unknown
 * keys and bad values are reported on stderr and leave the default in place. A missing file means
 * all defaults.
 */

constexpr int CONFIG_MAX_MONITORS = 16;
constexpr int CONFIG_MAX_INCLUDES = 8;
constexpr int CONFIG_MAX_INCLUDE_DEPTH = 4; // include in an include in ...: stops loops
constexpr int CONFIG_MAX_COMMAND = 1024;

/* `wallpaper_command`'s default: start swaybg on the new image, then stop the old one once the
 * new one has had time to draw, so the screen never goes black in between. */
constexpr char CONFIG_DEFAULT_WALLPAPER_COMMAND[] =
    "old=$(pgrep -x -u \"$(id -u)\" swaybg); swaybg -i \"$1\" -m fill & sleep 1; "
    "[ -n \"$old\" ] && kill $old";

/* What `matugen = on` runs after wallpaper_command, with the image as "$1". matugen 4 asks which
 * of the image's colours to use unless --prefer picks one; saturation follows the wallpaper best. */
constexpr char CONFIG_MATUGEN_COMMAND[] = "matugen image \"$1\" --prefer saturation >/dev/null";

/* The battery notifications' default sounds, from sound-theme-freedesktop; the charger's and those
 * of a charged battery (high and full) are from ocean-sound-theme when that is installed. */
constexpr char CONFIG_SOUND_LOW[] = "/usr/share/sounds/freedesktop/stereo/dialog-warning.oga";
constexpr char CONFIG_SOUND_CHARGED[] = "/usr/share/sounds/ocean/stereo/battery-full.oga";
constexpr char CONFIG_SOUND_CHARGED_FALLBACK[] =
    "/usr/share/sounds/freedesktop/stereo/complete.oga";
constexpr char CONFIG_SOUND_PLUG[] = "/usr/share/sounds/ocean/stereo/power-plug.oga";
constexpr char CONFIG_SOUND_PLUG_FALLBACK[] =
    "/usr/share/sounds/freedesktop/stereo/power-plug.oga";
constexpr char CONFIG_SOUND_UNPLUG[] = "/usr/share/sounds/ocean/stereo/power-unplug.oga";
constexpr char CONFIG_SOUND_UNPLUG_FALLBACK[] =
    "/usr/share/sounds/freedesktop/stereo/power-unplug.oga";

/* The matugen colour file, in the config's directory, that `matugen = on` reads. */
constexpr char CONFIG_MATUGEN_COLORS[] = "colors";

struct palkki_config {
    // monitors that get a bar: every one when all_monitors, else these output names
    bool all_monitors;
    char monitors[CONFIG_MAX_MONITORS][64];
    int monitor_count;
    // each bar lists every window, not only those on its own monitor (`windows = all`)
    bool all_windows;
    // only the windows on a workspace being shown (`window_workspaces = current`, the default)
    bool current_workspace;
    // the workspaces' numbers left of the tray (`workspaces = on`, the default)
    bool workspaces;
    // hovering a window button shows a live preview (`thumbnails = on`, the default)
    bool thumbnails;
    // blur what is behind a translucent bar (ext-background-effect-v1; `blur = on`, the default)
    bool blur;
    // the clock's calendar is as translucent as `background` (`calendar_transparency = on`, the
    // default); off makes it opaque
    bool calendar_transparency;
    // the Wi-Fi panel likewise (`wifi_transparency = on`, the default)
    bool wifi_transparency;
    // the Wi-Fi icon and panel, and palkki as NetworkManager's secret agent (`wifi = on`, the
    // default); off drops the system bus connection
    bool wifi;
    // the battery icon, its popup and its notifications, when there is a battery
    // (`battery = on`, the default)
    bool battery;
    // the charge, in percent, that each low battery notification is sent at (`battery_warn_low`,
    // default 20; `battery_warn_critical`, default 5); 0: not sent
    int battery_warn_low;
    int battery_warn_critical;
    // while charging, the charge to unplug at to spare the battery (`battery_warn_high`, default
    // 90); 0: not sent
    int battery_warn_high;
    // a notification when the battery is fully charged (`battery_notify_full = on`, the default)
    bool battery_notify_full;
    // those notifications play a sound (`battery_sounds = on`, the default)
    bool battery_sounds;
    // the sound file of each: low, critical, high, full and when the charger is plugged in or out;
    // empty (`none`) for a silent one
    char battery_sound_low[PATH_MAX];
    char battery_sound_critical[PATH_MAX];
    char battery_sound_high[PATH_MAX];
    char battery_sound_full[PATH_MAX];
    char battery_sound_plug[PATH_MAX];
    char battery_sound_unplug[PATH_MAX];
    // the speaker icon, its panel and scrolling it (`audio = on`, the default); off drops the
    // PipeWire connection
    bool audio;
    // a popup shows the volume for a moment when it changes (`volume_osd = on`, the default)
    bool volume_osd;
    // the audio panel and the volume and brightness popups are as translucent as the bar
    // (`audio_transparency = on`, the default)
    bool audio_transparency;
    // the brightness icon, its panel and scrolling it, when the screen has a backlight
    // (`brightness = on`, the default)
    bool brightness;
    // a popup shows the brightness for a moment when it changes (`brightness_osd = on`, the
    // default)
    bool brightness_osd;
    // menus, the battery popup, the brightness panel and the window thumbnail likewise
    // (`menu_transparency`, `thumbnail_transparency`)
    bool menu_transparency;
    // translucent menus' opacity in percent (`menu_opacity`); -1: background's own alpha
    int menu_opacity;
    bool thumbnail_transparency;
    // rounds the corners of menus, the calendar and the thumbnail, in pixels (`corner_radius`,
    // default 0)
    int corner_radius;

    uint32_t background;    // the bar, menus, thumbnail; #rrggbbaa makes the bar translucent
    uint32_t border;        // line along the bar's top edge
    bool show_border;       // `border = none` turns that line off
    uint32_t accent;        // menu check marks; the underline too unless `underline` is set
    uint32_t underline;     // under the focused window's button
    bool show_underline;    // `underline = none` turns it off
    uint32_t button;        // menu separators
    uint32_t button_active; // hovered menu row
    uint32_t text;
    uint32_t text_dim; // minimized windows, disabled menu rows

    // shell command that sets the wallpaper to "$1", run after "Change wallpaper…" in the bar's
    // menu; empty (`wallpaper_command = none`) leaves that row out
    char wallpaper_command[CONFIG_MAX_COMMAND];
    // colours from matugen (`matugen = on`): the colour file is read first, and "Change
    // wallpaper…" runs matugen on the new image
    bool matugen;

    // the files `include` read (or tried to), so they are watched like the config itself
    char includes[CONFIG_MAX_INCLUDES][PATH_MAX];
    int include_count;
};

void config_defaults(struct palkki_config *cfg);

/* Whether the monitor with this output name (nullptr if unknown) gets a bar. */
bool config_wants_monitor(const struct palkki_config *cfg, const char *name);

/* The config file's path and its directory; false if neither XDG_CONFIG_HOME nor HOME is set. */
bool config_paths(char file[PATH_MAX], char dir[PATH_MAX]);

/* Defaults, then whatever the file sets. */
void config_load(struct palkki_config *cfg, const char *path);
