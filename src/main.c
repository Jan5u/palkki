#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <linux/input-event-codes.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "apps.h"
#include "audio.h"
#include "battery.h"
#include "brightness.h"
#include "calendar.h"
#include "config.h"
#include "cursor-shape-v1-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "hypr.h"
#include "hyprland-toplevel-export-v1-client-protocol.h"
#include "hyprland-toplevel-mapping-v1-client-protocol.h"
#include "icons.h"
#include "pins.h"
#include "portal.h"
#include "render.h"
#include "tray.h"
#include "util.h"
#include "wifi.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

constexpr uint32_t BAR_HEIGHT = 32;
constexpr uint32_t FONT_SIZE = 13;
constexpr uint32_t FONT_SIZE_SMALL = 11; // the calendar's week numbers
constexpr char FONT_PATTERN[] = "sans-serif";

constexpr int32_t PAD = 4;           // around the edges; window buttons sit side by side
constexpr int32_t BUTTON_MAX_W = 40; // window buttons show the app's icon: about square
constexpr int32_t WINDOW_ICON_SIZE = 20;
constexpr uint32_t MINIMIZED_DIM = 150; // how far a minimized window's icon fades (0-255)
constexpr int32_t INDICATOR_H = 2;

constexpr char CLOCK_FORMAT[] = "%H:%M"; // strftime; the clock redraws on every minute
constexpr char CLOCK_DATE_FORMAT[] = "%x"; // under the time, LC_TIME's date (en_GB: 17/12/26)
constexpr int32_t CLOCK_PAD = 10;        // horizontal space on each side of the clock text

constexpr int32_t TRAY_ICON_SIZE = 18;
constexpr int32_t TRAY_SLOT_W = 26; // each tray icon's clickable cell
constexpr int32_t WORKSPACE_MIN_W = 22; // a workspace's cell: wide enough to click
constexpr int32_t WORKSPACE_MAX_W = 120;
constexpr int32_t WORKSPACE_PAD = 6; // on each side of its name
// where the plugin puts minimized windows (plugin/Minimize.cpp)
constexpr char MINIMIZED_WORKSPACE[] = "special:minimized";
constexpr int WORKSPACES_SHOWN = 32;         // per bar
constexpr double WORKSPACE_SCROLL_STEP = 30; // touchpad px per workspace
constexpr double DRAG_START = 5;    // px the pointer moves with the button down to start a drag

constexpr int MENU_MAX_DEPTH = 4; // tray menu plus nested submenus
constexpr int32_t MENU_PAD_Y = 4;
constexpr int32_t MENU_PAD_X = 12;
constexpr int32_t MENU_ROW_H = 26;
constexpr int32_t MENU_SEP_H = 9;
constexpr int32_t MENU_MARK_W = 20; // check/radio column, submenu arrow column
constexpr int32_t MENU_MIN_W = 140;
constexpr int32_t MENU_MAX_W = 420;
// menu node ids of a window button's own rows; the app's actions are 0, 1, ...
constexpr int32_t WINDOW_MENU_CLOSE = -1;
constexpr int32_t WINDOW_MENU_SEPARATOR = -2;
constexpr int32_t WINDOW_MENU_PIN = -3;
constexpr int32_t WINDOW_MENU_UNPIN = -4;
// rows of the power submenu (right click on the bar's empty space, then "Power")
enum power_row : int32_t { POWER_SLEEP, POWER_RESTART, POWER_SHUTDOWN, POWER_ROWS };
constexpr int32_t POWER_SUBMENU = -1;
constexpr int32_t MENU_WALLPAPER = -2; // "Change wallpaper…", above Power

constexpr int32_t CAL_PAD = 8;     // around the calendar's contents
constexpr int32_t CAL_CELL_W = 32; // a day, or a week number
constexpr int32_t CAL_CELL_H = 26;
constexpr int32_t CAL_HEADER_H = 30; // ‹ month year ›
constexpr int32_t CAL_WIDTH = 2 * CAL_PAD + 8 * CAL_CELL_W;
constexpr int32_t CAL_HEIGHT = 2 * CAL_PAD + CAL_HEADER_H + (1 + CALENDAR_ROWS) * CAL_CELL_H;
constexpr double CAL_SCROLL_STEP = 15; // touchpad: wl_pointer.axis units per month (a wheel
                                       // notch's worth; wheels count notches instead)

enum calendar_part : int32_t { CAL_NONE, CAL_PREV, CAL_TITLE, CAL_NEXT };

constexpr int32_t WIFI_SLOT_W = TRAY_SLOT_W; // the icon's cell, left of the clock
constexpr int32_t WIFI_ICON_SIZE = 22;       // the signal symbol in the panel's rows
constexpr int32_t WIFI_W = 340;              // the panel
constexpr int32_t WIFI_PAD = 8;
constexpr int32_t WIFI_HEADER_H = 34;
constexpr int32_t WIFI_STATUS_H = 20;
constexpr int32_t WIFI_ROW_H = 42;
constexpr int32_t WIFI_GAP = 6;
constexpr int32_t WIFI_BUTTON_H = 28;
constexpr int32_t WIFI_FIELD_H = 32;
constexpr int32_t WIFI_ERROR_H = 20;
constexpr int32_t WIFI_SWITCH_W = 38;
constexpr int32_t WIFI_SWITCH_H = 20;
constexpr int WIFI_VISIBLE_ROWS = 8;      // the list scrolls past this many rows' height
constexpr double WIFI_SPIN_PERIOD = 1.0; // seconds per turn of the rescan icon while scanning
constexpr double WIFI_SPIN_MAX = 15;     // stop spinning even if NM never reports the scan done
constexpr size_t WIFI_PASSWORD_MAX = 256; // bytes; WPA allows 63 characters

constexpr int32_t BATTERY_H = 12;       // the icon's body; its width fits "100" (battery_body_w)
constexpr int32_t BATTERY_TEXT_PAD = 2; // left and right of the number in it
// the notifications' icon: about twice the size they show it at, so it is sharp on scaled outputs
constexpr int32_t BATTERY_NOTIFY_W = 80;
constexpr int32_t BATTERY_NOTIFY_H = 44;
constexpr int32_t BATTERY_PAD = 4;      // left and right of the icon in its cell
constexpr uint32_t BATTERY_LOW_COLOR = 0xf38ba8; // titlebar_close's default
constexpr int32_t BATTERY_POPUP_PAD = 12;
constexpr int32_t BATTERY_TITLE_H = 24;
constexpr int32_t BATTERY_LINE_H = 20;
constexpr int32_t BATTERY_POPUP_W = 230;
constexpr int32_t BATTERY_POPUP_H = 2 * BATTERY_POPUP_PAD + BATTERY_TITLE_H + 2 * BATTERY_LINE_H;

constexpr int32_t AUDIO_SLOT_W = TRAY_SLOT_W; // the speaker's cell, left of the Wi-Fi icon
constexpr int AUDIO_STEP = 5;                 // percent points per wheel notch
constexpr double AUDIO_SCROLL_STEP = 3; // touchpad: wl_pointer.axis units per percent point (15
                                        // are a wheel notch's worth)
constexpr int32_t AUDIO_W = 340;        // the panel
constexpr int32_t AUDIO_PAD = 8;
constexpr int32_t AUDIO_MAX_H = 480;    // its contents scroll past this
constexpr int32_t AUDIO_HEADER_H = 28;  // a section's or an app's name
constexpr int32_t AUDIO_SLIDER_H = 32;  // the mute button and the track
constexpr int32_t AUDIO_DEVICE_H = 28;  // a device to pick
constexpr int32_t AUDIO_SEP_H = 13;     // between sections
constexpr int32_t AUDIO_MUTE_SIZE = 28; // also the column of app icons and device marks
constexpr int32_t AUDIO_TRACK_X = AUDIO_PAD + AUDIO_MUTE_SIZE + 14;
constexpr int32_t AUDIO_TRACK_W = AUDIO_W - AUDIO_PAD - 16 - AUDIO_TRACK_X;
constexpr int32_t BRIGHTNESS_SLOT_W = TRAY_SLOT_W; // the sun's cell, left of the speaker
constexpr int32_t BRIGHTNESS_W = 300;              // the panel
constexpr int32_t BRIGHTNESS_H = 48;
constexpr int32_t BRIGHTNESS_PAD = 16;
constexpr int32_t BRIGHTNESS_PERCENT_W = 44; // room for "100%", right of the track
constexpr int32_t BRIGHTNESS_TRACK_X = BRIGHTNESS_PAD + TRAY_ICON_SIZE + 14;
constexpr int32_t BRIGHTNESS_TRACK_W =
    BRIGHTNESS_W - BRIGHTNESS_PAD - BRIGHTNESS_PERCENT_W - 8 - BRIGHTNESS_TRACK_X;
constexpr int32_t OSD_W = 240; // the volume and brightness popup
constexpr int32_t OSD_H = 44;
constexpr int32_t OSD_MARGIN = 24;    // above the bar
constexpr int32_t OSD_PERCENT_W = 42; // room for "100%"
constexpr long OSD_SHOW_MS = 1500;    // after the last change
constexpr int KEY_REPEAT_MAX = 8; // repeats acted on per timer wakeup, if palkki fell behind

constexpr int32_t THUMB_MAX_W = 320; // captured window is scaled down to fit this box
constexpr int32_t THUMB_MAX_H = 200;
constexpr int32_t THUMB_PAD = 3; // around the image
constexpr int32_t THUMB_TITLE_H = 24; // the window title, above the image
constexpr int32_t THUMB_TITLE_PAD = 6; // left and right of the title
constexpr int32_t THUMB_MIN_W = 160; // wide enough for some of the title over a narrow window
constexpr int32_t THUMB_GAP = 4; // between bar and thumbnail; transparent, but part of it, so the
                                 // pointer goes from button to thumbnail without leaving palkki

constexpr int THUMB_CAPTURE_RETRIES = 5; // failed captures in a row before giving up
constexpr int BUFFER_COUNT = 2;

/* palkki's exit status. The numbers stay as they are: 5 was a surface error, no longer used. */
enum palkki_err {
    PALKKI_OK = 0,
    PALKKI_ERR_NO_WL_DISPLAY = 1,
    PALKKI_ERR_NO_WL_REGISTRY = 2,
    PALKKI_ERR_WL_DISPLAY_ROUNDTRIP = 3,
    PALKKI_ERR_MISSING_GLOBALS = 4,
    PALKKI_ERR_BUFFER = 6,
    PALKKI_ERR_FONT = 7,
};

struct palkki_buffer {
    struct wl_buffer *wl_buffer;
    uint32_t *pixels;
    size_t size;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    bool busy; // held by the compositor until wl_buffer.release
};

struct palkki;

/* A monitor, as wl_output tells it. */
struct output {
    struct wl_list link; // palkki.outputs
    struct palkki *p;
    struct wl_output *wl_output;
    uint32_t global; // registry name
    char *name;      // "DP-2"; nullptr until wl_output.name (v4) arrives
    bool ready;      // its first wl_output.done arrived
    struct bar *bar; // nullptr if the config gives this monitor no bar
};

/* One bar: a layer surface along the bottom of one monitor. */
struct bar {
    struct wl_list link; // palkki.bars
    struct palkki *p;
    struct output *output;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wl_callback *frame_callback;
    struct ext_background_effect_surface_v1 *effect; // nullptr until a blur region is first set
    int32_t blur_width; // width of the blur region last set, 0 for none, -1 to set it again
    struct palkki_buffer buffers[BUFFER_COUNT];
    uint32_t width;
    uint32_t height;
    bool configured;
    bool dirty;
};

/* An app's icon, looked up once per app id and kept until exit. */
struct app_icon {
    struct wl_list link; // palkki.app_icons
    char *app_id;
    struct icon icon; // pixels == nullptr: the app has none
};

struct toplevel {
    struct wl_list link; // palkki.toplevels
    struct palkki *p;
    struct zwlr_foreign_toplevel_handle_v1 *handle;
    char *title;
    char *app_id;
    bool activated;
    bool minimized;           // as the compositor reports it (Hyprland never does)
    bool minimized_by_us;     // palkki minimized it and it hasn't been activated since, or it is
                              // where the plugin keeps minimized windows
    struct app_icon *icon;    // for app_id; nullptr until the app id is known
    struct wl_output *output; // the monitor it is on; nullptr until the compositor says
    struct hyprland_toplevel_window_mapping_handle_v1 *mapping; // asking for address
    uint64_t address;                                           // Hyprland's; 0 until known
    char *workspace; // the workspace it is on, or was minimized from; nullptr if not known
    bool pinned;     // on every workspace
};

/* The workspaces of one monitor (Hyprland's groups; the protocol allows several monitors). */
struct workspace_group {
    struct wl_list link; // palkki.workspace_groups
    struct palkki *p;
    struct ext_workspace_group_handle_v1 *handle;
    struct wl_output *outputs[CONFIG_MAX_MONITORS];
    int output_count;
};

struct workspace {
    struct wl_list link; // palkki.workspaces
    struct palkki *p;
    struct ext_workspace_handle_v1 *handle;
    char *name;                    // a number, unless the user named it
    uint32_t state;                // ext_workspace_handle_v1.state bits; hidden: a special one
    bool state_fresh;              // state was sent since the last done
    struct workspace_group *group; // nullptr between monitors
};

/* The blur behind a translucent menu or thumbnail, which can change size and roundness. */
struct surface_blur {
    struct ext_background_effect_surface_v1 *effect; // nullptr until a blur region is first set
    int32_t w, h, r;                                 // the region last set; 0 wide: none
};

/* Live preview of the hovered window, shown in its own layer surface above its button. */
struct thumbnail {
    struct toplevel *toplevel; // hovered window, nullptr when nothing is hovered
    struct bar *bar;           // the bar it shows over
    int32_t anchor_x;          // button rect in bar coordinates
    int32_t anchor_w;

    // capture loop
    struct hyprland_toplevel_export_frame_v1 *frame; // in-flight capture, one-shot
    struct palkki_buffer capture;                    // reused between frames
    uint32_t shm_format;
    uint32_t shm_width;
    uint32_t shm_height;
    uint32_t shm_stride;
    bool has_shm_info;
    bool y_invert;
    bool has_image; // at least one frame was captured
    int failures;   // captures failed in a row; reset by every frame that arrives

    // own layer surface (namespace "palkki-thumbnail") so Hyprland layer rules can target it
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    bool configured;
    uint32_t width; // fixed by the first frame
    uint32_t height;
    struct palkki_buffer buffers[BUFFER_COUNT];
    struct palkki_buffer *current; // latest rendered frame
    struct surface_blur blur;
};

/* One open menu or submenu level: an xdg_popup, the first one parented to the bar. */
struct menu_level {
    struct tray_menu_node *node; // its children are the rows
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_popup *popup;
    bool configured;
    int32_t width;
    int32_t height;
    bool marks;    // a row has a check/radio mark
    bool arrows;   // a row opens a submenu
    int32_t hover; // child index under the pointer, -1 if none
    struct palkki_buffer buffers[BUFFER_COUNT];
    struct surface_blur blur;
};

/* The calendar shown above the clock: an xdg_popup of the bar it was opened from. */
struct calendar_popup {
    bool open;
    struct bar *bar;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_popup *popup;
    bool configured;
    struct palkki_buffer buffers[BUFFER_COUNT];
    struct calendar_month shown;
    int first_wday; // the locale's, 0 = Sunday
    enum calendar_part hover;
    double scroll; // touchpad motion not yet turned into months
    struct ext_background_effect_surface_v1 *effect; // nullptr until a blur region is first set
    bool blurred;                                    // the blur region last set covers it
    int32_t blur_r;                                  // with corners this round
    bool closing; // a press outside it, which the grab sent here; popup_done follows
};

enum wifi_target {
    WT_NONE,
    WT_SWITCH,
    WT_RESCAN,
    WT_ROW,
    WT_CONNECT,
    WT_DISCONNECT,
    WT_FORGET,
    WT_FIELD,
    WT_SHOW,
    WT_CANCEL,
    WT_SUBMIT,
};

/* What is under the pointer: a target, and the network row it belongs to (an index into
 * wifi.networks; -1 for the panel's own controls, or a password asked for a network not in
 * the list). */
struct wifi_hit {
    enum wifi_target target;
    int row;
};

/* The Wi-Fi panel shown above its icon: an xdg_popup of the bar it was opened from. */
struct wifi_panel {
    bool open;
    struct bar *bar;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_popup *popup;
    bool configured;
    int32_t height; // fixed while it is open: rows must not move under the pointer
    struct palkki_buffer buffers[BUFFER_COUNT];
    struct surface_blur blur;
    // While a scan runs the rescan icon turns. Each frame repaints only its square and damages only
    // that, so palkki redraws, and Hyprland recomposites and re-blurs, a corner of the panel. The
    // rest of a buffer is kept from the last full draw: gen counts full draws, buffer_gen says which
    // one each buffer holds, and a buffer that is behind is copied from front once.
    struct palkki_buffer *front; // the buffer last presented
    uint32_t gen;
    uint32_t buffer_gen[BUFFER_COUNT];
    struct wl_callback *frame; // the next spin frame
    bool spinning;
    bool spin_timed_out;
    double spin_since; // CLOCK_MONOTONIC seconds
    bool closing; // a press outside it, which the grab sent here; popup_done follows
    struct wifi_hit hover;
    char *expanded;    // SSID of the row showing its buttons, or nullptr
    int32_t scroll;    // px the list is scrolled down
    bool reveal;       // scroll the password field into view at the next layout
    bool request_seen; // the pending password request was shown: closing the panel cancels it
    char password[WIFI_PASSWORD_MAX]; // NUL-terminated; wiped whenever it is dropped
    size_t password_len;
    bool show_password;
    bool password_selected; // Ctrl+A: the next character replaces it all, Backspace clears it
};

enum battery_power : int32_t {
    BATTERY_POWER_UNKNOWN,
    BATTERY_POWER_PLUGGED,
    BATTERY_POWER_UNPLUGGED,
};

enum battery_warning : int32_t { BATTERY_WARN_NONE, BATTERY_WARN_LOW, BATTERY_WARN_CRITICAL };

/* The battery's details shown above its icon: an xdg_popup of the bar it was opened from. */
struct battery_popup {
    bool open;
    struct bar *bar;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_popup *popup;
    bool configured;
    struct palkki_buffer buffers[BUFFER_COUNT];
    struct surface_blur blur;
    bool closing; // a press outside it, which the grab sent here; popup_done follows
};

enum audio_target {
    AT_NONE,
    AT_MUTE,
    AT_SLIDER,
    AT_DEVICE, // makes it the default
};

/* What is under the pointer in the audio panel. The device or app goes by its PipeWire id, not
 * its row: others come and go while the panel is open. */
struct audio_hit {
    enum audio_target target;
    uint32_t id;
};

struct audio_panel {
    bool open;
    struct bar *bar;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_popup *popup;
    bool configured;
    int32_t height; // fixed while it is open: rows must not move under the pointer
    struct palkki_buffer buffers[BUFFER_COUNT];
    struct surface_blur blur;
    struct wl_callback *frame; // a drawn frame not shown yet
    bool dirty;                // changed since: drawn again after it
    bool closing;              // a press outside it, which the grab sent here; popup_done follows
    struct audio_hit hover;
    int32_t scroll; // px the contents are scrolled down
    // The slider held down, 0 for none. Its knob follows the pointer: PipeWire's reports lag
    // behind, and would pull it back.
    uint32_t drag_id;
    int drag_percent;
};

/* The brightness slider above its icon: an xdg_popup of the bar it was opened from. */
struct brightness_panel {
    bool open;
    struct bar *bar;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_popup *popup;
    bool configured;
    struct palkki_buffer buffers[BUFFER_COUNT];
    struct surface_blur blur;
    struct wl_callback *frame; // a drawn frame not shown yet
    bool dirty;                // changed since: drawn again after it
    bool closing;              // a press outside it, which the grab sent here; popup_done follows
    bool hover;                // the pointer is on the slider
    bool dragging;             // the slider is held: its knob follows the pointer, not the kernel
    int drag_percent;
};

/* What the volume and brightness popup shows. */
enum osd_kind {
    OSD_OUTPUT, // the default output's volume
    OSD_INPUT,  // the default input's
    OSD_BRIGHTNESS,
};

/* The volume and brightness popup, shown for a moment when either changes: its own layer
 * surface. */
struct osd {
    struct wl_surface *surface; // nullptr while hidden
    struct zwlr_layer_surface_v1 *layer_surface;
    bool configured;
    enum osd_kind kind;
    struct palkki_buffer buffers[BUFFER_COUNT];
    struct surface_blur blur;
    struct wl_callback *frame; // a drawn frame not shown yet
    bool dirty;                // changed since: drawn again after it
};

/* The open menu: a tray item's dbusmenu, or the menu of a window's or pinned app's button. */
struct menu {
    struct tray_item *item;     // a tray item's menu, or nullptr
    struct toplevel *window;    // a window button's menu, or nullptr
    bool launcher;              // a pinned app's button without windows: its menu
    bool power;                 // the bar's own menu: "Power" > sleep, restart, shut down
    char *app_id;               // the window's or pinned app's app id (owned), or nullptr
    struct app_actions actions; // that app's .desktop actions, rows 0.. of root
    struct tray_menu_node *root;
    struct bar *bar;  // the bar it opened from
    int32_t anchor_x; // the icon's cell or the window's button, in bar coordinates
    int32_t anchor_w;
    uint32_t serial; // of the click that opened the newest popup (grab)
    int depth;       // open levels
    struct menu_level levels[MENU_MAX_DEPTH];
    uint32_t reposition_token;
};

struct palkki {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct zwlr_foreign_toplevel_manager_v1 *toplevel_manager;
    uint32_t toplevel_manager_global; // 0 if the compositor has none
    uint32_t toplevel_manager_version;
    struct hyprland_toplevel_mapping_manager_v1 *mapping_manager;
    struct ext_workspace_manager_v1 *workspace_manager;
    uint32_t workspace_manager_global; // 0 if the compositor has none
    struct wl_list workspace_groups;   // struct workspace_group
    struct wl_list workspaces;         // struct workspace, special ones too
    double workspace_scroll;           // touchpad motion not yet turned into workspaces
    struct hypr hypr;                  // Hyprland's IPC: the windows' workspaces
    bool hypr_ok;
    struct hyprland_toplevel_export_manager_v1 *export_manager;
    struct wp_cursor_shape_manager_v1 *cursor_shape_manager;
    struct ext_background_effect_manager_v1 *background_effect_manager; // nullptr if none
    bool blur_capable;           // the compositor currently offers blur
    struct xdg_wm_base *wm_base; // tray menus
    uint32_t wm_base_version;

    struct wl_list outputs; // struct output
    struct wl_list bars;    // struct bar, one per monitor the config picks

    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wp_cursor_shape_device_v1 *cursor_shape_device;
    struct bar *pointer_bar; // the bar the pointer is on, nullptr if none
    double pointer_x;
    double pointer_y;
    struct wl_surface *pointer_surface; // which of our surfaces the pointer is on
    // this wl_pointer frame's vertical scrolling, acted on at wl_pointer.frame (Hyprland sends
    // axis before axis_source / axis_discrete, so neither can wait for the other)
    double axis_value;
    int32_t axis_discrete; // wheel notches; when set, axis_value is the same motion
    bool hover_pending;    // focus moved between our surfaces: update_hover at wl_pointer.frame

    // keyboard: only the Wi-Fi panel's password field reads it
    struct wl_keyboard *keyboard;
    struct xkb_context *xkb_context;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;
    struct wl_surface *keyboard_surface; // which of our surfaces has keyboard focus
    int repeat_fd;                       // timerfd: the held key repeats
    int32_t repeat_rate;                 // per second; 0: keys don't repeat
    int32_t repeat_delay;                // ms before the first repeat
    uint32_t repeat_key;                 // xkb keycode repeating, 0 for none

    struct font font;
    struct font font_small; // the calendar's week numbers
    bool font_small_ok;     // else they use font
    struct palkki_config cfg;
    char config_file[PATH_MAX];
    char config_dir[PATH_MAX];
    int config_fd;       // inotify on config_dir and included files' dirs: reloaded when saved
    int32_t clock_width; // fixed width of the clock area at the right end of the bar
    int clock_fd;        // timerfd, expires at the start of every minute
    struct wl_list toplevels;
    struct icon_theme icon_theme;
    struct wl_list app_icons;
    struct thumbnail thumb;

    struct tray tray;
    bool tray_ok;
    struct menu menu;
    struct {
        struct tray_item *item; // menu asked for, layout not here yet
        struct bar *bar;
        int32_t anchor_x;
        uint32_t serial;
    } menu_request;
    struct tray_item *menu_dismissed;       // its menu was just closed by a click outside it
    struct toplevel *window_menu_dismissed; // likewise, for a window button's menu
    char *launcher_menu_dismissed;          // likewise, a pinned app's button: its app id (owned)
    bool power_menu_dismissed;              // likewise, the power menu
    struct calendar_popup calendar;
    bool calendar_dismissed; // likewise, the calendar
    struct wifi wifi;        // NetworkManager, on the system bus
    bool wifi_ok;            // wifi is initialized (`wifi = on` and a system bus)
    struct wifi_panel wifi_panel;
    bool wifi_dismissed;                     // likewise, the Wi-Fi panel
    struct battery battery;                  // UPower, on the system bus
    bool battery_ok; // battery is initialized (`battery = on` and a system bus)
    struct battery_popup battery_popup;
    // the warning last sent since the charger was unplugged
    enum battery_warning battery_warned;
    bool battery_high_sent;  // `battery_warn_high`'s, since the charger was plugged in
    bool battery_high_below; // the charge was seen under that level since then
    bool battery_full_sent;  // likewise for a full battery
    bool battery_full_below;
    bool battery_replugged;                  // the charger was plugged in after that warning
    uint32_t battery_notification;           // the last one's id
    enum battery_power battery_power;        // when last seen
    bool battery_dismissed;                  // likewise, the battery popup
    struct audio audio;                      // PipeWire
    bool audio_ok;                           // audio is initialized (`audio = on`)
    bool audio_shown;                        // the icon was there when last looked at
    struct audio_panel audio_panel;
    bool audio_dismissed;                    // likewise, the audio panel
    double audio_scroll;                     // touchpad motion not yet turned into volume
    struct brightness brightness;            // the backlight, and logind on the system bus
    bool brightness_ok; // brightness is initialized (`brightness = on` and a backlight)
    struct brightness_panel brightness_panel;
    bool brightness_dismissed; // likewise, the brightness panel
    double brightness_scroll;  // as audio_scroll
    struct osd osd;
    int osd_fd;                              // timerfd: hides the osd
    struct pins pins;                        // apps pinned to the bar, leftmost first
    struct portal_chooser wallpaper_chooser; // "Change wallpaper…"'s file dialog, while open
    struct {
        struct tray_item *item; // left button went down on it; nullptr when not pressed
        struct bar *bar;
        double press_x;
        int32_t cell_x;
        uint32_t serial;
        bool dragging;  // moved far enough: the release reorders instead of clicking
        bool swallowed; // the press closed its menu; the release does nothing
    } tray_press;
    struct {
        bool active; // left button went down on a window or pinned app's button
        struct bar *bar;
        struct toplevel *t; // the window; nullptr for a pinned app's launcher
        bool launcher;      // the press was on a pinned app without windows
        char *pin_id;       // the button's pinned app (owned); nullptr if not pinned
        double press_x;
        bool dragging;   // moved far enough: the release reorders instead of clicking
        bool pins_moved; // the pinned order changed: saved on release
    } task_press;

    bool running;
    bool failed;
};

static volatile sig_atomic_t quit_requested = 0;

static void on_signal([[maybe_unused]] int sig) { quit_requested = 1; }

/* ---------- shm buffers ---------- */

static void on_buffer_release(void *data, [[maybe_unused]] struct wl_buffer *wl_buffer);

static const struct wl_buffer_listener buffer_listener = {.release = on_buffer_release};

static void buffer_destroy(struct palkki_buffer *buf) {
    if (buf->wl_buffer != nullptr) {
        wl_buffer_destroy(buf->wl_buffer);
    }
    if (buf->pixels != nullptr) {
        munmap(buf->pixels, buf->size);
    }
    *buf = (struct palkki_buffer){};
}

static bool buffer_create(struct palkki_buffer *buf, struct wl_shm *shm, uint32_t width,
                          uint32_t height, uint32_t stride, uint32_t format) {
    size_t size = (size_t)stride * height;

    int fd = memfd_create("palkki-shm", MFD_CLOEXEC);
    if (fd < 0) {
        perror("memfd_create");
        return false;
    }
    if (ftruncate(fd, (off_t)size) < 0) {
        perror("ftruncate");
        close(fd);
        return false;
    }
    void *data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        perror("mmap");
        close(fd);
        return false;
    }

    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    struct wl_buffer *wl_buffer = wl_shm_pool_create_buffer(
        pool, 0, (int32_t)width, (int32_t)height, (int32_t)stride, format);
    wl_shm_pool_destroy(pool);
    close(fd);

    *buf = (struct palkki_buffer){
        .wl_buffer = wl_buffer,
        .pixels = data,
        .size = size,
        .width = width,
        .height = height,
        .stride = stride,
        .format = format,
    };
    wl_buffer_add_listener(wl_buffer, &buffer_listener, buf);
    return true;
}

static void on_buffer_release(void *data, [[maybe_unused]] struct wl_buffer *wl_buffer) {
    struct palkki_buffer *buf = data;
    buf->busy = false;
}

/*
 * A buffer of bufs the compositor is not reading, (re)allocated to w x h. nullptr if both are
 * busy, or if allocating failed (then *failed is set, when given).
 */
static struct palkki_buffer *acquire_free_buffer(struct palkki_buffer bufs[BUFFER_COUNT],
                                                 struct wl_shm *shm, int32_t w, int32_t h,
                                                 bool *failed) {
    for (int i = 0; i < BUFFER_COUNT; i++) {
        struct palkki_buffer *buf = &bufs[i];
        if (buf->busy) {
            continue;
        }
        if (buf->wl_buffer != nullptr && buf->width == (uint32_t)w && buf->height == (uint32_t)h) {
            return buf;
        }
        buffer_destroy(buf);
        if (!buffer_create(buf, shm, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4,
                           WL_SHM_FORMAT_ARGB8888)) {
            if (failed != nullptr) {
                *failed = true;
            }
            return nullptr;
        }
        return buf;
    }
    return nullptr;
}

/* Shows buf on surface, all of it damaged; the compositor holds it until wl_buffer.release. */
static void surface_present(struct wl_surface *surface, struct palkki_buffer *buf) {
    wl_surface_attach(surface, buf->wl_buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, (int32_t)buf->width, (int32_t)buf->height);
    wl_surface_commit(surface);
    buf->busy = true;
}

/* ---------- layout ---------- */

static int32_t button_width(int32_t bar_width, int32_t count) {
    int32_t w = (bar_width - 2 * PAD) / count;
    if (w > BUTTON_MAX_W) {
        w = BUTTON_MAX_W;
    }
    return w < 1 ? 1 : w;
}

/* Tray icons sit between the window buttons and the clock. */
static int32_t tray_width(struct palkki *p) {
    if (!p->tray_ok) {
        return 0;
    }
    int32_t n = 0;
    struct tray_item *item;
    wl_list_for_each(item, &p->tray.items, link) { n += tray_item_visible(item); }
    return n == 0 ? 0 : n * TRAY_SLOT_W + PAD;
}

static struct font *small_font(struct palkki *p);

/* The battery icon's body, wide enough for "100" so nothing shifts as the number changes. */
static int32_t battery_body_w(struct palkki *p) {
    return text_width(small_font(p), "100") + 2 * BATTERY_TEXT_PAD;
}

/* The battery icon sits left of the clock, when there is a battery. */
static int32_t battery_width(struct palkki *p) {
    return p->battery_ok && battery_present(&p->battery)
               ? battery_body_w(p) + battery_nub_w(BATTERY_H) + 2 * BATTERY_PAD
               : 0;
}

static int32_t battery_slot_x(struct palkki *p, int32_t bar_width) {
    return bar_width - p->clock_width - battery_width(p);
}

/* The Wi-Fi icon sits between the tray and the battery, when there is a wifi device. */
static int32_t wifi_width(struct palkki *p) {
    return p->wifi_ok && wifi_present(&p->wifi) ? WIFI_SLOT_W : 0;
}

static int32_t wifi_slot_x(struct palkki *p, int32_t bar_width) {
    return battery_slot_x(p, bar_width) - wifi_width(p);
}

/* The speaker is left of the Wi-Fi icon, when there is an output device. */
static int32_t audio_width(struct palkki *p) {
    return p->audio_ok && audio_default(&p->audio, AUDIO_OUTPUT) != nullptr ? AUDIO_SLOT_W : 0;
}

static int32_t audio_slot_x(struct palkki *p, int32_t bar_width) {
    return wifi_slot_x(p, bar_width) - audio_width(p);
}

/* The brightness icon is left of the speaker, when the screen has a backlight. */
static int32_t brightness_width(const struct palkki *p) {
    return p->brightness_ok ? BRIGHTNESS_SLOT_W : 0;
}

static int32_t brightness_slot_x(struct palkki *p, int32_t bar_width) {
    return audio_slot_x(p, bar_width) - brightness_width(p);
}

/* The left edge of the first tray icon's cell. */
static int32_t tray_x(struct palkki *p, int32_t bar_width) {
    return brightness_slot_x(p, bar_width) - tray_width(p) + PAD;
}

/* ---------- workspaces ---------- */
/*
 * The numbers between the window buttons and the tray: the workspaces that exist on the bar's
 * monitor, from ext-workspace, then a "+" that opens a new one. Hyprland makes a workspace when it
 * is first shown and removes it once it is empty and left. The special ones ("hidden" in the
 * protocol), where the plugin keeps minimized windows, aren't shown.
 */

/* The workspace's number, 0 if it has a name instead. */
static uint32_t workspace_number(const char *name) {
    if (name == nullptr || name[0] == '\0' || name[strspn(name, "0123456789")] != '\0') {
        return 0;
    }
    unsigned long n = strtoul(name, nullptr, 10);
    return n > INT32_MAX ? 0 : (uint32_t)n;
}

static bool workspace_is_active(const struct workspace *ws) {
    return (ws->state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE) != 0;
}

/* The workspace with this name, special ones aside. */
static struct workspace *workspace_find(const struct palkki *p, const char *name) {
    struct workspace *ws;
    wl_list_for_each(ws, &p->workspaces, link) {
        if ((ws->state & EXT_WORKSPACE_HANDLE_V1_STATE_HIDDEN) == 0 && ws->name != nullptr &&
            strcmp(ws->name, name) == 0) {
            return ws;
        }
    }
    return nullptr;
}

static bool workspace_on_bar(const struct workspace *ws, const struct bar *b) {
    if (ws->group == nullptr || ws->name == nullptr ||
        (ws->state & EXT_WORKSPACE_HANDLE_V1_STATE_HIDDEN) != 0) {
        return false;
    }
    for (int i = 0; i < ws->group->output_count; i++) {
        if (ws->group->outputs[i] == b->output->wl_output) {
            return true;
        }
    }
    return false;
}

/*
 * Bar b's workspaces: the numbered ones in order, then the named ones. Sorted by the names, not
 * the protocol's coordinates: Hyprland sends those empty for a monitor that has a special
 * workspace too, so whenever a window is minimized there.
 */
static int bar_workspaces(const struct palkki *p, const struct bar *b,
                          struct workspace *out[WORKSPACES_SHOWN]) {
    int n = 0;
    struct workspace *ws;
    wl_list_for_each(ws, &p->workspaces, link) {
        if (n == WORKSPACES_SHOWN || !workspace_on_bar(ws, b)) {
            continue;
        }
        uint32_t key = workspace_number(ws->name) - 1; // a named one's 0 wraps: last
        int i = n++;
        for (; i > 0 && workspace_number(out[i - 1]->name) - 1 > key; i--) {
            out[i] = out[i - 1];
        }
        out[i] = ws;
    }
    return n;
}

static int32_t workspace_width(struct palkki *p, const struct workspace *ws) {
    int32_t w = text_width(&p->font, ws->name) + 2 * WORKSPACE_PAD;
    return w < WORKSPACE_MIN_W ? WORKSPACE_MIN_W : w > WORKSPACE_MAX_W ? WORKSPACE_MAX_W : w;
}

/* All of them, the "+" (only Hyprland's IPC can open a new one) and the gap before them. */
static int32_t workspaces_width(struct palkki *p, const struct bar *b) {
    struct workspace *shown[WORKSPACES_SHOWN];
    int n = p->cfg.workspaces ? bar_workspaces(p, b, shown) : 0;
    if (n == 0) {
        return 0;
    }
    int32_t w = PAD + (p->hypr_ok ? WORKSPACE_MIN_W : 0);
    for (int i = 0; i < n; i++) {
        w += workspace_width(p, shown[i]);
    }
    return w;
}

/* Window buttons fill [0, task_area_width) of the bar; workspaces, tray, brightness, audio, Wi-Fi,
 * battery and clock take the rest. */
static int32_t task_area_width(struct palkki *p, const struct bar *b) {
    return tray_x(p, (int32_t)b->width) - PAD - workspaces_width(p, b);
}

/* Whether x on bar b is on the workspaces; *ws is the one there, nullptr for the "+". */
static bool workspace_at(struct palkki *p, const struct bar *b, double x, struct workspace **ws) {
    int32_t width = workspaces_width(p, b);
    int32_t left = task_area_width(p, b) + PAD;
    if (width == 0 || x < left || x >= left + width - PAD) {
        return false;
    }
    struct workspace *shown[WORKSPACES_SHOWN];
    int n = bar_workspaces(p, b, shown);
    *ws = nullptr;
    for (int i = 0; i < n && *ws == nullptr; i++) {
        left += workspace_width(p, shown[i]);
        if (x < left) {
            *ws = shown[i];
        }
    }
    return true;
}

static void workspace_activate(struct palkki *p, struct workspace *ws) {
    if (!workspace_is_active(ws)) {
        ext_workspace_handle_v1_activate(ws->handle);
        ext_workspace_manager_v1_commit(p->workspace_manager);
    }
}

/* Whether a window is on the workspace with this name, or was minimized from it. */
static bool workspace_has_windows(const struct palkki *p, const char *name) {
    struct toplevel *t;
    wl_list_for_each(t, &p->toplevels, link) {
        if (!t->pinned && t->workspace != nullptr && strcmp(t->workspace, name) == 0) {
            return true;
        }
    }
    return false;
}

/* The "+": shows the first unused number on bar b's monitor. An empty workspace is as good as a
 * new one, and would be gone once left: from there it does nothing. */
static void workspace_open_new(struct palkki *p, const struct bar *b) {
    struct workspace *shown[WORKSPACES_SHOWN];
    int n = bar_workspaces(p, b, shown);
    for (int i = 0; i < n; i++) {
        if (workspace_is_active(shown[i]) && !workspace_has_windows(p, shown[i]->name)) {
            return;
        }
    }
    char name[16], lua[256];
    int number = 1;
    for (;; number++) {
        snprintf(name, sizeof(name), "%d", number);
        // a number no workspace has now can still be where a minimized window came from
        if (workspace_find(p, name) == nullptr && !workspace_has_windows(p, name)) {
            break;
        }
    }
    const char *monitor = b->output->name;
    if (monitor != nullptr && strpbrk(monitor, "\"\\") == nullptr) {
        // a new workspace opens on the focused monitor, which needn't be the clicked one
        snprintf(lua, sizeof(lua), "hl.dsp.focus({ monitor = \"%s\" })", monitor);
        hypr_dispatch(&p->hypr, lua);
    }
    snprintf(lua, sizeof(lua), "hl.dsp.focus({ workspace = %d, on_current_monitor = true })",
             number);
    hypr_dispatch(&p->hypr, lua);
}

/* Scrolling over the workspaces: down is the next one, stopping at both ends. A wheel moves by
 * notches, a touchpad by distance. */
static void workspaces_scroll(struct palkki *p, const struct bar *b) {
    int delta = p->axis_discrete;
    if (delta == 0) {
        if ((p->axis_value > 0) != (p->workspace_scroll > 0)) {
            p->workspace_scroll = 0; // turned around: start over
        }
        p->workspace_scroll += p->axis_value;
        delta = (int)(p->workspace_scroll / WORKSPACE_SCROLL_STEP);
        p->workspace_scroll -= delta * WORKSPACE_SCROLL_STEP;
    }
    struct workspace *shown[WORKSPACES_SHOWN];
    int n = bar_workspaces(p, b, shown);
    for (int i = 0; i < n && delta != 0; i++) {
        if (workspace_is_active(shown[i])) {
            int to = i + delta;
            workspace_activate(p, shown[to < 0 ? 0 : to >= n ? n - 1 : to]);
            return;
        }
    }
}

/*
 * Whether window t's workspace is being shown (`window_workspaces = current`). A window that can't
 * be placed counts as shown, so none goes missing: one whose workspace isn't known (minimized
 * before palkki started) or is a special one, and one minimized from a workspace that is gone,
 * which the plugin restores to the current one.
 */
static bool workspace_shows(const struct palkki *p, const struct toplevel *t) {
    if (!p->cfg.current_workspace || !p->hypr_ok || t->pinned || t->workspace == nullptr) {
        return true;
    }
    const struct workspace *ws = workspace_find(p, t->workspace);
    return ws == nullptr || workspace_is_active(ws);
}

/* ---------- tray and window buttons ---------- */

/* The tray item whose cell is under x on bar b, and that cell's left edge. */
static struct tray_item *tray_item_at(struct palkki *p, struct bar *b, double x, int32_t *cell_x) {
    if (!p->tray_ok || b == nullptr) {
        return nullptr;
    }
    int32_t left = tray_x(p, (int32_t)b->width);
    struct tray_item *item;
    wl_list_for_each(item, &p->tray.items, link) {
        if (!tray_item_visible(item)) {
            continue;
        }
        if (x >= left && x < left + TRAY_SLOT_W) {
            *cell_x = left;
            return item;
        }
        left += TRAY_SLOT_W;
    }
    return nullptr;
}

static void schedule_redraw(struct palkki *p);

/* While an icon is dragged, it moves to the cell under the pointer. */
static void tray_drag_motion(struct palkki *p) {
    struct tray_item *dragged = p->tray_press.item;
    struct bar *b = p->tray_press.bar;
    if (b == nullptr) {
        return;
    }
    int32_t left = tray_x(p, (int32_t)b->width);
    int32_t n = 0, from = -1;
    struct tray_item *item;
    wl_list_for_each(item, &p->tray.items, link) {
        if (tray_item_visible(item)) {
            if (item == dragged) {
                from = n;
            }
            n++;
        }
    }
    if (from < 0) {
        return;
    }
    int32_t to = (int32_t)((p->pointer_x - left) / TRAY_SLOT_W);
    if (p->pointer_x < left) {
        to = 0;
    }
    if (to >= n) {
        to = n - 1;
    }
    if (to == from) {
        return;
    }
    int32_t i = 0;
    wl_list_for_each(item, &p->tray.items, link) {
        if (tray_item_visible(item) && i++ == to) {
            tray_item_move(dragged, item, to > from);
            schedule_redraw(p);
            return;
        }
    }
}

/*
 * Whether bar b shows window t: with `windows = monitor` only the windows on its monitor,
 * plus any whose monitor is not known yet, so no window goes missing from every bar. With
 * `window_workspaces = current`, of those only the ones on a workspace being shown.
 */
static bool bar_shows(const struct palkki *p, const struct bar *b, const struct toplevel *t) {
    return (p->cfg.all_windows || t->output == nullptr || t->output == b->output->wl_output) &&
           workspace_shows(p, t);
}

/* One button of the task area: a window, or a pinned app without windows (t == nullptr). */
struct slot {
    struct toplevel *t;
    int pin; // index in palkki.pins of the window's or launcher's app; -1 if not pinned
};

static bool app_id_is(const struct toplevel *t, const char *app_id) {
    return t->app_id != nullptr && strcmp(t->app_id, app_id) == 0;
}

/*
 * The buttons of bar b, left to right: each pinned app's windows, or its launcher when it has
 * none (on every bar), in pinned order; then the other windows. *out is freed by the caller.
 */
static size_t bar_slots(struct palkki *p, const struct bar *b, struct slot **out) {
    *out = nullptr;
    size_t cap = p->pins.count + (size_t)wl_list_length(&p->toplevels);
    struct slot *slots = cap > 0 ? malloc(cap * sizeof(*slots)) : nullptr;
    if (slots == nullptr) {
        return 0;
    }
    size_t n = 0;
    struct toplevel *t;
    for (size_t i = 0; i < p->pins.count; i++) {
        size_t before = n;
        wl_list_for_each(t, &p->toplevels, link) {
            if (bar_shows(p, b, t) && app_id_is(t, p->pins.ids[i])) {
                slots[n++] = (struct slot){.t = t, .pin = (int)i};
            }
        }
        if (n == before) {
            slots[n++] = (struct slot){.t = nullptr, .pin = (int)i};
        }
    }
    wl_list_for_each(t, &p->toplevels, link) {
        if (bar_shows(p, b, t) && pins_find(&p->pins, t->app_id) < 0) {
            slots[n++] = (struct slot){.t = t, .pin = -1};
        }
    }
    *out = slots;
    return n;
}

/* The button under x on bar b, and its extent. */
static bool slot_at(struct palkki *p, struct bar *b, double x, struct slot *slot, int32_t *bx,
                    int32_t *bw) {
    if (b == nullptr) {
        return false;
    }
    struct slot *slots;
    size_t count = bar_slots(p, b, &slots);
    bool found = false;
    if (count > 0) {
        int32_t w = button_width(task_area_width(p, b), (int32_t)count);
        int32_t left = PAD;
        for (size_t i = 0; i < count && !found; i++, left += w) {
            if (x >= left && x < left + w) {
                *slot = slots[i];
                *bx = left;
                *bw = w;
                found = true;
            }
        }
    }
    free(slots);
    return found;
}

/* The window whose button is under x on bar b (not a pinned app's launcher), and its extent. */
static struct toplevel *toplevel_at(struct palkki *p, struct bar *b, double x, int32_t *bx,
                                    int32_t *bw) {
    struct slot slot;
    return slot_at(p, b, x, &slot, bx, bw) ? slot.t : nullptr;
}

/* The open menu belongs to this button. */
static bool menu_is_on(const struct palkki *p, const struct slot *s) {
    if (s->t != nullptr) {
        return s->t == p->menu.window;
    }
    return p->menu.launcher && s->pin >= 0 && strcmp(p->menu.app_id, p->pins.ids[s->pin]) == 0;
}

/* The button being dragged is this one. */
static bool task_press_is(const struct palkki *p, const struct slot *s) {
    if (p->task_press.launcher) {
        return s->t == nullptr && s->pin >= 0 && p->task_press.pin_id != nullptr &&
               strcmp(p->pins.ids[s->pin], p->task_press.pin_id) == 0;
    }
    return s->t != nullptr && s->t == p->task_press.t;
}

/* Puts window t just before (or after) window other in palkki.toplevels: the button order. */
static void toplevel_move(struct toplevel *t, struct toplevel *other, bool after) {
    list_move_beside(&t->link, &other->link, after);
}

/*
 * Whether moving pinned app src to dst_pin's place in the pinned order puts one of src's buttons
 * at index to. Pinned apps can be several buttons wide (one per window): moving a narrow app onto
 * a wide one's near button would leave the wide one under the pointer, and the next motion would
 * move it back, swapping the two on every motion. So a move waits for the pointer to reach a
 * button src would take.
 */
static bool pin_move_lands_under(const struct slot *slots, size_t count, int src, int dst_pin,
                                 int to) {
    int start = 0; // src's first button after the move
    int width = 0;
    for (size_t i = 0; i < count; i++) {
        int pin = slots[i].pin;
        if (pin == src) {
            width++;
        } else if (pin >= 0 && (dst_pin < src ? pin < dst_pin : pin <= dst_pin)) {
            start++; // stays left of src
        }
    }
    return to >= start && to < start + width;
}

/*
 * While a window or pinned app's button is dragged, it moves to the button under the pointer.
 * A pinned app moves with all its windows, among the pinned apps; a pinned app's windows reorder
 * among themselves; other windows reorder among the other windows. Pinned apps stay left of the
 * rest, so a drag across that line stops at it.
 */
static void task_drag_motion(struct palkki *p) {
    struct bar *b = p->task_press.bar;
    if (b == nullptr) {
        return;
    }
    struct slot *slots;
    size_t count = bar_slots(p, b, &slots);
    int from = -1;
    for (size_t i = 0; i < count; i++) {
        if (task_press_is(p, &slots[i])) {
            from = (int)i;
        }
    }
    if (from < 0) {
        free(slots);
        return;
    }
    int32_t w = button_width(task_area_width(p, b), (int32_t)count);
    int to = p->pointer_x < PAD ? 0 : (int)((p->pointer_x - PAD) / w);
    if (to >= (int)count) {
        to = (int)count - 1;
    }
    const struct slot *src = &slots[from];
    const struct slot *dst = &slots[to];
    bool changed = false;
    if (src->pin >= 0) {
        int dst_pin = dst->pin >= 0 ? dst->pin : (int)p->pins.count - 1; // last pinned app
        if (dst_pin != src->pin && pin_move_lands_under(slots, count, src->pin, dst_pin, to)) {
            pins_move(&p->pins, (size_t)src->pin, (size_t)dst_pin);
            p->task_press.pins_moved = true;
            changed = true;
        } else if (src->t != nullptr && dst->t != nullptr && dst->pin == src->pin && to != from) {
            toplevel_move(src->t, dst->t, to > from);
            changed = true;
        }
    } else {
        if (dst->pin >= 0) { // into the pinned apps: stop at the first unpinned window
            to = from;
            for (size_t i = 0; i < count; i++) {
                if (slots[i].pin < 0) {
                    to = (int)i;
                    break;
                }
            }
            dst = &slots[to];
        }
        if (to != from) {
            toplevel_move(src->t, dst->t, to > from);
            changed = true;
        }
    }
    free(slots);
    if (changed) {
        schedule_redraw(p);
    }
}

/* Ends a press on a window or pinned app's button without acting on it. */
static void task_press_cancel(struct palkki *p) {
    if (p->task_press.pins_moved) {
        pins_save(&p->pins);
    }
    free(p->task_press.pin_id);
    p->task_press = (typeof(p->task_press)){};
}

/* ---------- drawing ---------- */

static void fit_size(int32_t src_w, int32_t src_h, int32_t max_w, int32_t max_h, int32_t *w,
                     int32_t *h);

static struct app_icon *app_icon_get(struct palkki *p, const char *app_id);

/* The small font (the clock's date, week numbers), or the normal one if it didn't load. */
static struct font *small_font(struct palkki *p) {
    return p->font_small_ok ? &p->font_small : &p->font;
}

/* Draws text centered in [x, x + w), or from x, clipped, if it is wider. */
static void draw_text_centered(struct canvas *c, struct font *font, int32_t x, int32_t y,
                               int32_t w, int32_t h, const char *text, uint32_t color) {
    int32_t tw = text_width(font, text);
    draw_text(c, font, x + (tw < w ? (w - tw) / 2 : 0), y, h, w, text, color);
}

/* Draws icon scaled down to fit size x size, centered in the box (x, y, w, h) over bg; with dim
 * (0-255) it is faded toward bg by that much. */
static void draw_icon_centered(struct canvas *c, const struct icon *icon, int32_t x, int32_t y,
                               int32_t w, int32_t h, int32_t size, uint32_t bg, uint32_t dim) {
    struct image img = {
        .pixels = icon->pixels,
        .width = icon->width,
        .height = icon->height,
        .stride_px = icon->width,
        .order = PIXEL_ORDER_XRGB,
        .has_alpha = true,
    };
    int32_t iw, ih;
    fit_size(img.width, img.height, size, size, &iw, &ih);
    int32_t ix = x + (w - iw) / 2, iy = y + (h - ih) / 2;
    draw_image_scaled(c, ix, iy, iw, ih, &img, bg);
    if (dim > 0) {
        blend_rect(c, ix, iy, iw, ih, bg, dim);
    }
}

static void draw_toplevels(struct palkki *p, struct bar *b, struct canvas *c) {
    struct slot *slots;
    size_t count = bar_slots(p, b, &slots);
    if (count == 0) {
        return;
    }
    int32_t w = button_width(task_area_width(p, b), (int32_t)count);
    int32_t y = 1 + PAD; // below the 1px top border
    int32_t h = c->height - y - PAD;

    int32_t x = PAD;
    for (size_t i = 0; i < count; i++, x += w) {
        struct toplevel *t = slots[i].t; // nullptr: a pinned app's launcher
        uint32_t bg = p->cfg.background; // no button fill: icons sit on the bar
        if (t != nullptr && t->activated && p->cfg.show_underline) {
            fill_rect(c, x, y + h - INDICATOR_H, w, INDICATOR_H, p->cfg.underline);
        }
        bool dim = t != nullptr && (t->minimized || t->minimized_by_us);
        struct app_icon *app_icon =
            t != nullptr ? t->icon : app_icon_get(p, p->pins.ids[slots[i].pin]);
        const struct icon *icon = app_icon != nullptr ? &app_icon->icon : nullptr;
        int32_t box_h = h - INDICATOR_H; // keep the icon off the underline
        if (icon != nullptr && icon->pixels != nullptr) {
            draw_icon_centered(c, icon, x, y, w, box_h, WINDOW_ICON_SIZE, bg,
                               dim ? MINIMIZED_DIM : 0);
        } else {
            // no icon: the first letter of the app id (or title)
            const char *name = t == nullptr ? p->pins.ids[slots[i].pin]
                               : t->app_id != nullptr && t->app_id[0] != '\0' ? t->app_id
                               : t->title != nullptr                          ? t->title
                                                                              : "?";
            char letter[2] = {(char)toupper((unsigned char)name[0]), '\0'};
            if ((unsigned char)letter[0] >= 0x80) {
                letter[0] = '?';
            }
            draw_text_centered(c, &p->font, x, y, w, box_h, letter,
                               dim ? p->cfg.text_dim : p->cfg.text);
        }
    }
    free(slots);
}

/* The time, and the date under it in the small font, each centered in the clock area. */
static void draw_clock(struct palkki *p, struct canvas *c) {
    char time_text[64], date_text[64];
    time_t now = calendar_now(); // the exact clock: the timer wakes us right at the minute
    struct tm tm;
    if (localtime_r(&now, &tm) == nullptr ||
        strftime(time_text, sizeof(time_text), CLOCK_FORMAT, &tm) == 0) {
        return;
    }
    if (strftime(date_text, sizeof(date_text), CLOCK_DATE_FORMAT, &tm) == 0) {
        date_text[0] = '\0';
    }
    int32_t area_x = c->width - p->clock_width;
    int32_t avail = p->clock_width - 2 * CLOCK_PAD;
    // two lines over the bar's height below its top border: the time a little taller
    int32_t top = 2, h = c->height - top - 1;
    int32_t time_h = (h + 1) / 2 + 1;
    draw_text_centered(c, &p->font, area_x + CLOCK_PAD, top, avail, time_h, time_text,
                       p->cfg.text);
    draw_text_centered(c, small_font(p), area_x + CLOCK_PAD, top + time_h, avail, h - time_h,
                       date_text, p->cfg.text);
}

static void draw_workspaces(struct palkki *p, struct bar *b, struct canvas *c) {
    if (workspaces_width(p, b) == 0) {
        return;
    }
    struct workspace *shown[WORKSPACES_SHOWN];
    int n = bar_workspaces(p, b, shown);
    int32_t x = task_area_width(p, b) + PAD;
    int32_t y = 1 + PAD;
    int32_t h = c->height - y - PAD;
    for (int i = 0; i < n; i++) {
        int32_t w = workspace_width(p, shown[i]);
        bool active = workspace_is_active(shown[i]);
        bool urgent = (shown[i]->state & EXT_WORKSPACE_HANDLE_V1_STATE_URGENT) != 0;
        if (active && p->cfg.show_underline) {
            fill_rect(c, x, y + h - INDICATOR_H, w, INDICATOR_H, p->cfg.underline);
        }
        draw_text_centered(c, &p->font, x, y, w, h - INDICATOR_H, shown[i]->name,
                           active   ? p->cfg.text
                           : urgent ? p->cfg.accent
                                    : p->cfg.text_dim);
        x += w;
    }
    if (p->hypr_ok) {
        draw_text_centered(c, &p->font, x, y, WORKSPACE_MIN_W, h - INDICATOR_H, "+",
                           p->cfg.text_dim);
    }
}

static void draw_tray(struct palkki *p, struct canvas *c) {
    if (!p->tray_ok) {
        return;
    }
    int32_t x = tray_x(p, c->width);
    int32_t y = 1 + PAD;
    int32_t h = c->height - y - PAD;
    struct tray_item *item;
    wl_list_for_each(item, &p->tray.items, link) {
        if (!tray_item_visible(item)) {
            continue;
        }
        if (item->icon.pixels != nullptr) {
            // no fill: icons sit on the bar
            draw_icon_centered(c, &item->icon, x, y, TRAY_SLOT_W, h, TRAY_ICON_SIZE,
                               p->cfg.background, 0);
        } else {
            fill_rect(c, x + (TRAY_SLOT_W - 8) / 2, y + (h - 8) / 2, 8, 8, p->cfg.text_dim);
        }
        x += TRAY_SLOT_W;
    }
}

static void draw_wifi(struct palkki *p, struct bar *b, struct canvas *c);
static void draw_battery_slot(struct palkki *p, struct bar *b, struct canvas *c);
static void draw_audio(struct palkki *p, struct bar *b, struct canvas *c);
static void draw_brightness(struct palkki *p, struct bar *b, struct canvas *c);

static void draw(struct bar *b, struct canvas *c) {
    struct palkki *p = b->p;
    fill_rect(c, 0, 0, c->width, c->height, p->cfg.background);
    if (p->cfg.show_border) {
        fill_rect(c, 0, 0, c->width, 1, p->cfg.border);
    }
    draw_toplevels(p, b, c);
    draw_workspaces(p, b, c);
    draw_tray(p, c);
    draw_brightness(p, b, c);
    draw_audio(p, b, c);
    draw_wifi(p, b, c);
    draw_battery_slot(p, b, c);
    draw_clock(p, c);
}

/* ---------- frame scheduling ---------- */

static void on_frame_done(void *data, struct wl_callback *callback, uint32_t time);

static const struct wl_callback_listener frame_listener = {.done = on_frame_done};

/* Blurs what is behind surface over (0, 0, w, h) with corners rounded by radius r, or nothing
 * when w is 0. The effect object is made on first use. Double-buffered: applied by the surface's
 * next commit. */
static void set_blur_region(struct palkki *p, struct ext_background_effect_surface_v1 **effect,
                            struct wl_surface *surface, int32_t w, int32_t h, int32_t r) {
    if (*effect == nullptr) {
        *effect = ext_background_effect_manager_v1_get_background_effect(
            p->background_effect_manager, surface);
    }
    struct wl_region *region = nullptr;
    if (w > 0) {
        region = wl_compositor_create_region(p->compositor);
        r = r > w / 2 ? w / 2 : r;
        r = r > h / 2 ? h / 2 : r;
        // a strip per corner row, inset to where the rounding starts, then the straight middle
        for (int32_t y = 0; y < r; y++) {
            int32_t in = corner_inset(y, r);
            wl_region_add(region, in, y, w - 2 * in, 1);
            wl_region_add(region, in, h - 1 - y, w - 2 * in, 1);
        }
        wl_region_add(region, 0, r, w, h - 2 * r);
    }
    ext_background_effect_surface_v1_set_blur_region(*effect, region);
    if (region != nullptr) {
        wl_region_destroy(region);
    }
}

/* Blurs what is behind a translucent menu or thumbnail over (0, 0, w, h), its corners rounded by
 * `corner_radius` (`blur`); applied by the commit that follows. */
static void surface_blur_update(struct palkki *p, struct surface_blur *blur,
                                struct wl_surface *surface, bool translucent, int32_t w,
                                int32_t h) {
    if (p->background_effect_manager == nullptr) {
        return;
    }
    bool want = translucent && p->cfg.blur && p->blur_capable;
    int32_t r = want ? p->cfg.corner_radius : 0;
    w = want ? w : 0;
    h = want ? h : 0;
    if (w == blur->w && h == blur->h && r == blur->r) {
        return;
    }
    set_blur_region(p, &blur->effect, surface, w, h, r);
    blur->w = w;
    blur->h = h;
    blur->r = r;
}

static void surface_blur_destroy(struct surface_blur *blur) {
    if (blur->effect != nullptr) {
        ext_background_effect_surface_v1_destroy(blur->effect);
    }
    *blur = (struct surface_blur){};
}

/* Asks the compositor to blur what is behind the bar when the bar is translucent and the config
 * wants blur; else clears the region. */
static void bar_update_blur(struct bar *b) {
    struct palkki *p = b->p;
    if (p->background_effect_manager == nullptr) {
        return;
    }
    bool want = p->cfg.blur && p->blur_capable && (p->cfg.background >> 24) != 0xff;
    int32_t width = want ? (int32_t)b->width : 0;
    if (width == b->blur_width) {
        return;
    }
    set_blur_region(p, &b->effect, b->surface, width, (int32_t)b->height, 0);
    b->blur_width = width;
}

static void redraw(struct bar *b) {
    struct palkki *p = b->p;
    bool failed = false;
    struct palkki_buffer *buf =
        acquire_free_buffer(b->buffers, p->shm, (int32_t)b->width, (int32_t)b->height, &failed);
    if (failed) {
        p->failed = true;
        p->running = false;
    }
    if (buf == nullptr) {
        return; // both busy: stays dirty, drawn on the next frame callback
    }
    struct canvas c = {
        .pixels = buf->pixels, .width = (int32_t)buf->width, .height = (int32_t)buf->height};
    draw(b, &c);

    b->frame_callback = wl_surface_frame(b->surface);
    wl_callback_add_listener(b->frame_callback, &frame_listener, b);
    bar_update_blur(b);
    surface_present(b->surface, buf);
    b->dirty = false;
}

/* Marks bar b dirty and draws it now unless a frame is already in flight. */
static void bar_schedule_redraw(struct bar *b) {
    b->dirty = true;
    if (b->configured && b->frame_callback == nullptr) {
        redraw(b);
    }
}

/* Every bar shows the same windows, tray and clock: all of them redraw. */
static void schedule_redraw(struct palkki *p) {
    struct bar *b;
    wl_list_for_each(b, &p->bars, link) { bar_schedule_redraw(b); }
}

static void on_frame_done(void *data, struct wl_callback *callback,
                          [[maybe_unused]] uint32_t time) {
    struct bar *b = data;
    wl_callback_destroy(callback);
    b->frame_callback = nullptr;
    if (b->dirty) {
        redraw(b);
    }
}

/* ---------- thumbnail ---------- */
/*
 * Live preview of the hovered window:
 *   capture (hyprland_toplevel_export) -> box-filter scale on the CPU -> layer surface above the
 * button Each export frame object is one-shot, so after every "ready" a new one is requested. Only
 * the first copy ignores damage; later copies make Hyprland wait until the window actually changes,
 * so a still window costs nothing and the compositor alone decides the frame rate. A failed capture
 * ends the live updates (the last image stays up) until the button is hovered again.
 */

static void thumbnail_stop_capture(struct palkki *p) {
    struct thumbnail *th = &p->thumb;
    if (th->frame != nullptr) {
        hyprland_toplevel_export_frame_v1_destroy(th->frame);
        th->frame = nullptr;
    }
    buffer_destroy(&th->capture);
}

static void thumbnail_destroy_surface(struct thumbnail *th) {
    surface_blur_destroy(&th->blur);
    if (th->layer_surface != nullptr) {
        zwlr_layer_surface_v1_destroy(th->layer_surface);
    }
    if (th->surface != nullptr) {
        wl_surface_destroy(th->surface);
    }
    th->layer_surface = nullptr;
    th->surface = nullptr;
    th->configured = false;
    th->current = nullptr;
    for (int i = 0; i < BUFFER_COUNT; i++) {
        buffer_destroy(&th->buffers[i]);
    }
}

/* Stops the capture and destroys the surface; what it shows (thumb.toplevel) is kept. */
static void thumbnail_teardown(struct palkki *p) {
    if (p->pointer_surface != nullptr && p->pointer_surface == p->thumb.surface) {
        p->pointer_surface = nullptr;
    }
    thumbnail_stop_capture(p);
    thumbnail_destroy_surface(&p->thumb);
}

static void thumbnail_hide(struct palkki *p) {
    thumbnail_teardown(p);
    p->thumb = (struct thumbnail){};
}

/* Shows th->current on the thumbnail surface. */
static void thumbnail_commit(struct thumbnail *th) {
    if (!th->configured || th->current == nullptr) {
        return;
    }
    surface_present(th->surface, th->current);
}

static void on_thumb_layer_configure(void *data, struct zwlr_layer_surface_v1 *layer_surface,
                                     uint32_t serial, [[maybe_unused]] uint32_t width,
                                     [[maybe_unused]] uint32_t height) {
    struct thumbnail *th = &((struct palkki *)data)->thumb;
    zwlr_layer_surface_v1_ack_configure(layer_surface, serial);
    th->configured = true;
    thumbnail_commit(th);
}

static void on_thumb_layer_closed(void *data,
                                  [[maybe_unused]] struct zwlr_layer_surface_v1 *layer_surface) {
    // Closed by the compositor. Keep thumb.toplevel so it is not reopened until re-hover.
    thumbnail_teardown(data);
}

static const struct zwlr_layer_surface_v1_listener thumb_layer_listener = {
    .configure = on_thumb_layer_configure,
    .closed = on_thumb_layer_closed,
};

/* Largest w x h with the aspect ratio of src_w x src_h that fits in max_w x max_h, no upscaling. */
static void fit_size(int32_t src_w, int32_t src_h, int32_t max_w, int32_t max_h, int32_t *w,
                     int32_t *h) {
    *w = src_w;
    *h = src_h;
    if (*w > max_w) {
        *h = (int32_t)((int64_t)*h * max_w / *w);
        *w = max_w;
    }
    if (*h > max_h) {
        *w = (int32_t)((int64_t)*w * max_h / *h);
        *h = max_h;
    }
    *w = *w < 1 ? 1 : *w;
    *h = *h < 1 ? 1 : *h;
}

/*
 * Creates the thumbnail surface, sized for the first captured image (later frames are fitted
 * into it). Anchored to the bottom-left of the bar's output; it has no exclusive zone, so the
 * compositor keeps it above the bar's exclusive zone. The left margin centers it over the button.
 */
static void thumbnail_create_surface(struct palkki *p, int32_t img_w, int32_t img_h) {
    struct thumbnail *th = &p->thumb;
    int32_t w, h;
    fit_size(img_w, img_h, THUMB_MAX_W, THUMB_MAX_H, &w, &h);
    w = w < THUMB_MIN_W ? THUMB_MIN_W : w;
    th->width = (uint32_t)(w + 2 * THUMB_PAD);
    // the title on top, the gap as its bottom rows
    th->height = (uint32_t)(THUMB_TITLE_H + h + 2 * THUMB_PAD + THUMB_GAP);

    int32_t left = th->anchor_x + th->anchor_w / 2 - (int32_t)th->width / 2;
    int32_t max_left = (int32_t)th->bar->width - (int32_t)th->width;
    if (left > max_left) {
        left = max_left;
    }
    if (left < 0) {
        left = 0;
    }

    th->surface = wl_compositor_create_surface(p->compositor); // takes clicks, gap included
    th->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        p->layer_shell, th->surface, th->bar->output->wl_output, ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        "palkki-thumbnail");
    zwlr_layer_surface_v1_add_listener(th->layer_surface, &thumb_layer_listener, p);
    zwlr_layer_surface_v1_set_anchor(th->layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_size(th->layer_surface, th->width, th->height);
    zwlr_layer_surface_v1_set_margin(th->layer_surface, 0, 0, 0, left);
    wl_surface_commit(th->surface); // no buffer yet; it is attached on configure
}

/* Scales the captured frame into a free thumbnail buffer and shows it. */
static void thumbnail_present(struct palkki *p) {
    struct thumbnail *th = &p->thumb;
    uint32_t fmt = th->capture.format;
    struct image img = {
        .pixels = th->capture.pixels,
        .width = (int32_t)th->capture.width,
        .height = (int32_t)th->capture.height,
        .stride_px = (int32_t)(th->capture.stride / 4),
        .order = fmt == WL_SHM_FORMAT_ARGB8888 || fmt == WL_SHM_FORMAT_XRGB8888 ? PIXEL_ORDER_XRGB
                                                                                : PIXEL_ORDER_XBGR,
        .has_alpha = fmt == WL_SHM_FORMAT_ARGB8888 || fmt == WL_SHM_FORMAT_ABGR8888,
        .y_invert = th->y_invert,
    };

    if (th->surface == nullptr) {
        thumbnail_create_surface(p, img.width, img.height);
    }
    struct palkki_buffer *buf = acquire_free_buffer(th->buffers, p->shm, (int32_t)th->width,
                                                    (int32_t)th->height, nullptr);
    if (buf == nullptr) {
        return; // compositor still holds both buffers: drop this frame
    }

    int32_t inset = THUMB_PAD;
    // the box above, the transparent gap below it
    struct canvas c = {.pixels = buf->pixels,
                       .width = (int32_t)buf->width,
                       .height = (int32_t)buf->height - THUMB_GAP};
    memset(buf->pixels + (size_t)c.height * buf->width, 0, (size_t)THUMB_GAP * buf->width * 4);
    int32_t box_w = c.width - 2 * inset;
    int32_t box_h = c.height - 2 * inset - THUMB_TITLE_H;
    int32_t w, h;
    fit_size(img.width, img.height, box_w, box_h, &w, &h); // window may have been resized

    // translucent like the bar, unless `thumbnail_transparency = off`; the image stays opaque
    uint32_t opaque_bg = p->cfg.background | 0xff000000;
    bool translucent = p->cfg.thumbnail_transparency && opaque_bg != p->cfg.background;
    uint32_t bg = translucent ? p->cfg.background : opaque_bg;
    fill_rect(&c, 0, 0, c.width, c.height, bg);
    const char *title = th->toplevel->title != nullptr ? th->toplevel->title : "";
    draw_text(&c, &p->font, THUMB_TITLE_PAD, inset, THUMB_TITLE_H, c.width - 2 * THUMB_TITLE_PAD,
              title, p->cfg.text);
    draw_image_scaled(&c, inset + (box_w - w) / 2, inset + THUMB_TITLE_H + (box_h - h) / 2, w, h,
                      &img, bg);
    round_corners(&c, p->cfg.corner_radius);
    surface_blur_update(p, &th->blur, th->surface, translucent, c.width, c.height);

    th->current = buf;
    thumbnail_commit(th);
}

static const struct hyprland_toplevel_export_frame_v1_listener export_frame_listener;

static void thumbnail_request_frame(struct palkki *p) {
    struct thumbnail *th = &p->thumb;
    th->has_shm_info = false;
    th->frame = hyprland_toplevel_export_manager_v1_capture_toplevel_with_wlr_toplevel_handle(
        p->export_manager, 0, th->toplevel->handle);
    hyprland_toplevel_export_frame_v1_add_listener(th->frame, &export_frame_listener, p);
}

static void on_export_buffer(void *data,
                             [[maybe_unused]] struct hyprland_toplevel_export_frame_v1 *f,
                             uint32_t format, uint32_t width, uint32_t height, uint32_t stride) {
    struct thumbnail *th = &((struct palkki *)data)->thumb;
    th->shm_format = format;
    th->shm_width = width;
    th->shm_height = height;
    th->shm_stride = stride;
    th->has_shm_info = true;
}

static void on_export_damage([[maybe_unused]] void *data,
                             [[maybe_unused]] struct hyprland_toplevel_export_frame_v1 *frame,
                             [[maybe_unused]] uint32_t x, [[maybe_unused]] uint32_t y,
                             [[maybe_unused]] uint32_t width, [[maybe_unused]] uint32_t height) {}

static void on_export_flags(void *data,
                            [[maybe_unused]] struct hyprland_toplevel_export_frame_v1 *frame,
                            uint32_t flags) {
    struct thumbnail *th = &((struct palkki *)data)->thumb;
    th->y_invert = (flags & HYPRLAND_TOPLEVEL_EXPORT_FRAME_V1_FLAGS_Y_INVERT) != 0;
}

static void on_export_ready(void *data, struct hyprland_toplevel_export_frame_v1 *frame,
                            [[maybe_unused]] uint32_t tv_sec_hi,
                            [[maybe_unused]] uint32_t tv_sec_lo,
                            [[maybe_unused]] uint32_t tv_nsec) {
    struct palkki *p = data;
    struct thumbnail *th = &p->thumb;
    hyprland_toplevel_export_frame_v1_destroy(frame);
    th->frame = nullptr;
    th->has_image = true;
    th->failures = 0;
    thumbnail_present(p);
    thumbnail_request_frame(p); // Hyprland answers once the window has new content
}

static void on_export_failed(void *data,
                             [[maybe_unused]] struct hyprland_toplevel_export_frame_v1 *frame) {
    // Hyprland fails a copy when the window was resized since the frame offered its buffer size,
    // as a maximized window is when a bar comes or goes: ask again with the new size. A window
    // that can't be captured at all (not mapped) keeps failing: keep the last image and stop
    // until the next hover.
    struct palkki *p = data;
    struct thumbnail *th = &p->thumb;
    thumbnail_stop_capture(p);
    if (th->toplevel != nullptr && th->failures < THUMB_CAPTURE_RETRIES) {
        th->failures++;
        thumbnail_request_frame(p);
    }
}

static void on_export_linux_dmabuf([[maybe_unused]] void *data,
                                   [[maybe_unused]] struct hyprland_toplevel_export_frame_v1 *f,
                                   [[maybe_unused]] uint32_t format,
                                   [[maybe_unused]] uint32_t width,
                                   [[maybe_unused]] uint32_t height) {}

static bool shm_format_supported(uint32_t format) {
    return format == WL_SHM_FORMAT_ARGB8888 || format == WL_SHM_FORMAT_XRGB8888 ||
           format == WL_SHM_FORMAT_ABGR8888 || format == WL_SHM_FORMAT_XBGR8888;
}

static void on_export_buffer_done(void *data, struct hyprland_toplevel_export_frame_v1 *frame) {
    struct palkki *p = data;
    struct thumbnail *th = &p->thumb;
    if (!th->has_shm_info || !shm_format_supported(th->shm_format)) {
        fprintf(stderr, "palkki: thumbnail capture offers no usable wl_shm format (0x%x)\n",
                th->shm_format);
        thumbnail_stop_capture(p); // won't get better by retrying
        return;
    }
    // reuse the capture buffer between frames; reallocate when the window was resized
    struct palkki_buffer *cap = &th->capture;
    if (cap->wl_buffer == nullptr || cap->width != th->shm_width || cap->height != th->shm_height ||
        cap->stride != th->shm_stride || cap->format != th->shm_format) {
        buffer_destroy(cap);
        if (!buffer_create(cap, p->shm, th->shm_width, th->shm_height, th->shm_stride,
                           th->shm_format)) {
            thumbnail_stop_capture(p);
            return;
        }
    }
    // first copy: immediately; afterwards: wait until the window has new content
    hyprland_toplevel_export_frame_v1_copy(frame, cap->wl_buffer, th->has_image ? 0 : 1);
}

static const struct hyprland_toplevel_export_frame_v1_listener export_frame_listener = {
    .buffer = on_export_buffer,
    .damage = on_export_damage,
    .flags = on_export_flags,
    .ready = on_export_ready,
    .failed = on_export_failed,
    .linux_dmabuf = on_export_linux_dmabuf,
    .buffer_done = on_export_buffer_done,
};

static void thumbnail_show(struct palkki *p, struct bar *b, struct toplevel *t, int32_t x,
                           int32_t w) {
    thumbnail_hide(p);
    p->thumb.toplevel = t;
    p->thumb.bar = b;
    p->thumb.anchor_x = x;
    p->thumb.anchor_w = w;
    if (p->export_manager != nullptr) {
        thumbnail_request_frame(p);
    }
}

/* Shows the thumbnail for the button under the pointer, or hides it. */
static void update_hover(struct palkki *p) {
    struct thumbnail *th = &p->thumb;
    if (p->pointer_surface != nullptr && p->pointer_surface == th->surface && p->cfg.thumbnails) {
        return; // on the thumbnail itself: it stays, to be clicked
    }
    struct toplevel *t = nullptr;
    int32_t x = 0, w = 0;
    if (p->pointer_bar != nullptr && !p->tray_press.dragging && !p->task_press.dragging &&
        p->cfg.thumbnails && p->menu.window == nullptr && !p->menu.launcher &&
        !p->menu.power) { // it would cover the menu
        t = toplevel_at(p, p->pointer_bar, p->pointer_x, &x, &w);
    }
    if (t == th->toplevel &&
        (t == nullptr || (th->bar == p->pointer_bar && x == th->anchor_x && w == th->anchor_w))) {
        return;
    }
    if (t == nullptr) {
        thumbnail_hide(p);
    } else {
        thumbnail_show(p, p->pointer_bar, t, x, w);
    }
}

/* ---------- menus ---------- */
/*
 * A tray item's dbusmenu, or a window button's menu, shown as xdg_popups: the first parented to
 * the bar's layer surface and anchored above the icon or button, each submenu a child popup beside
 * its row. All of them grab the pointer, so a click anywhere else makes the compositor close them
 * (popup_done).
 */

static int menu_level_of_surface(struct palkki *p, struct wl_surface *surface) {
    for (int k = 0; k < p->menu.depth; k++) {
        if (surface != nullptr && p->menu.levels[k].surface == surface) {
            return k;
        }
    }
    return -1;
}

static int32_t menu_row_height(const struct tray_menu_node *n) {
    return n->separator ? MENU_SEP_H : MENU_ROW_H;
}

static void menu_measure(struct palkki *p, struct menu_level *l) {
    int32_t text_w = 0, rows_h = 0;
    l->marks = false;
    l->arrows = false;
    for (size_t i = 0; i < l->node->child_count; i++) {
        const struct tray_menu_node *n = &l->node->children[i];
        if (!n->visible) {
            continue;
        }
        rows_h += menu_row_height(n);
        if (n->separator) {
            continue;
        }
        int32_t tw = text_width(&p->font, n->label);
        text_w = tw > text_w ? tw : text_w;
        l->marks = l->marks || n->toggle != TRAY_TOGGLE_NONE;
        l->arrows = l->arrows || n->submenu;
    }
    if (rows_h == 0) {
        rows_h = MENU_ROW_H; // empty (submenu still loading): an empty frame
    }
    int32_t w =
        text_w + 2 * MENU_PAD_X + (l->marks ? MENU_MARK_W : 0) + (l->arrows ? MENU_MARK_W : 0);
    l->width = w < MENU_MIN_W ? MENU_MIN_W : w > MENU_MAX_W ? MENU_MAX_W : w;
    l->height = rows_h + 2 * MENU_PAD_Y;
}

/* Child index of the row at (x, y), or -1. Hyprland's popup grab also reports positions
 * outside the popup (and in other surfaces' coordinates), hence the x check. */
static int menu_row_at(const struct menu_level *l, double x, double y) {
    if (x < 0 || x >= l->width) {
        return -1;
    }
    int32_t top = MENU_PAD_Y;
    for (size_t i = 0; i < l->node->child_count; i++) {
        const struct tray_menu_node *n = &l->node->children[i];
        if (!n->visible) {
            continue;
        }
        if (y >= top && y < top + menu_row_height(n)) {
            return (int)i;
        }
        top += menu_row_height(n);
    }
    return -1;
}

static int32_t menu_row_top(const struct menu_level *l, size_t index) {
    int32_t top = MENU_PAD_Y;
    for (size_t i = 0; i < index && i < l->node->child_count; i++) {
        if (l->node->children[i].visible) {
            top += menu_row_height(&l->node->children[i]);
        }
    }
    return top;
}

static void draw_toggle(struct canvas *c, int32_t x, int32_t row_y, const struct tray_menu_node *n,
                        uint32_t color, uint32_t checked) {
    int32_t s = n->toggle == TRAY_TOGGLE_RADIO ? 8 : 10;
    int32_t y = row_y + (MENU_ROW_H - s) / 2;
    if (n->toggled) {
        fill_rect(c, x, y, s, s, checked);
        return;
    }
    fill_rect(c, x, y, s, 1, color);
    fill_rect(c, x, y + s - 1, s, 1, color);
    fill_rect(c, x, y, 1, s, color);
    fill_rect(c, x + s - 1, y, 1, s, color);
}

/* Menus, the battery popup and the brightness panel are translucent like the bar, or as
 * `menu_opacity` says, unless `menu_transparency = off`. */
static uint32_t menu_background(const struct palkki *p) {
    uint32_t bg = p->cfg.background;
    if (p->cfg.menu_opacity >= 0) {
        bg = (bg & 0xffffff) | (uint32_t)(p->cfg.menu_opacity * 255 + 50) / 100 << 24;
    }
    return p->cfg.menu_transparency ? bg : bg | 0xff000000;
}

static void menu_draw(struct palkki *p, struct menu_level *l) {
    if (!l->configured) {
        return;
    }
    struct palkki_buffer *buf =
        acquire_free_buffer(l->buffers, p->shm, l->width, l->height, nullptr);
    if (buf == nullptr) {
        return;
    }
    struct canvas c = {.pixels = buf->pixels, .width = l->width, .height = l->height};
    uint32_t bg = menu_background(p);
    bool translucent = bg >> 24 != 0xff;
    fill_rect(&c, 0, 0, c.width, c.height, bg);

    int32_t top = MENU_PAD_Y;
    int32_t inner_w = c.width;
    for (size_t i = 0; i < l->node->child_count; i++) {
        const struct tray_menu_node *n = &l->node->children[i];
        if (!n->visible) {
            continue;
        }
        int32_t rh = menu_row_height(n);
        if (n->separator) {
            fill_rect(&c, MENU_PAD_X / 2, top + rh / 2, inner_w - MENU_PAD_X, 1, p->cfg.button);
            top += rh;
            continue;
        }
        if ((int)i == l->hover && n->enabled) {
            fill_rect(&c, 0, top, inner_w, rh, p->cfg.button_active);
        }
        uint32_t fg = n->enabled ? p->cfg.text : p->cfg.text_dim;
        int32_t x = MENU_PAD_X;
        if (l->marks) {
            if (n->toggle != TRAY_TOGGLE_NONE) {
                draw_toggle(&c, x, top, n, fg, p->cfg.accent);
            }
            x += MENU_MARK_W;
        }
        int32_t right = c.width - MENU_PAD_X;
        draw_text(&c, &p->font, x, top, rh, right - x - (l->arrows ? MENU_MARK_W : 0), n->label,
                  fg);
        if (n->submenu) {
            const char *arrow = "›";
            draw_text(&c, &p->font, right - text_width(&p->font, arrow), top, rh, MENU_MARK_W,
                      arrow, fg);
        }
        top += rh;
    }

    round_corners(&c, p->cfg.corner_radius);
    surface_blur_update(p, &l->blur, l->surface, translucent, l->width, l->height);
    surface_present(l->surface, buf);
}

static struct xdg_positioner *menu_positioner(struct palkki *p, int k) {
    struct menu_level *l = &p->menu.levels[k];
    struct xdg_positioner *pos = xdg_wm_base_create_positioner(p->wm_base);
    xdg_positioner_set_size(pos, l->width, l->height);
    if (k == 0) {
        // above the icon or button, centered on it
        xdg_positioner_set_anchor_rect(pos, p->menu.anchor_x, 0, p->menu.anchor_w, 1);
        xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_TOP);
        xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_TOP);
        xdg_positioner_set_offset(pos, 0, -THUMB_GAP);
    } else {
        // beside its row in the parent, top edges lined up
        struct menu_level *parent = &p->menu.levels[k - 1];
        size_t index = (size_t)(l->node - parent->node->children);
        xdg_positioner_set_anchor_rect(pos, 0, menu_row_top(parent, index), parent->width,
                                       MENU_ROW_H);
        xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_TOP_RIGHT);
        xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
        xdg_positioner_set_offset(pos, 0, -MENU_PAD_Y);
    }
    xdg_positioner_set_constraint_adjustment(pos, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y);
    return pos;
}

static const struct xdg_surface_listener menu_surface_listener;
static const struct xdg_popup_listener menu_popup_listener;
static void calendar_close(struct palkki *p);
static void wifi_panel_close(struct palkki *p);
static void battery_popup_close(struct palkki *p);
static void audio_panel_close(struct palkki *p);
static void brightness_panel_close(struct palkki *p);
static void osd_hide(struct palkki *p);
static void menu_close(struct palkki *p);

/*
 * Before opening a menu or the calendar from a click: false if popups can't be made. Closes the
 * open menu and drops a tray menu still loading; one popup at a time holds the grab.
 */
static bool popup_prepare(struct palkki *p) {
    if (p->wm_base == nullptr || p->seat == nullptr) {
        return false;
    }
    menu_close(p);
    wifi_panel_close(p);
    battery_popup_close(p);
    audio_panel_close(p);
    brightness_panel_close(p);
    if (p->menu_request.item != nullptr) {
        tray_item_close_menu(p->menu_request.item); // a tray menu still loading: drop it
        p->menu_request.item = nullptr;
    }
    return true;
}

static void menu_open_level(struct palkki *p, int k, struct tray_menu_node *node) {
    if (k == 0) {
        calendar_close(p); // one popup holds the grab
        wifi_panel_close(p);
        battery_popup_close(p);
        audio_panel_close(p);
        brightness_panel_close(p);
    }
    struct menu_level *l = &p->menu.levels[k];
    *l = (struct menu_level){.node = node, .hover = -1};
    menu_measure(p, l);
    l->surface = wl_compositor_create_surface(p->compositor);
    l->xdg_surface = xdg_wm_base_get_xdg_surface(p->wm_base, l->surface);
    xdg_surface_add_listener(l->xdg_surface, &menu_surface_listener, p);
    struct xdg_positioner *pos = menu_positioner(p, k);
    l->popup = xdg_surface_get_popup(l->xdg_surface,
                                     k == 0 ? nullptr : p->menu.levels[k - 1].xdg_surface, pos);
    xdg_positioner_destroy(pos);
    xdg_popup_add_listener(l->popup, &menu_popup_listener, p);
    if (k == 0) {
        zwlr_layer_surface_v1_get_popup(p->menu.bar->layer_surface, l->popup);
    }
    xdg_popup_grab(l->popup, p->seat, p->menu.serial);
    wl_surface_commit(l->surface); // no buffer yet: attached on configure
    p->menu.depth = k + 1;
}

/* Closes level k and everything opened from it, newest first. */
/* Opens root as the menu, above (x, w) of bar b; the caller has set what the menu is for. */
static void menu_show(struct palkki *p, struct tray_menu_node *root, struct bar *b, int32_t x,
                      int32_t w, uint32_t serial) {
    p->menu.root = root;
    p->menu.bar = b;
    p->menu.anchor_x = x;
    p->menu.anchor_w = w;
    p->menu.serial = serial;
    menu_open_level(p, 0, root);
}

static void menu_close_from(struct palkki *p, int k) {
    for (int i = p->menu.depth - 1; i >= k; i--) {
        struct menu_level *l = &p->menu.levels[i];
        if (p->pointer_surface == l->surface) {
            p->pointer_surface = nullptr;
        }
        surface_blur_destroy(&l->blur);
        xdg_popup_destroy(l->popup);
        xdg_surface_destroy(l->xdg_surface);
        wl_surface_destroy(l->surface);
        for (int b = 0; b < BUFFER_COUNT; b++) {
            buffer_destroy(&l->buffers[b]);
        }
        *l = (struct menu_level){};
    }
    if (p->menu.depth > k) {
        p->menu.depth = k;
    }
}

static void menu_close(struct palkki *p) {
    if (p->menu.item == nullptr && p->menu.window == nullptr && !p->menu.launcher &&
        !p->menu.power) {
        return;
    }
    bool window_menu = p->menu.window != nullptr || p->menu.launcher || p->menu.power;
    menu_close_from(p, 0);
    if (p->menu.item != nullptr) {
        tray_item_close_menu(p->menu.item);
    }
    tray_menu_free(p->menu.root);
    app_actions_free(&p->menu.actions);
    free(p->menu.app_id);
    p->menu = (struct menu){};
    if (window_menu) {
        update_hover(p); // its thumbnail may show again
    }
}

static struct tray_menu_node *menu_find_submenu(struct tray_menu_node *parent, int32_t id) {
    for (size_t i = 0; i < parent->child_count; i++) {
        struct tray_menu_node *n = &parent->children[i];
        if (n->id == id && n->visible && n->submenu) {
            return n;
        }
    }
    return nullptr;
}

/* A new layout for the open menu: keep the open submenus that still exist, resize the rest. */
static void menu_update(struct palkki *p, struct tray_menu_node *root) {
    struct menu *m = &p->menu;
    int32_t ids[MENU_MAX_DEPTH];
    for (int k = 0; k < m->depth; k++) {
        ids[k] = m->levels[k].node->id;
    }
    struct tray_menu_node *old = m->root;
    m->root = root;
    for (int k = 0; k < m->depth; k++) {
        struct menu_level *l = &m->levels[k];
        struct tray_menu_node *node =
            k == 0 ? root : menu_find_submenu(m->levels[k - 1].node, ids[k]);
        if (node == nullptr) {
            menu_close_from(p, k);
            break;
        }
        int32_t old_w = l->width, old_h = l->height;
        l->node = node;
        l->hover = -1;
        menu_measure(p, l);
        if (l->width == old_w && l->height == old_h) {
            menu_draw(p, l);
            continue;
        }
        if (p->wm_base_version < XDG_POPUP_REPOSITION_SINCE_VERSION) {
            tray_menu_free(old);
            menu_close(p); // can't resize a popup without xdg_popup.reposition
            return;
        }
        struct xdg_positioner *pos = menu_positioner(p, k);
        xdg_positioner_set_reactive(pos);
        xdg_popup_reposition(l->popup, pos, ++m->reposition_token);
        xdg_positioner_destroy(pos);
        l->configured = false; // drawn at the size the next configure confirms
    }
    tray_menu_free(old);
}

static void on_menu_surface_configure(void *data, struct xdg_surface *xdg_surface,
                                      uint32_t serial) {
    struct palkki *p = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    for (int k = 0; k < p->menu.depth; k++) {
        struct menu_level *l = &p->menu.levels[k];
        if (l->xdg_surface == xdg_surface) {
            l->configured = true;
            menu_draw(p, l);
        }
    }
}

static const struct xdg_surface_listener menu_surface_listener = {
    .configure = on_menu_surface_configure,
};

static void on_menu_popup_configure([[maybe_unused]] void *data,
                                    [[maybe_unused]] struct xdg_popup *popup,
                                    [[maybe_unused]] int32_t x, [[maybe_unused]] int32_t y,
                                    [[maybe_unused]] int32_t width,
                                    [[maybe_unused]] int32_t height) {}

static void on_menu_popup_done(void *data, struct xdg_popup *popup) {
    struct palkki *p = data;
    for (int k = 0; k < p->menu.depth; k++) {
        if (p->menu.levels[k].popup == popup) {
            if (k == 0) {
                p->menu_dismissed = p->menu.item;
                p->window_menu_dismissed = p->menu.window;
                free(p->launcher_menu_dismissed);
                p->launcher_menu_dismissed = p->menu.launcher ? strdup(p->menu.app_id) : nullptr;
                p->power_menu_dismissed = p->menu.power;
                menu_close(p);
            } else {
                menu_close_from(p, k);
            }
            return;
        }
    }
}

static void on_menu_popup_repositioned([[maybe_unused]] void *data,
                                       [[maybe_unused]] struct xdg_popup *popup,
                                       [[maybe_unused]] uint32_t token) {}

static const struct xdg_popup_listener menu_popup_listener = {
    .configure = on_menu_popup_configure,
    .popup_done = on_menu_popup_done,
    .repositioned = on_menu_popup_repositioned,
};

/* Level k + 1 is open and shows n. */
static bool submenu_is_open(const struct palkki *p, int k, const struct tray_menu_node *n) {
    return p->menu.depth > k + 1 && p->menu.levels[k + 1].node == n;
}

static void menu_hover(struct palkki *p, int k, double x, double y) {
    struct menu_level *l = &p->menu.levels[k];
    int row = menu_row_at(l, x, y);
    if (row == l->hover) {
        return;
    }
    l->hover = row;
    menu_draw(p, l);
    // the power menu opens a submenu on hover, and closes it on hovering another row
    if (!p->menu.power || row < 0) {
        return;
    }
    struct tray_menu_node *n = &l->node->children[row];
    if (submenu_is_open(p, k, n)) {
        return;
    }
    menu_close_from(p, k + 1);
    if (n->submenu && n->enabled && k + 1 < MENU_MAX_DEPTH) {
        menu_open_level(p, k + 1, n);
    }
}

static void window_menu_clicked(struct palkki *p, int32_t id);
static void power_menu_clicked(struct palkki *p, int32_t id);

static void menu_click(struct palkki *p, int k, double x, double y, uint32_t serial) {
    struct menu_level *l = &p->menu.levels[k];
    int row = menu_row_at(l, x, y);
    if (row < 0) {
        return;
    }
    struct tray_menu_node *n = &l->node->children[row];
    if (n->separator || !n->enabled) {
        return;
    }
    if (p->menu.power && !n->submenu) {
        power_menu_clicked(p, n->id);
        return;
    }
    if (p->menu.window != nullptr || p->menu.launcher) {
        window_menu_clicked(p, n->id);
        return;
    }
    if (n->submenu) {
        if (submenu_is_open(p, k, n)) {
            return;
        }
        menu_close_from(p, k + 1);
        if (k + 1 < MENU_MAX_DEPTH) {
            p->menu.serial = serial;
            if (p->menu.item != nullptr) {
                tray_menu_about_to_show(p->menu.item, n->id);
            }
            menu_open_level(p, k + 1, n);
        }
        return;
    }
    tray_menu_clicked(p->menu.item, n->id);
    menu_close(p);
}

/* Left: activate (or the menu, for menu-only items); middle: secondary; right: the menu. */
static void tray_click(struct palkki *p, struct bar *b, struct tray_item *item, int32_t cell_x,
                       uint32_t button, uint32_t serial) {
    if (p->menu_dismissed == item) {
        p->menu_dismissed = nullptr; // this click closed its menu; don't reopen it
        return;
    }
    if (p->menu.item == item) {
        menu_close(p);
        return;
    }
    bool wants_menu = button == BTN_RIGHT || (button == BTN_LEFT && item->item_is_menu);
    if (wants_menu && item->menu_path != nullptr && p->wm_base != nullptr) {
        menu_close(p);
        if (p->menu_request.item != nullptr && p->menu_request.item != item) {
            tray_item_close_menu(p->menu_request.item);
        }
        p->menu_request.item = item;
        p->menu_request.bar = b;
        p->menu_request.anchor_x = cell_x;
        p->menu_request.serial = serial;
        tray_item_open_menu(item); // on_tray_menu opens it
    } else if (button == BTN_LEFT) {
        tray_item_activate(item);
    } else if (button == BTN_MIDDLE) {
        tray_item_secondary_activate(item);
    } else if (button == BTN_RIGHT) {
        tray_item_context_menu(item);
    }
}

/* ---------- window menus ---------- */
/*
 * Right click on a window button: its app's Desktop Actions ("New Window", "New Private
 * Window", ...) from its .desktop file, then "Close window". Built as a tray_menu_node tree so
 * the tray menu code draws it; the row ids are action indexes, and WINDOW_MENU_CLOSE.
 */

static bool menu_node_set(struct tray_menu_node *n, int32_t id, const char *label, bool separator) {
    *n =
        (struct tray_menu_node){.id = id, .enabled = true, .visible = true, .separator = separator};
    n->label = strdup(label);
    return n->label != nullptr;
}

/* Rows: the app's actions, then Pin/Unpin (apps that can be started), then Close window. */
static void window_menu_open(struct palkki *p, struct bar *b, const struct slot *slot, int32_t x,
                             int32_t w, uint32_t serial) {
    if (!popup_prepare(p)) {
        return;
    }
    struct toplevel *t = slot->t;
    const char *app_id = t != nullptr ? t->app_id : p->pins.ids[slot->pin];
    struct app_actions actions;
    app_actions_load(app_id, &actions);
    bool pinned = pins_find(&p->pins, app_id) >= 0;
    bool pin_row = pinned || (app_id != nullptr && actions.exec != nullptr);
    size_t own = (pin_row ? 1 : 0) + (t != nullptr ? 1 : 0);
    size_t count = actions.count + (actions.count > 0 && own > 0 ? 1 : 0) + own;
    struct tray_menu_node *root = calloc(1, sizeof(*root));
    struct tray_menu_node *rows = count > 0 ? calloc(count, sizeof(*rows)) : nullptr;
    char *id_copy = app_id != nullptr ? strdup(app_id) : nullptr;
    bool ok = root != nullptr && rows != nullptr && (app_id == nullptr || id_copy != nullptr) &&
              menu_node_set(root, 0, "", false);
    if (ok) {
        root->children = rows;
        root->child_count = count;
        root->submenu = true;
        size_t i = 0;
        for (; ok && i < actions.count; i++) {
            ok = menu_node_set(&rows[i], (int32_t)i, actions.items[i].name, false);
        }
        if (ok && actions.count > 0 && own > 0) {
            ok = menu_node_set(&rows[i++], WINDOW_MENU_SEPARATOR, "", true);
        }
        if (ok && pin_row) {
            ok = pinned ? menu_node_set(&rows[i++], WINDOW_MENU_UNPIN, "Unpin from taskbar", false)
                        : menu_node_set(&rows[i++], WINDOW_MENU_PIN, "Pin to taskbar", false);
        }
        if (ok && t != nullptr) {
            ok = menu_node_set(&rows[i], WINDOW_MENU_CLOSE, "Close window", false);
        }
    } else {
        free(rows);
    }
    if (!ok) {
        tray_menu_free(root);
        app_actions_free(&actions);
        free(id_copy);
        return;
    }
    thumbnail_hide(p); // it would cover the menu
    p->menu.window = t;
    p->menu.launcher = t == nullptr;
    p->menu.app_id = id_copy;
    p->menu.actions = actions;
    menu_show(p, root, b, x, w, serial);
}

static void window_menu_clicked(struct palkki *p, int32_t id) {
    struct toplevel *t = p->menu.window;
    if (id == WINDOW_MENU_CLOSE && t != nullptr) {
        zwlr_foreign_toplevel_handle_v1_close(t->handle);
    } else if (id == WINDOW_MENU_PIN || id == WINDOW_MENU_UNPIN) {
        if (id == WINDOW_MENU_PIN) {
            pins_add(&p->pins, p->menu.app_id);
        } else {
            pins_remove(&p->pins, p->menu.app_id);
        }
        pins_save(&p->pins);
        schedule_redraw(p); // the buttons move
    } else if (id >= 0) {
        app_action_launch(&p->menu.actions, (size_t)id);
    }
    menu_close(p); // and update_hover: the buttons may have moved under the pointer
}

/* ---------- power menu ---------- */
/* Right click on the bar where there is no button or tray icon: a "Power" row whose submenu
 * has sleep, restart, shut down, through systemctl (logind decides whether the user may).
 * Opens above the pointer. */

static void power_menu_open(struct palkki *p, struct bar *b, int32_t x, uint32_t serial) {
    if (!popup_prepare(p)) {
        return;
    }
    static const char *const labels[POWER_ROWS] = {
        [POWER_SLEEP] = "Sleep",
        [POWER_RESTART] = "Restart",
        [POWER_SHUTDOWN] = "Shut down",
    };
    // "Change wallpaper…" needs a command to run and the D-Bus connection for the dialog
    bool wallpaper = p->cfg.wallpaper_command[0] != '\0' && p->tray_ok;
    size_t top_count = wallpaper ? 2 : 1;
    struct tray_menu_node *root = calloc(1, sizeof(*root));
    struct tray_menu_node *top = calloc(top_count, sizeof(*top));
    struct tray_menu_node *power = top != nullptr ? &top[top_count - 1] : nullptr;
    struct tray_menu_node *rows = calloc(POWER_ROWS, sizeof(*rows));
    bool ok =
        root != nullptr && top != nullptr && rows != nullptr && menu_node_set(root, 0, "", false);
    if (ok) {
        root->children = top;
        root->child_count = top_count;
        root->submenu = true;
        ok = menu_node_set(power, POWER_SUBMENU, "Power", false) &&
             (!wallpaper || menu_node_set(&top[0], MENU_WALLPAPER, "Change wallpaper…", false));
    } else {
        free(top);
    }
    if (ok) {
        power->children = rows;
        power->child_count = POWER_ROWS;
        power->submenu = true;
        for (int32_t i = 0; ok && i < POWER_ROWS; i++) {
            ok = menu_node_set(&rows[i], i, labels[i], false);
        }
    } else {
        free(rows);
    }
    if (!ok) {
        tray_menu_free(root);
        return;
    }
    thumbnail_hide(p);
    p->menu.power = true;
    menu_show(p, root, b, x, 1, serial);
}

/* The file dialog's answer: remembered for the next login, then handed to wallpaper_command. */
static void wallpaper_chosen(void *data, const char *file) {
    struct palkki *p = data;
    char state[PATH_MAX];
    char *line = (char *)file;
    if (state_file("wallpaper", state, true)) {
        lines_save(state, &line, 1);
    }
    if (p->cfg.wallpaper_command[0] != '\0') {
        // a newline, not `;`: the command may end in `&`
        char script[CONFIG_MAX_COMMAND + sizeof(CONFIG_MATUGEN_COMMAND) + 1];
        snprintf(script, sizeof(script), "%s%s%s", p->cfg.wallpaper_command,
                 p->cfg.matugen ? "\n" : "", p->cfg.matugen ? CONFIG_MATUGEN_COMMAND : "");
        char *argv[] = {"sh", "-c", script, "sh", line, nullptr};
        spawn_detached(argv);
    }
}

static void power_menu_clicked(struct palkki *p, int32_t id) {
    if (id == MENU_WALLPAPER) {
        menu_close(p);
        if (p->tray_ok) { // a dialog already open: this one stays
            portal_choose_image(&p->wallpaper_chooser, p->tray.bus, wallpaper_chosen, p);
        }
        return;
    }
    static const char *const verbs[POWER_ROWS] = {
        [POWER_SLEEP] = "suspend",
        [POWER_RESTART] = "reboot",
        [POWER_SHUTDOWN] = "poweroff",
    };
    menu_close(p);
    if (id >= 0 && id < POWER_ROWS) {
        char *argv[] = {"systemctl", (char *)verbs[id], nullptr};
        spawn_detached(argv);
    }
}

/* ---------- calendar ---------- */
/* Left click on the clock: a month grid above it, with ISO week numbers. ‹ and › (or the wheel)
 * change the month, the title goes back to this month. Names and the first weekday follow
 * LC_TIME. Opening it closes any menu and the other way round: only one popup holds the grab. */

/* Blurs what is behind a translucent calendar, as bar_update_blur does for the bar (`blur`);
 * applied by the commit that follows. */
static void calendar_update_blur(struct palkki *p, bool translucent) {
    struct calendar_popup *cal = &p->calendar;
    if (p->background_effect_manager == nullptr) {
        return;
    }
    bool want = translucent && p->cfg.blur && p->blur_capable;
    if (want == cal->blurred && (!want || cal->blur_r == p->cfg.corner_radius)) {
        return;
    }
    set_blur_region(p, &cal->effect, cal->surface, want ? CAL_WIDTH : 0, CAL_HEIGHT,
                    p->cfg.corner_radius);
    cal->blurred = want;
    cal->blur_r = p->cfg.corner_radius;
}

static void calendar_draw(struct palkki *p) {
    struct calendar_popup *cal = &p->calendar;
    if (!cal->open || !cal->configured) {
        return;
    }
    struct palkki_buffer *buf =
        acquire_free_buffer(cal->buffers, p->shm, CAL_WIDTH, CAL_HEIGHT, nullptr);
    if (buf == nullptr) {
        return;
    }
    struct canvas c = {.pixels = buf->pixels, .width = CAL_WIDTH, .height = CAL_HEIGHT};
    // translucent like the bar, unless `calendar_transparency = off`
    uint32_t opaque_bg = p->cfg.background | 0xff000000;
    bool translucent = p->cfg.calendar_transparency && opaque_bg != p->cfg.background;
    fill_rect(&c, 0, 0, c.width, c.height, translucent ? p->cfg.background : opaque_bg);

    // header: ‹ title ›, the arrows a cell wide at each end
    int32_t hy = CAL_PAD;
    int32_t title_x = CAL_PAD + CAL_CELL_W;
    int32_t title_w = c.width - 2 * CAL_PAD - 2 * CAL_CELL_W;
    if (cal->hover == CAL_PREV) {
        fill_rect(&c, CAL_PAD, hy, CAL_CELL_W, CAL_HEADER_H, p->cfg.button_active);
    } else if (cal->hover == CAL_NEXT) {
        fill_rect(&c, c.width - CAL_PAD - CAL_CELL_W, hy, CAL_CELL_W, CAL_HEADER_H,
                  p->cfg.button_active);
    } else if (cal->hover == CAL_TITLE) {
        fill_rect(&c, title_x, hy, title_w, CAL_HEADER_H, p->cfg.button_active);
    }
    draw_text_centered(&c, &p->font, CAL_PAD, hy, CAL_CELL_W, CAL_HEADER_H, "‹", p->cfg.text);
    draw_text_centered(&c, &p->font, c.width - CAL_PAD - CAL_CELL_W, hy, CAL_CELL_W, CAL_HEADER_H,
                       "›", p->cfg.text);
    char title[128];
    calendar_title(cal->shown, title, sizeof(title));
    draw_text_centered(&c, &p->font, title_x, hy, title_w, CAL_HEADER_H, title, p->cfg.text);

    // weekday names, over the day columns (the first column is the week number)
    int32_t gy = CAL_PAD + CAL_HEADER_H;
    char names[7][32];
    calendar_weekday_names(cal->first_wday, names);
    for (int i = 0; i < 7; i++) {
        draw_text_centered(&c, &p->font, CAL_PAD + (i + 1) * CAL_CELL_W, gy, CAL_CELL_W,
                           CAL_CELL_H, names[i], p->cfg.text_dim);
    }

    struct calendar_cell cells[CALENDAR_CELLS];
    int weeks[CALENDAR_ROWS];
    calendar_grid(cal->shown, cal->first_wday, cells, weeks);
    for (int r = 0; r < CALENDAR_ROWS; r++) {
        int32_t y = gy + (r + 1) * CAL_CELL_H;
        char text[8];
        snprintf(text, sizeof(text), "%d", weeks[r]);
        draw_text_centered(&c, small_font(p), CAL_PAD, y, CAL_CELL_W, CAL_CELL_H, text,
                           p->cfg.text_dim);
        for (int i = 0; i < 7; i++) {
            const struct calendar_cell *cell = &cells[r * 7 + i];
            int32_t x = CAL_PAD + (i + 1) * CAL_CELL_W;
            uint32_t fg = cell->in_month ? p->cfg.text : p->cfg.text_dim;
            if (cell->is_today) {
                fill_rect(&c, x + 2, y + 1, CAL_CELL_W - 4, CAL_CELL_H - 2, p->cfg.accent);
                fg = opaque_bg;
            }
            snprintf(text, sizeof(text), "%d", cell->day);
            draw_text_centered(&c, &p->font, x, y, CAL_CELL_W, CAL_CELL_H, text, fg);
        }
    }

    round_corners(&c, p->cfg.corner_radius);
    calendar_update_blur(p, translucent);
    surface_present(cal->surface, buf);
}

/* Which part of the header is at (x, y) in the popup. */
static enum calendar_part calendar_hit(double x, double y) {
    if (y < CAL_PAD || y >= CAL_PAD + CAL_HEADER_H || x < CAL_PAD || x >= CAL_WIDTH - CAL_PAD) {
        return CAL_NONE;
    }
    if (x < CAL_PAD + CAL_CELL_W) {
        return CAL_PREV;
    }
    if (x >= CAL_WIDTH - CAL_PAD - CAL_CELL_W) {
        return CAL_NEXT;
    }
    return CAL_TITLE;
}

static void calendar_close(struct palkki *p) {
    struct calendar_popup *cal = &p->calendar;
    if (!cal->open) {
        return;
    }
    if (p->pointer_surface == cal->surface) {
        p->pointer_surface = nullptr;
    }
    if (cal->effect != nullptr) {
        ext_background_effect_surface_v1_destroy(cal->effect);
    }
    xdg_popup_destroy(cal->popup);
    xdg_surface_destroy(cal->xdg_surface);
    wl_surface_destroy(cal->surface);
    for (int i = 0; i < BUFFER_COUNT; i++) {
        buffer_destroy(&cal->buffers[i]);
    }
    *cal = (struct calendar_popup){};
}

static void on_calendar_surface_configure(void *data, struct xdg_surface *xdg_surface,
                                          uint32_t serial) {
    struct palkki *p = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    p->calendar.configured = true;
    calendar_draw(p);
}

static const struct xdg_surface_listener calendar_surface_listener = {
    .configure = on_calendar_surface_configure,
};

static void on_calendar_popup_configure([[maybe_unused]] void *data,
                                        [[maybe_unused]] struct xdg_popup *popup,
                                        [[maybe_unused]] int32_t x, [[maybe_unused]] int32_t y,
                                        [[maybe_unused]] int32_t width,
                                        [[maybe_unused]] int32_t height) {}

static void on_calendar_popup_done(void *data, [[maybe_unused]] struct xdg_popup *popup) {
    struct palkki *p = data;
    // a click outside closed it: if that was the clock, stay closed. Unless the press came here
    // first (Hyprland's grab does that) and was already taken as the closing click.
    p->calendar_dismissed = !p->calendar.closing;
    calendar_close(p);
}

static void on_calendar_popup_repositioned([[maybe_unused]] void *data,
                                           [[maybe_unused]] struct xdg_popup *popup,
                                           [[maybe_unused]] uint32_t token) {}

static const struct xdg_popup_listener calendar_popup_listener = {
    .configure = on_calendar_popup_configure,
    .popup_done = on_calendar_popup_done,
    .repositioned = on_calendar_popup_repositioned,
};

static void calendar_open(struct palkki *p, struct bar *b, uint32_t serial) {
    if (!popup_prepare(p)) {
        return;
    }
    calendar_close(p);
    thumbnail_hide(p);
    struct calendar_popup *cal = &p->calendar;
    *cal = (struct calendar_popup){
        .open = true,
        .bar = b,
        .shown = calendar_today(),
        .first_wday = calendar_first_weekday(),
    };
    cal->surface = wl_compositor_create_surface(p->compositor);
    cal->xdg_surface = xdg_wm_base_get_xdg_surface(p->wm_base, cal->surface);
    xdg_surface_add_listener(cal->xdg_surface, &calendar_surface_listener, p);
    struct xdg_positioner *pos = xdg_wm_base_create_positioner(p->wm_base);
    xdg_positioner_set_size(pos, CAL_WIDTH, CAL_HEIGHT);
    // right on top of the clock, right edges lined up
    xdg_positioner_set_anchor_rect(pos, (int32_t)b->width - p->clock_width, 0, p->clock_width, 1);
    xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_TOP_RIGHT);
    xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_TOP_LEFT);
    xdg_positioner_set_constraint_adjustment(pos, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y);
    cal->popup = xdg_surface_get_popup(cal->xdg_surface, nullptr, pos);
    xdg_positioner_destroy(pos);
    xdg_popup_add_listener(cal->popup, &calendar_popup_listener, p);
    zwlr_layer_surface_v1_get_popup(b->layer_surface, cal->popup);
    xdg_popup_grab(cal->popup, p->seat, serial);
    wl_surface_commit(cal->surface); // no buffer yet: attached on configure
    schedule_redraw(p);              // light the clock
}

static void calendar_show_month(struct palkki *p, int delta) {
    if (delta == 0) {
        p->calendar.shown = calendar_today();
    } else {
        calendar_step(&p->calendar.shown, delta);
    }
    calendar_draw(p);
}

static void calendar_hover(struct palkki *p, double x, double y) {
    enum calendar_part part = x < 0 ? CAL_NONE : calendar_hit(x, y);
    if (part != p->calendar.hover) {
        p->calendar.hover = part;
        calendar_draw(p);
    }
}

static void calendar_click(struct palkki *p, double x, double y) {
    switch (calendar_hit(x, y)) {
    case CAL_PREV:
        calendar_show_month(p, -1);
        break;
    case CAL_NEXT:
        calendar_show_month(p, 1);
        break;
    case CAL_TITLE:
        calendar_show_month(p, 0);
        break;
    case CAL_NONE:
        break;
    }
}

static void calendar_scroll(struct palkki *p, double value) {
    struct calendar_popup *cal = &p->calendar;
    if ((value > 0) != (cal->scroll > 0)) {
        cal->scroll = 0; // turned around: start over
    }
    cal->scroll += value;
    int delta = (int)(cal->scroll / CAL_SCROLL_STEP);
    if (delta != 0) {
        cal->scroll -= delta * CAL_SCROLL_STEP;
        calendar_show_month(p, delta);
    }
}

/* ---------- Wi-Fi ---------- */
/*
 * The Wi-Fi icon between the tray and the clock, and its panel: an xdg_popup of the bar, like
 * the calendar, drawn here. A header with the radio switch and rescan, a status line, then the
 * networks. Clicking a row expands it in place to its buttons (Connect or Disconnect, Forget).
 * Passwords are asked for only when NetworkManager asks palkki, its secret agent: the row then
 * expands to a password field. Such a request has no input serial to open a grabbing popup with,
 * so while the panel is closed it shows as a dot on the icon until the user clicks it.
 *
 * Layout and hit testing are one walk over the panel (wifi_walk), drawing when given a canvas,
 * so the two can't disagree. The network list scrolls inside a fixed viewport.
 */

static bool wifi_hit_is(struct wifi_hit a, enum wifi_target target, int row) {
    return a.target == target && a.row == row;
}

static int wifi_level(uint8_t strength) {
    return strength >= 80 ? 4 : strength >= 55 ? 3 : strength >= 30 ? 2 : strength >= 5 ? 1 : 0;
}

/* The symbol's look for the device's state: the active network's signal, all dim when not
 * connected, slashed when Wi-Fi is off, faded while connecting. */
static void wifi_state_symbol(struct palkki *p, int *level, bool *slash, uint32_t *lit) {
    const struct wifi_network *n = wifi_active(&p->wifi);
    *level = 0;
    *slash = false;
    *lit = p->cfg.text;
    switch (wifi_state(&p->wifi)) {
    case WIFI_UNAVAILABLE:
        *slash = true;
        *lit = p->cfg.text_dim;
        break;
    case WIFI_DISCONNECTED:
        break;
    case WIFI_CONNECTING:
        *level = n != nullptr ? wifi_level(n->strength) : 4;
        *lit = p->cfg.text_dim; // not there yet
        break;
    case WIFI_CONNECTED:
        *level = n != nullptr ? wifi_level(n->strength) : 4;
        break;
    }
}

/* Unlit arcs: the text color, faint. */
static uint32_t wifi_unlit(const struct palkki *p) { return (p->cfg.text & 0xffffff) | 0x50000000; }

static void draw_wifi(struct palkki *p, struct bar *b, struct canvas *c) {
    if (wifi_width(p) == 0) {
        return;
    }
    int32_t x = wifi_slot_x(p, c->width);
    int32_t y = 1 + PAD;
    int32_t h = c->height - y - PAD;
    if (p->wifi_panel.open && p->wifi_panel.bar == b) {
        fill_rounded_rect(c, x, y, WIFI_SLOT_W, h, 4, p->cfg.button_active);
    }
    int level;
    bool slash;
    uint32_t lit;
    wifi_state_symbol(p, &level, &slash, &lit);
    draw_wifi_signal(c, x + (WIFI_SLOT_W - TRAY_ICON_SIZE) / 2, y + (h - TRAY_ICON_SIZE) / 2,
                     TRAY_ICON_SIZE, level, slash, lit, wifi_unlit(p));
    if (p->wifi.request.call != nullptr && !p->wifi_panel.open) {
        // NM waits for a password: the panel shows the field when opened
        fill_rounded_rect(c, x + WIFI_SLOT_W - 9, y + 1, 7, 7, 4, p->cfg.accent);
    }
}

/* ---------- Wi-Fi panel layout ---------- */

/* The minimum length of the secret asked for: WPA passphrases are 8 to 63 characters. */
static size_t wifi_secret_min(const struct palkki *p) {
    const char *key = p->wifi.request.key;
    return key != nullptr && strcmp(key, "psk") == 0 ? 8 : 1;
}

/* The row a pending password request belongs to: an index into the networks, -1 if its
 * network isn't in the list (it gets a row of its own at the top), -2 if nothing is asked. */
static int wifi_prompt_row(const struct palkki *p) {
    const struct wifi *w = &p->wifi;
    if (w->request.call == nullptr) {
        return -2;
    }
    for (size_t i = 0; i < w->network_count; i++) {
        if (strcmp(w->networks[i].ssid, w->request.ssid) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool wifi_row_expanded(const struct palkki *p, size_t i) {
    const char *e = p->wifi_panel.expanded;
    const struct wifi_network *n = &p->wifi.networks[i];
    return e != nullptr && !n->enterprise && !n->gone && strcmp(e, n->ssid) == 0;
}

static int32_t wifi_prompt_h(const struct palkki *p) {
    return (p->wifi.request.retry ? WIFI_ERROR_H : 0) + WIFI_FIELD_H + 2 * WIFI_GAP +
           WIFI_BUTTON_H + WIFI_GAP;
}

static constexpr int32_t WIFI_ACTIONS_H = WIFI_BUTTON_H + 2 * WIFI_GAP;
static constexpr int32_t WIFI_LIST_TOP = WIFI_PAD + WIFI_HEADER_H + WIFI_STATUS_H + 1;

/* One pass over the panel: measures it, hit-tests (hx, hy), and draws when c is set. */
struct wifi_walk {
    struct palkki *p;
    struct canvas *c;   // the whole panel; nullptr to only measure and hit-test
    struct canvas list; // the list's viewport within it, drawn scrolled
    double hx, hy;      // the point to hit-test, in panel coordinates; hx < 0: none
    struct wifi_hit hit;
    int32_t view_h;               // the viewport's height (when drawing or hit-testing)
    int32_t content_h;            // the list's whole height (measured)
    int32_t prompt_y0, prompt_y1; // the password field's row in list coordinates; -1: none
};

static bool in_rect(double x, double y, int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* A list element at (x, y, w, h) in list coordinates: hit-tests it, true if the caller should
 * draw it (on wk->list, at y - scroll). */
static bool walk_list_item(struct wifi_walk *wk, int32_t x, int32_t y, int32_t w, int32_t h,
                           enum wifi_target target, int row) {
    double ly = wk->hy - WIFI_LIST_TOP;
    if (target != WT_NONE && wk->hx >= 0 && ly >= 0 && ly < wk->view_h &&
        in_rect(wk->hx, ly + wk->p->wifi_panel.scroll, x, y, w, h)) {
        wk->hit = (struct wifi_hit){target, row};
    }
    return wk->c != nullptr;
}

/* a mixed toward b by t (0-255), straight colors, alpha too. */
static uint32_t mix_color(uint32_t a, uint32_t b, uint32_t t) {
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        uint32_t ca = (a >> shift) & 0xff, cb = (b >> shift) & 0xff;
        out |= ((ca * (255 - t) + cb * t) / 255) << shift;
    }
    return out;
}

/* A button in the list, its right edge at right: returns its left edge. */
static int32_t walk_button(struct wifi_walk *wk, int32_t right, int32_t y, const char *label,
                           enum wifi_target target, int row, bool primary, bool enabled) {
    struct palkki *p = wk->p;
    int32_t w = text_width(&p->font, label) + 28;
    w = w < 84 ? 84 : w;
    int32_t x = right - w;
    if (walk_list_item(wk, x, y, w, WIFI_BUTTON_H, enabled ? target : WT_NONE, row)) {
        bool hover = enabled && wifi_hit_is(p->wifi_panel.hover, target, row);
        // Buttons sit on the open row, which is `button`. They are that mixed toward the text
        // color, and more so when hovered, not `button_active`: a theme (matugen's) may make
        // that darker than `button`, and the button would sink into the row instead.
        uint32_t fill = primary && enabled ? p->cfg.accent : p->cfg.button;
        fill = mix_color(fill, p->cfg.text, primary && enabled ? hover ? 70 : 0 : hover ? 60 : 25);
        int32_t sy = y - p->wifi_panel.scroll;
        fill_rounded_rect(&wk->list, x, sy, w, WIFI_BUTTON_H, 6, fill);
        uint32_t fg = !enabled  ? p->cfg.text_dim
                      : primary ? p->cfg.background | 0xff000000
                                : p->cfg.text;
        draw_text_centered(&wk->list, &p->font, x, sy, w, WIFI_BUTTON_H, label, fg);
    }
    return x;
}

/* A small padlock, w x h about 9 x 11, its top left at (x, y). */
static void draw_lock(struct canvas *c, int32_t x, int32_t y, uint32_t color) {
    fill_rect(c, x + 2, y, 5, 1, color);
    fill_rect(c, x + 1, y + 1, 1, 4, color);
    fill_rect(c, x + 7, y + 1, 1, 4, color);
    fill_rounded_rect(c, x, y + 5, 9, 7, 2, color);
}

/* The password field and its buttons, at list y within width (x0, x0 + w). */
static void walk_prompt(struct wifi_walk *wk, int32_t x0, int32_t w, int32_t y, int row) {
    struct palkki *p = wk->p;
    struct wifi_panel *wp = &p->wifi_panel;
    wk->prompt_y0 = y - WIFI_ROW_H;
    wk->prompt_y1 = y + wifi_prompt_h(p);
    if (p->wifi.request.retry) {
        if (wk->c != nullptr) {
            draw_text(&wk->list, small_font(p), x0, y - wp->scroll, WIFI_ERROR_H, w,
                      "Wrong password, try again", p->cfg.accent);
        }
        y += WIFI_ERROR_H;
    }
    y += WIFI_GAP;
    if (walk_list_item(wk, x0, y, w, WIFI_FIELD_H, WT_FIELD, row)) {
        int32_t sy = y - wp->scroll;
        fill_rounded_rect(&wk->list, x0, sy, w, WIFI_FIELD_H, 6, p->cfg.accent);
        fill_rounded_rect(&wk->list, x0 + 1, sy + 1, w - 2, WIFI_FIELD_H - 2, 5,
                          p->cfg.background | 0xff000000);
    }
    // "Show"/"Hide" at the field's right end
    const char *show_label = wp->show_password ? "Hide" : "Show";
    int32_t show_w = text_width(small_font(p), show_label) + 16;
    int32_t show_x = x0 + w - show_w - 3;
    if (walk_list_item(wk, show_x, y + 3, show_w, WIFI_FIELD_H - 6, WT_SHOW, row)) {
        int32_t sy = y + 3 - wp->scroll;
        if (wifi_hit_is(wp->hover, WT_SHOW, row)) {
            fill_rounded_rect(&wk->list, show_x, sy, show_w, WIFI_FIELD_H - 6, 4,
                              p->cfg.button_active);
        }
        draw_text_centered(&wk->list, small_font(p), show_x, sy, show_w, WIFI_FIELD_H - 6,
                           show_label, p->cfg.text_dim);
    }
    if (wk->c != nullptr) {
        // the text, or a dot per character; the end of it when it doesn't fit
        char masked[WIFI_PASSWORD_MAX * 3 + 1];
        const char *text = wp->password;
        if (!wp->show_password) {
            size_t n = 0, chars = 0;
            for (size_t i = 0; i < wp->password_len; i++) {
                chars += (wp->password[i] & 0xc0) != 0x80;
            }
            for (size_t i = 0; i < chars; i++) {
                memcpy(masked + n, "•", 3);
                n += 3;
            }
            masked[n] = '\0';
            text = masked;
        }
        int32_t tx = x0 + 10, avail = show_x - tx - 6;
        while (*text != '\0' && text_width(&p->font, text) > avail) {
            text++;
            while ((*text & 0xc0) == 0x80) {
                text++;
            }
        }
        int32_t sy = y - wp->scroll;
        bool selected = wp->password_selected && wp->password_len > 0;
        if (selected) {
            // opaque, mixed from the field's own color: a translucent fill would cut through it
            fill_rounded_rect(&wk->list, tx - 2, sy + 5, text_width(&p->font, text) + 4,
                              WIFI_FIELD_H - 10, 3,
                              mix_color(p->cfg.background | 0xff000000, p->cfg.accent, 110));
        }
        if (*text == '\0' && wp->password_len == 0) {
            draw_text(&wk->list, &p->font, tx, sy, WIFI_FIELD_H, avail, "Password",
                      p->cfg.text_dim);
        } else {
            draw_text(&wk->list, &p->font, tx, sy, WIFI_FIELD_H, avail, text, p->cfg.text);
        }
        if (!selected) {
            int32_t caret = tx + (wp->password_len == 0 ? 0 : text_width(&p->font, text) + 1);
            fill_rect(&wk->list, caret, sy + 7, 1, WIFI_FIELD_H - 14, p->cfg.text);
        }
        if (!wp->show_password) {
            explicit_bzero(masked, sizeof(masked)); // its length is the password's
        }
    }
    y += WIFI_FIELD_H + WIFI_GAP;
    int32_t right = x0 + w;
    right = walk_button(wk, right, y, "Connect", WT_SUBMIT, row, true,
                        wp->password_len >= wifi_secret_min(p)) -
            WIFI_GAP;
    walk_button(wk, right, y, "Cancel", WT_CANCEL, row, false, true);
}

/* A network's row at list y: its icon, name, what it is, and when expanded its buttons or the
 * password field. Returns the row's height. */
static int32_t walk_row(struct wifi_walk *wk, int32_t y, int row, const struct wifi_network *n,
                        const char *ssid, bool prompt) {
    struct palkki *p = wk->p;
    struct wifi_panel *wp = &p->wifi_panel;
    bool expanded = prompt || (n != nullptr && wifi_row_expanded(p, (size_t)row));
    int32_t h = WIFI_ROW_H + (prompt ? wifi_prompt_h(p) : expanded ? WIFI_ACTIONS_H : 0);
    int32_t x0 = WIFI_PAD, w = WIFI_W - 2 * WIFI_PAD;
    bool clickable = n != nullptr && !n->enterprise && !n->gone && !prompt;
    bool dim = n != nullptr && (n->enterprise || n->gone);
    walk_list_item(wk, x0, y, w, WIFI_ROW_H, clickable ? WT_ROW : WT_NONE, row);
    if (wk->c != nullptr) {
        int32_t sy = y - wp->scroll;
        if (expanded) {
            fill_rounded_rect(&wk->list, x0, sy, w, h, 8, p->cfg.button);
        }
        // an open row keeps one color: lighting its top part as the pointer passes would make
        // the row seem to change under its buttons
        if (clickable && !expanded && wifi_hit_is(wp->hover, WT_ROW, row)) {
            fill_rounded_rect(&wk->list, x0, sy, w, WIFI_ROW_H, 8, p->cfg.button_active);
        }
        int level = n != nullptr ? wifi_level(n->strength) : 0;
        uint32_t lit = dim ? p->cfg.text_dim : p->cfg.text;
        draw_wifi_signal(&wk->list, x0 + 8, sy + (WIFI_ROW_H - WIFI_ICON_SIZE) / 2, WIFI_ICON_SIZE,
                         level, false, lit, wifi_unlit(p));
        int32_t tx = x0 + 8 + WIFI_ICON_SIZE + 10;
        int32_t tw = x0 + w - tx - 24;
        bool active = n != nullptr && n->active;
        draw_text(&wk->list, &p->font, tx, sy + 4, 18, tw, ssid,
                  dim ? p->cfg.text_dim : p->cfg.text);
        const char *what;
        if (n == nullptr) {
            what = "Asks for a password";
        } else if (n->gone) {
            what = "Out of range"; // kept in its place until the panel closes
        } else if (n->enterprise) {
            what = "Enterprise (not supported)";
        } else if (active) {
            what = wifi_state(&p->wifi) == WIFI_CONNECTED ? "Connected" : "Connecting…";
        } else if (n->saved) {
            what = "Saved";
        } else {
            what = n->secured ? "Secured" : "Open";
        }
        draw_text(&wk->list, small_font(p), tx, sy + 22, 16, tw, what,
                  active ? p->cfg.accent : p->cfg.text_dim);
        if (n == nullptr || (n->secured && !n->gone)) {
            draw_lock(&wk->list, x0 + w - 20, sy + (WIFI_ROW_H - 12) / 2, p->cfg.text_dim);
        }
    }
    int32_t ey = y + WIFI_ROW_H;
    if (prompt) {
        walk_prompt(wk, x0 + 10, w - 20, ey, row);
    } else if (expanded) {
        int32_t right = x0 + w - 10, by = ey + WIFI_GAP / 2;
        if (n->active) {
            right = walk_button(wk, right, by, "Disconnect", WT_DISCONNECT, row, false, true);
        } else {
            right = walk_button(wk, right, by, "Connect", WT_CONNECT, row, true, true);
        }
        if (n->saved) {
            walk_button(wk, right - WIFI_GAP, by, "Forget", WT_FORGET, row, false, true);
        }
    }
    return h;
}

static double monotonic_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* The rescan button's square in the panel, left of the switch. */
static void wifi_rescan_box(int32_t *x, int32_t *y, int32_t *size) {
    *size = WIFI_HEADER_H - 6;
    *x = WIFI_W - WIFI_PAD - 4 - WIFI_SWITCH_W - 10 - *size;
    *y = WIFI_PAD + 3;
}

/* The rescan button over the panel's background: its hover circle and the icon, turned by the
 * time since the scan started. All of it is inside its square, so a spin frame redraws just
 * this. */
static void wifi_draw_rescan(struct palkki *p, struct canvas *c) {
    struct wifi_panel *wp = &p->wifi_panel;
    int32_t x, y, rs;
    wifi_rescan_box(&x, &y, &rs);
    if (wifi_hit_is(wp->hover, WT_RESCAN, -1)) {
        // toward the text color, like the panel's buttons (`button_active` may be darker)
        fill_rounded_rect(c, x, y, rs, rs, rs / 2, mix_color(p->cfg.background, p->cfg.text, 40));
    }
    float turn = 0;
    if (wp->spinning) {
        double t = (monotonic_seconds() - wp->spin_since) / WIFI_SPIN_PERIOD;
        turn = (float)(t - floor(t));
    }
    int32_t icon = 18;
    // dim only when a scan runs but the spin gave up on it
    draw_refresh(c, x + (rs - icon) / 2, y + (rs - icon) / 2, icon, turn,
                 p->wifi.scanning && !wp->spinning ? p->cfg.text_dim : p->cfg.text);
}

/* The header, status line and list. */
static void wifi_walk(struct wifi_walk *wk) {
    struct palkki *p = wk->p;
    struct wifi *w = &p->wifi;
    struct wifi_panel *wp = &p->wifi_panel;
    wk->hit = (struct wifi_hit){WT_NONE, -1};
    wk->prompt_y0 = wk->prompt_y1 = -1;

    // header: "Wi-Fi", then rescan and the switch at the right
    int32_t hy = WIFI_PAD;
    int32_t sw_x = WIFI_W - WIFI_PAD - 4 - WIFI_SWITCH_W;
    int32_t sw_y = hy + (WIFI_HEADER_H - WIFI_SWITCH_H) / 2;
    int32_t rs, rs_x, rs_y;
    wifi_rescan_box(&rs_x, &rs_y, &rs);
    if (wk->hx >= 0) {
        if (in_rect(wk->hx, wk->hy, sw_x - 4, hy, WIFI_SWITCH_W + 8, WIFI_HEADER_H)) {
            wk->hit = (struct wifi_hit){WT_SWITCH, -1};
        } else if (w->enabled && in_rect(wk->hx, wk->hy, rs_x, rs_y, rs, rs)) {
            wk->hit = (struct wifi_hit){WT_RESCAN, -1};
        }
    }
    if (wk->c != nullptr) {
        struct canvas *c = wk->c;
        draw_text(c, &p->font, WIFI_PAD + 6, hy, WIFI_HEADER_H, 120, "Wi-Fi", p->cfg.text);
        if (w->enabled) {
            wifi_draw_rescan(p, c);
        }
        uint32_t track = w->enabled ? p->cfg.accent : p->cfg.button;
        fill_rounded_rect(c, sw_x, sw_y, WIFI_SWITCH_W, WIFI_SWITCH_H, WIFI_SWITCH_H / 2, track);
        if (wifi_hit_is(wp->hover, WT_SWITCH, -1)) {
            blend_rect(c, sw_x + WIFI_SWITCH_H / 2, sw_y, WIFI_SWITCH_W - WIFI_SWITCH_H, 1,
                       p->cfg.text, 60);
        }
        int32_t knob = WIFI_SWITCH_H - 6;
        int32_t kx = w->enabled ? sw_x + WIFI_SWITCH_W - 3 - knob : sw_x + 3;
        fill_rounded_rect(c, kx, sw_y + 3, knob, knob, knob / 2,
                          w->enabled ? p->cfg.background | 0xff000000 : p->cfg.text_dim);

        // status line
        char status[192];
        const struct wifi_network *active = wifi_active(w);
        switch (wifi_state(w)) {
        case WIFI_UNAVAILABLE:
            snprintf(status, sizeof(status), "%s", w->enabled ? "Unavailable" : "Off");
            break;
        case WIFI_DISCONNECTED:
            snprintf(status, sizeof(status), "Not connected");
            break;
        case WIFI_CONNECTING:
            snprintf(status, sizeof(status), "Connecting to %s…",
                     active != nullptr ? active->ssid : "a network");
            break;
        case WIFI_CONNECTED:
            snprintf(status, sizeof(status), "Connected to %s",
                     active != nullptr ? active->ssid : "a network");
            break;
        }
        draw_text(c, small_font(p), WIFI_PAD + 6, hy + WIFI_HEADER_H, WIFI_STATUS_H,
                  WIFI_W - 2 * WIFI_PAD - 12, status, p->cfg.text_dim);
        fill_rect(c, WIFI_PAD, WIFI_LIST_TOP - 1, WIFI_W - 2 * WIFI_PAD, 1, p->cfg.button);
    }

    // the list
    int prompt_row = wifi_prompt_row(p);
    int32_t y = WIFI_GAP;
    if (prompt_row == -1) {
        y += walk_row(wk, y, -1, nullptr, w->request.ssid, true);
    }
    if (w->enabled) {
        for (size_t i = 0; i < w->network_count; i++) {
            y +=
                walk_row(wk, y, (int)i, &w->networks[i], w->networks[i].ssid, prompt_row == (int)i);
        }
    }
    if (y == WIFI_GAP) {
        // nothing to list: say why
        const char *msg = !w->enabled ? "Wi-Fi is off" : w->scanning ? "Scanning…" : "No networks";
        if (wk->c != nullptr) {
            draw_text_centered(&wk->list, &p->font, 0, y - wp->scroll, WIFI_W, WIFI_ROW_H, msg,
                               p->cfg.text_dim);
        }
        y += WIFI_ROW_H;
    }
    wk->content_h = y + WIFI_GAP;
}

/*
 * Measures the list (without drawing), keeps the scroll in range and the password field in
 * view when asked to, and returns the panel's height. That height doesn't depend on the list:
 * the popup sits above the bar, so a list growing as scan results come in would grow the panel
 * upward and move every row under the pointer, and a click meant for one network would land on
 * another. The list scrolls in a viewport of eight rows instead.
 */
static int32_t wifi_panel_layout(struct palkki *p, struct wifi_walk *wk) {
    struct wifi_panel *wp = &p->wifi_panel;
    *wk = (struct wifi_walk){.p = p, .hx = -1};
    wifi_walk(wk);
    int32_t max_view = WIFI_VISIBLE_ROWS * WIFI_ROW_H + 2 * WIFI_GAP; // the list's own padding
    wk->view_h = max_view;
    if (wp->reveal && wk->prompt_y0 >= 0) {
        if (wk->prompt_y1 > wp->scroll + wk->view_h) {
            wp->scroll = wk->prompt_y1 - wk->view_h;
        }
        if (wk->prompt_y0 < wp->scroll) {
            wp->scroll = wk->prompt_y0;
        }
    }
    wp->reveal = false;
    int32_t max_scroll = wk->content_h > wk->view_h ? wk->content_h - wk->view_h : 0;
    wp->scroll = wp->scroll > max_scroll ? max_scroll : wp->scroll < 0 ? 0 : wp->scroll;
    return WIFI_LIST_TOP + wk->view_h + WIFI_PAD;
}

static struct wifi_hit wifi_panel_hit(struct palkki *p, double x, double y) {
    struct wifi_walk wk;
    wifi_panel_layout(p, &wk);
    if (x < 0 || y < 0 || x >= WIFI_W || y >= p->wifi_panel.height) {
        return (struct wifi_hit){WT_NONE, -1};
    }
    wk.hx = x;
    wk.hy = y;
    wifi_walk(&wk);
    return wk.hit;
}

/* ---------- Wi-Fi panel surface ---------- */

/* Places a panel of the bar w x h above the icon at (icon_x, icon_w), their right edges lined up
 * (the clock is to their right). */
static struct xdg_positioner *panel_positioner(struct palkki *p, int32_t icon_x, int32_t icon_w,
                                               int32_t w, int32_t h) {
    struct xdg_positioner *pos = xdg_wm_base_create_positioner(p->wm_base);
    xdg_positioner_set_size(pos, w, h);
    xdg_positioner_set_anchor_rect(pos, icon_x, 0, icon_w, 1);
    xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_TOP_RIGHT);
    xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_TOP_LEFT);
    xdg_positioner_set_offset(pos, 0, -THUMB_GAP);
    xdg_positioner_set_constraint_adjustment(pos, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y);
    return pos;
}

/* The panel's background: translucent like the bar, unless `wifi_transparency = off`. */
static uint32_t wifi_panel_bg(const struct palkki *p, bool *translucent) {
    uint32_t opaque_bg = p->cfg.background | 0xff000000;
    *translucent = p->cfg.wifi_transparency && opaque_bg != p->cfg.background;
    return *translucent ? p->cfg.background : opaque_bg;
}

/* Starts or stops the spin as NM's scan starts and ends (or runs too long). */
static void wifi_spin_update(struct palkki *p) {
    struct wifi_panel *wp = &p->wifi_panel;
    bool scanning = p->wifi.scanning && p->wifi.enabled;
    if (!scanning) {
        wp->spinning = false;
        wp->spin_timed_out = false;
    } else if (!wp->spinning && !wp->spin_timed_out) {
        wp->spinning = true;
        wp->spin_since = monotonic_seconds();
    } else if (wp->spinning && monotonic_seconds() - wp->spin_since > WIFI_SPIN_MAX) {
        wp->spinning = false;
        wp->spin_timed_out = true;
    }
}

static const struct wl_callback_listener wifi_frame_listener;

/* Asks for a frame callback for the commit that follows, when the icon is spinning. */
static void wifi_spin_request_frame(struct palkki *p) {
    struct wifi_panel *wp = &p->wifi_panel;
    if (!wp->spinning || wp->frame != nullptr) {
        return;
    }
    wp->frame = wl_surface_frame(wp->surface);
    wl_callback_add_listener(wp->frame, &wifi_frame_listener, p);
}

/* Redraws the panel. */
static void wifi_panel_draw(struct palkki *p) {
    struct wifi_panel *wp = &p->wifi_panel;
    if (!wp->open) {
        return;
    }
    wifi_spin_update(p);
    struct wifi_walk wk;
    wifi_panel_layout(p, &wk);
    if (!wp->configured) {
        return;
    }
    struct palkki_buffer *buf =
        acquire_free_buffer(wp->buffers, p->shm, WIFI_W, wp->height, nullptr);
    if (buf == nullptr) {
        return; // both busy: the next change draws it
    }
    struct canvas c = {.pixels = buf->pixels, .width = WIFI_W, .height = wp->height};
    bool translucent;
    fill_rect(&c, 0, 0, c.width, c.height, wifi_panel_bg(p, &translucent));
    wk.c = &c;
    int32_t view_h = wp->height - WIFI_LIST_TOP - WIFI_PAD;
    wk.view_h = view_h < 0 ? 0 : view_h;
    wk.list = (struct canvas){
        .pixels = c.pixels + (size_t)WIFI_LIST_TOP * WIFI_W, .width = WIFI_W, .height = wk.view_h};
    wifi_walk(&wk);
    if (wk.content_h > wk.view_h && wk.view_h > 0) {
        // scrollbar along the right edge
        int32_t bar_h = wk.view_h * wk.view_h / wk.content_h;
        int32_t bar_y = wp->scroll * (wk.view_h - bar_h) / (wk.content_h - wk.view_h);
        fill_rounded_rect(&wk.list, WIFI_W - 5, bar_y, 3, bar_h, 1, p->cfg.text_dim);
    }
    round_corners(&c, p->cfg.corner_radius);
    surface_blur_update(p, &wp->blur, wp->surface, translucent, WIFI_W, wp->height);
    wifi_spin_request_frame(p);
    surface_present(wp->surface, buf);
    wp->front = buf;
    wp->buffer_gen[buf - wp->buffers] = ++wp->gen;
}

/* A spin frame: only the rescan button's square is drawn, damaged and recomposited. */
static void wifi_panel_spin(struct palkki *p) {
    struct wifi_panel *wp = &p->wifi_panel;
    if (!wp->open || !wp->configured || wp->front == nullptr) {
        return;
    }
    struct palkki_buffer *buf =
        acquire_free_buffer(wp->buffers, p->shm, WIFI_W, wp->height, nullptr);
    if (buf == nullptr) {
        return; // both busy (rare with frame callbacks): the next change redraws it all
    }
    size_t i = (size_t)(buf - wp->buffers);
    if (wp->buffer_gen[i] != wp->gen) {
        // it holds an older full draw (or nothing): catch up with the one on screen, once
        memcpy(buf->pixels, wp->front->pixels, buf->size);
        wp->buffer_gen[i] = wp->gen;
    }
    struct canvas c = {.pixels = buf->pixels, .width = WIFI_W, .height = wp->height};
    int32_t x, y, rs;
    wifi_rescan_box(&x, &y, &rs);
    bool translucent;
    fill_rect(&c, x, y, rs, rs, wifi_panel_bg(p, &translucent));
    wifi_draw_rescan(p, &c);
    wifi_spin_request_frame(p);
    wl_surface_attach(wp->surface, buf->wl_buffer, 0, 0);
    wl_surface_damage_buffer(wp->surface, x, y, rs, rs);
    wl_surface_commit(wp->surface);
    buf->busy = true;
    wp->front = buf;
}

static void on_wifi_frame(void *data, struct wl_callback *callback,
                          [[maybe_unused]] uint32_t time) {
    struct palkki *p = data;
    struct wifi_panel *wp = &p->wifi_panel;
    wl_callback_destroy(callback);
    wp->frame = nullptr;
    bool was = wp->spinning;
    wifi_spin_update(p);
    if (wp->spinning) {
        wifi_panel_spin(p);
    } else if (was) {
        wifi_panel_draw(p); // gave up waiting: the icon stands still, dimmed
    }
}

static const struct wl_callback_listener wifi_frame_listener = {.done = on_wifi_frame};

static void wifi_password_clear(struct wifi_panel *wp) {
    explicit_bzero(wp->password, sizeof(wp->password));
    wp->password_len = 0;
    wp->show_password = false;
    wp->password_selected = false;
}

static void wifi_panel_close(struct palkki *p) {
    struct wifi_panel *wp = &p->wifi_panel;
    if (!wp->open) {
        return;
    }
    bool cancel = wp->request_seen && p->wifi.request.call != nullptr;
    if (p->pointer_surface == wp->surface) {
        p->pointer_surface = nullptr;
    }
    if (p->keyboard_surface == wp->surface) {
        p->keyboard_surface = nullptr;
    }
    surface_blur_destroy(&wp->blur);
    if (wp->frame != nullptr) {
        wl_callback_destroy(wp->frame);
    }
    xdg_popup_destroy(wp->popup);
    xdg_surface_destroy(wp->xdg_surface);
    wl_surface_destroy(wp->surface);
    for (int i = 0; i < BUFFER_COUNT; i++) {
        buffer_destroy(&wp->buffers[i]);
    }
    free(wp->expanded);
    wifi_password_clear(wp);
    *wp = (struct wifi_panel){};
    wifi_hold_order(&p->wifi, false); // sorted again for the next time
    if (cancel) {
        // the user saw the question and closed the panel: that's no (and NM stops waiting)
        wifi_secrets_cancel(&p->wifi);
    }
    schedule_redraw(p);
}

static void on_wifi_surface_configure(void *data, struct xdg_surface *xdg_surface,
                                      uint32_t serial) {
    struct palkki *p = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    p->wifi_panel.configured = true;
    wifi_panel_draw(p);
}

static const struct xdg_surface_listener wifi_surface_listener = {
    .configure = on_wifi_surface_configure,
};

static void on_wifi_popup_configure([[maybe_unused]] void *data,
                                    [[maybe_unused]] struct xdg_popup *popup,
                                    [[maybe_unused]] int32_t x, [[maybe_unused]] int32_t y,
                                    [[maybe_unused]] int32_t width,
                                    [[maybe_unused]] int32_t height) {}

static void on_wifi_popup_done(void *data, [[maybe_unused]] struct xdg_popup *popup) {
    struct palkki *p = data;
    // a click outside closed it: if that was the icon, stay closed (as the calendar does)
    p->wifi_dismissed = !p->wifi_panel.closing;
    wifi_panel_close(p);
}

static void on_wifi_popup_repositioned([[maybe_unused]] void *data,
                                       [[maybe_unused]] struct xdg_popup *popup,
                                       [[maybe_unused]] uint32_t token) {}

static const struct xdg_popup_listener wifi_popup_listener = {
    .configure = on_wifi_popup_configure,
    .popup_done = on_wifi_popup_done,
    .repositioned = on_wifi_popup_repositioned,
};

/* A pending password request is shown in the panel: its row expanded to the field. */
static void wifi_panel_show_request(struct palkki *p) {
    struct wifi_panel *wp = &p->wifi_panel;
    if (p->wifi.request.call == nullptr) {
        return;
    }
    replace_str(&wp->expanded, p->wifi.request.ssid);
    wp->request_seen = true;
    wp->reveal = true;
}

static void wifi_panel_open(struct palkki *p, struct bar *b, uint32_t serial) {
    if (!popup_prepare(p)) {
        return;
    }
    calendar_close(p);
    thumbnail_hide(p);
    struct wifi_panel *wp = &p->wifi_panel;
    *wp = (struct wifi_panel){.open = true, .bar = b, .hover = {WT_NONE, -1}};
    wifi_panel_show_request(p);
    struct wifi_walk wk;
    wp->height = wifi_panel_layout(p, &wk);
    wp->surface = wl_compositor_create_surface(p->compositor);
    wp->xdg_surface = xdg_wm_base_get_xdg_surface(p->wm_base, wp->surface);
    xdg_surface_add_listener(wp->xdg_surface, &wifi_surface_listener, p);
    struct xdg_positioner *pos =
        panel_positioner(p, wifi_slot_x(p, (int32_t)b->width), WIFI_SLOT_W, WIFI_W, wp->height);
    wp->popup = xdg_surface_get_popup(wp->xdg_surface, nullptr, pos);
    xdg_positioner_destroy(pos);
    xdg_popup_add_listener(wp->popup, &wifi_popup_listener, p);
    zwlr_layer_surface_v1_get_popup(b->layer_surface, wp->popup);
    xdg_popup_grab(wp->popup, p->seat, serial);
    wl_surface_commit(wp->surface); // no buffer yet: attached on configure
    // rows stay where they are while it is open: a scan re-sorting them (by signal) would move
    // the one about to be clicked
    wifi_hold_order(&p->wifi, true);
    wifi_scan(&p->wifi);
    schedule_redraw(p); // light the icon
}

static void wifi_panel_hover(struct palkki *p, double x, double y) {
    struct wifi_hit hit = x < 0 ? (struct wifi_hit){WT_NONE, -1} : wifi_panel_hit(p, x, y);
    if (!wifi_hit_is(hit, p->wifi_panel.hover.target, p->wifi_panel.hover.row)) {
        p->wifi_panel.hover = hit;
        wifi_panel_draw(p);
    }
}

static void wifi_submit(struct palkki *p) {
    struct wifi_panel *wp = &p->wifi_panel;
    if (p->wifi.request.call == nullptr || wp->password_len < wifi_secret_min(p)) {
        return;
    }
    wifi_secrets_reply(&p->wifi, wp->password); // wipes it
    wifi_password_clear(wp);
}

static void wifi_panel_click(struct palkki *p, double x, double y) {
    struct wifi_panel *wp = &p->wifi_panel;
    struct wifi_hit hit = wifi_panel_hit(p, x, y);
    const struct wifi_network *n = hit.row >= 0 && (size_t)hit.row < p->wifi.network_count
                                       ? &p->wifi.networks[hit.row]
                                       : nullptr;
    switch (hit.target) {
    case WT_SWITCH:
        wifi_set_enabled(&p->wifi, !p->wifi.enabled);
        break;
    case WT_RESCAN:
        wifi_scan(&p->wifi);
        break;
    case WT_ROW:
        if (n != nullptr && wp->expanded != nullptr && strcmp(wp->expanded, n->ssid) == 0) {
            replace_str(&wp->expanded, nullptr);
        } else if (n != nullptr) {
            replace_str(&wp->expanded, n->ssid);
            wp->reveal = true;
        }
        break;
    case WT_CONNECT:
        if (n != nullptr) {
            wifi_connect(&p->wifi, n->ssid);
        }
        break;
    case WT_DISCONNECT:
        wifi_disconnect(&p->wifi);
        break;
    case WT_FORGET:
        if (n != nullptr) {
            wifi_forget(&p->wifi, n->ssid);
            replace_str(&wp->expanded, nullptr);
        }
        break;
    case WT_SHOW:
        wp->show_password = !wp->show_password;
        break;
    case WT_CANCEL:
        wifi_password_clear(wp);
        wifi_secrets_cancel(&p->wifi);
        break;
    case WT_SUBMIT:
        wifi_submit(p);
        break;
    case WT_FIELD:
        if (!wp->password_selected) {
            return;
        }
        wp->password_selected = false; // a click in the field drops Ctrl+A's selection
        break;
    case WT_NONE:
        return;
    }
    wp->hover = wifi_panel_hit(p, x, y); // the layout may have moved under the pointer
    wifi_panel_draw(p);
}

/* Scrolls the list by px (wheel notches arrive as rows). */
static void wifi_panel_scroll(struct palkki *p, double px) {
    struct wifi_panel *wp = &p->wifi_panel;
    int32_t old = wp->scroll;
    wp->scroll += (int32_t)px;
    struct wifi_walk wk;
    wifi_panel_layout(p, &wk); // clamps it
    if (wp->scroll != old) {
        wp->hover = wifi_panel_hit(p, p->pointer_x, p->pointer_y);
        wifi_panel_draw(p);
    }
}

static void wifi_password_append(struct wifi_panel *wp, const char *utf8) {
    size_t n = strlen(utf8);
    if (wp->password_len + n < sizeof(wp->password)) {
        memcpy(wp->password + wp->password_len, utf8, n);
        wp->password_len += n;
        wp->password[wp->password_len] = '\0';
    }
}

/* A key pressed (or repeating) while the panel has the keyboard. */
static void wifi_panel_key(struct palkki *p, xkb_keysym_t sym, const char *utf8, bool ctrl) {
    struct wifi_panel *wp = &p->wifi_panel;
    bool asking = p->wifi.request.call != nullptr && wp->request_seen;
    if (sym == XKB_KEY_Escape) {
        if (asking) {
            wifi_password_clear(wp);
            wifi_secrets_cancel(&p->wifi);
        } else {
            wifi_panel_close(p);
        }
        return;
    }
    if (!asking) {
        return;
    }
    if ((sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) || sym == XKB_KEY_ISO_Level3_Shift ||
        sym == XKB_KEY_ISO_Level5_Shift || sym == XKB_KEY_Mode_switch) {
        return; // a modifier on its own: Shift before a capital mustn't drop the selection
    }
    bool selected = wp->password_selected;
    wp->password_selected = false; // any key but Ctrl+A drops the selection
    bool printable = !ctrl && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f;
    if (ctrl && (sym == XKB_KEY_a || sym == XKB_KEY_A)) {
        wp->password_selected = wp->password_len > 0;
    } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        wifi_submit(p);
    } else if ((ctrl && (sym == XKB_KEY_BackSpace || sym == XKB_KEY_u || sym == XKB_KEY_U)) ||
               (selected && (sym == XKB_KEY_BackSpace || sym == XKB_KEY_Delete || printable))) {
        // cleared; a character typed over the selection is then appended below
        explicit_bzero(wp->password, sizeof(wp->password));
        wp->password_len = 0;
        if (printable) {
            wifi_password_append(wp, utf8);
        }
    } else if (sym == XKB_KEY_BackSpace) {
        while (wp->password_len > 0 && (wp->password[wp->password_len - 1] & 0xc0) == 0x80) {
            wp->password[--wp->password_len] = '\0';
        }
        if (wp->password_len > 0) {
            wp->password[--wp->password_len] = '\0';
        }
    } else if (printable) {
        wifi_password_append(wp, utf8);
    } else if (!selected) {
        return; // nothing changed
    }
    wifi_panel_draw(p);
}

/* ---------- Wi-Fi callbacks ---------- */

static void on_wifi_changed(void *data) {
    struct palkki *p = data;
    schedule_redraw(p);
    update_hover(p); // the icon appearing moves the window buttons
    wifi_panel_draw(p);
}

static void on_wifi_request(void *data) {
    struct palkki *p = data;
    struct wifi_panel *wp = &p->wifi_panel;
    wifi_password_clear(wp); // a new question, or none
    if (p->wifi.request.call != nullptr && wp->open) {
        wifi_panel_show_request(p);
    } else if (p->wifi.request.call == nullptr) {
        wp->request_seen = false;
    }
    schedule_redraw(p); // the dot
    wifi_panel_draw(p);
}

static const struct wifi_listener wifi_listener = {
    .changed = on_wifi_changed,
    .request = on_wifi_request,
};

static void wifi_start(struct palkki *p) {
    if (p->wifi_ok || !p->cfg.wifi) {
        return;
    }
    p->wifi_ok = wifi_init(&p->wifi, &wifi_listener, p);
    schedule_redraw(p);
    update_hover(p);
}

static void wifi_stop(struct palkki *p) {
    if (!p->wifi_ok) {
        return;
    }
    wifi_panel_close(p);
    p->wifi_dismissed = false;
    wifi_finish(&p->wifi);
    p->wifi_ok = false;
    schedule_redraw(p);
    update_hover(p);
}

/* ---------- battery ---------- */
/* The battery icon left of the clock, its charge as a number inside it, and a popup with the
 * state, time left and power draw: an xdg_popup of the bar, like the calendar. */

/* The battery filled to its percentage, as the bar and the notifications show it; `low` is red. */
static void draw_battery_level(struct palkki *p, struct canvas *c, int32_t x, int32_t y, int32_t w,
                               int32_t h, bool low) {
    uint32_t lit = p->cfg.text | 0xff000000;
    if (low) {
        lit = BATTERY_LOW_COLOR | 0xff000000;
    } else if (battery_plugged(&p->battery)) {
        lit = p->cfg.accent | 0xff000000;
    }
    // light enough that the dark number or symbol reads on it too, not only on the fill
    uint32_t unlit = (lit & 0xffffff) | 0x98000000;
    draw_battery(c, x, y, w, h, battery_percent(&p->battery), lit, unlit);
}

static void draw_battery_slot(struct palkki *p, struct bar *b, struct canvas *c) {
    int32_t slot_w = battery_width(p);
    if (slot_w == 0) {
        return;
    }
    int32_t x = battery_slot_x(p, c->width);
    int32_t y = 1 + PAD;
    int32_t h = c->height - y - PAD;
    if (p->battery_popup.open && p->battery_popup.bar == b) {
        fill_rounded_rect(c, x, y, slot_w, h, 4, p->cfg.button_active);
    }
    // a weak charger can leave the battery low and draining: plugged in shows, not low
    bool low = battery_low(&p->battery) && !battery_plugged(&p->battery);
    int32_t body_x = x + BATTERY_PAD, body_w = battery_body_w(p);
    int32_t body_y = y + (h - BATTERY_H) / 2;
    draw_battery_level(p, c, body_x, body_y, body_w, BATTERY_H, low);
    char text[16];
    snprintf(text, sizeof(text), "%d", battery_percent(&p->battery));
    draw_text_centered(c, small_font(p), body_x, body_y, body_w, BATTERY_H, text,
                       p->cfg.background | 0xff000000);
}

/* "Discharging, 1 h 30 min left" */
static void battery_status(const struct battery *b, char *out, size_t size) {
    const char *state = "Unknown state", *suffix = "";
    switch (b->props.state) {
    case BATTERY_CHARGING:
        state = "Charging";
        suffix = "to full";
        break;
    case BATTERY_DISCHARGING:
        state = "Discharging";
        suffix = "left";
        break;
    case BATTERY_EMPTY:
        state = "Empty";
        break;
    case BATTERY_FULL:
        state = "Fully charged";
        break;
    case BATTERY_PENDING_CHARGE:
        state = "Plugged in, not charging";
        break;
    case BATTERY_PENDING_DISCHARGE:
        state = "On battery";
        break;
    default:
        break;
    }
    int min = battery_minutes(b);
    if (min >= 60) {
        snprintf(out, size, "%s, %d h %d min %s", state, min / 60, min % 60, suffix);
    } else if (min > 0) {
        snprintf(out, size, "%s, %d min %s", state, min, suffix);
    } else {
        snprintf(out, size, "%s", state);
    }
}

static void battery_popup_draw(struct palkki *p) {
    struct battery_popup *bp = &p->battery_popup;
    if (!bp->open || !bp->configured) {
        return;
    }
    struct palkki_buffer *buf =
        acquire_free_buffer(bp->buffers, p->shm, BATTERY_POPUP_W, BATTERY_POPUP_H, nullptr);
    if (buf == nullptr) {
        return; // both busy: the next change draws it
    }
    struct canvas c = {.pixels = buf->pixels, .width = BATTERY_POPUP_W, .height = BATTERY_POPUP_H};
    uint32_t bg = menu_background(p);
    bool translucent = (bg >> 24) != 0xff;
    fill_rect(&c, 0, 0, c.width, c.height, bg);

    int32_t x = BATTERY_POPUP_PAD, y = BATTERY_POPUP_PAD, w = c.width - 2 * BATTERY_POPUP_PAD;
    char text[96];
    snprintf(text, sizeof(text), "%d%%", battery_percent(&p->battery));
    int32_t tw = text_width(&p->font, text);
    draw_text(&c, &p->font, x, y, BATTERY_TITLE_H, w - tw, "Battery", p->cfg.text);
    draw_text(&c, &p->font, x + w - tw, y, BATTERY_TITLE_H, tw, text, p->cfg.text);
    y += BATTERY_TITLE_H;
    battery_status(&p->battery, text, sizeof(text));
    draw_text(&c, small_font(p), x, y, BATTERY_LINE_H, w, text, p->cfg.text_dim);
    y += BATTERY_LINE_H;
    int dw = battery_deciwatts(&p->battery);
    if (dw > 0) {
        snprintf(text, sizeof(text), "%s %d.%d W",
                 p->battery.props.state == BATTERY_CHARGING ? "Charging at" : "Power draw", dw / 10,
                 dw % 10);
        draw_text(&c, small_font(p), x, y, BATTERY_LINE_H, w, text, p->cfg.text_dim);
    }

    round_corners(&c, p->cfg.corner_radius);
    surface_blur_update(p, &bp->blur, bp->surface, translucent, c.width, c.height);
    surface_present(bp->surface, buf);
}

static void battery_popup_close(struct palkki *p) {
    struct battery_popup *bp = &p->battery_popup;
    if (!bp->open) {
        return;
    }
    if (p->pointer_surface == bp->surface) {
        p->pointer_surface = nullptr;
    }
    surface_blur_destroy(&bp->blur);
    xdg_popup_destroy(bp->popup);
    xdg_surface_destroy(bp->xdg_surface);
    wl_surface_destroy(bp->surface);
    for (int i = 0; i < BUFFER_COUNT; i++) {
        buffer_destroy(&bp->buffers[i]);
    }
    *bp = (struct battery_popup){};
    schedule_redraw(p);
}

static void on_battery_surface_configure(void *data, struct xdg_surface *xdg_surface,
                                         uint32_t serial) {
    struct palkki *p = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    p->battery_popup.configured = true;
    battery_popup_draw(p);
}

static const struct xdg_surface_listener battery_surface_listener = {
    .configure = on_battery_surface_configure,
};

static void on_battery_popup_configure([[maybe_unused]] void *data,
                                       [[maybe_unused]] struct xdg_popup *popup,
                                       [[maybe_unused]] int32_t x, [[maybe_unused]] int32_t y,
                                       [[maybe_unused]] int32_t width,
                                       [[maybe_unused]] int32_t height) {}

static void on_battery_popup_done(void *data, [[maybe_unused]] struct xdg_popup *popup) {
    struct palkki *p = data;
    // a click outside closed it: if that was the icon, stay closed (as the calendar does)
    p->battery_dismissed = !p->battery_popup.closing;
    battery_popup_close(p);
}

static void on_battery_popup_repositioned([[maybe_unused]] void *data,
                                          [[maybe_unused]] struct xdg_popup *popup,
                                          [[maybe_unused]] uint32_t token) {}

static const struct xdg_popup_listener battery_popup_listener = {
    .configure = on_battery_popup_configure,
    .popup_done = on_battery_popup_done,
    .repositioned = on_battery_popup_repositioned,
};

static void battery_popup_open(struct palkki *p, struct bar *b, uint32_t serial) {
    if (!popup_prepare(p)) {
        return;
    }
    calendar_close(p);
    thumbnail_hide(p);
    struct battery_popup *bp = &p->battery_popup;
    *bp = (struct battery_popup){.open = true, .bar = b};
    bp->surface = wl_compositor_create_surface(p->compositor);
    bp->xdg_surface = xdg_wm_base_get_xdg_surface(p->wm_base, bp->surface);
    xdg_surface_add_listener(bp->xdg_surface, &battery_surface_listener, p);
    struct xdg_positioner *pos = panel_positioner(p, battery_slot_x(p, (int32_t)b->width),
                                                  battery_width(p), BATTERY_POPUP_W, BATTERY_POPUP_H);
    bp->popup = xdg_surface_get_popup(bp->xdg_surface, nullptr, pos);
    xdg_positioner_destroy(pos);
    xdg_popup_add_listener(bp->popup, &battery_popup_listener, p);
    zwlr_layer_surface_v1_get_popup(b->layer_surface, bp->popup);
    xdg_popup_grab(bp->popup, p->seat, serial);
    wl_surface_commit(bp->surface); // no buffer yet: attached on configure
    schedule_redraw(p);             // light the icon
}

static int on_battery_notified(sd_bus_message *m, void *userdata,
                               [[maybe_unused]] sd_bus_error *e) {
    struct palkki *p = userdata;
    uint32_t id;
    if (!sd_bus_message_is_method_error(m, nullptr) && sd_bus_message_read(m, "u", &id) >= 0) {
        p->battery_notification = id;
    }
    return 0;
}

/* The notification daemon stopped or started: a new one counts its ids from the start, so ours may
 * become another app's notification. */
static int on_notifications_owner_changed([[maybe_unused]] sd_bus_message *m, void *userdata,
                                          [[maybe_unused]] sd_bus_error *e) {
    struct palkki *p = userdata;
    p->battery_notification = 0;
    return 0;
}

/* The standard icon name for the charge; icon themes draw these at about 0, 10, 40, 70 and 100%. */
static const char *battery_icon(int percent, bool charging) {
    static const char *const names[][2] = {
        {"battery-empty", "battery-empty-charging"},
        {"battery-caution", "battery-caution-charging"},
        {"battery-low", "battery-low-charging"},
        {"battery-good", "battery-good-charging"},
        {"battery-full", "battery-full-charging"},
    };
    int i = percent <= 5 ? 0 : percent <= 20 ? 1 : percent <= 55 ? 2 : percent <= 85 ? 3 : 4;
    return names[i][charging];
}

/* Appends the notification's icon to its hints, as `image-data`: the bar's battery, with a symbol
 * of what happened for the number, which the text has. */
static int append_battery_image(struct palkki *p, sd_bus_message *m, enum battery_mark mark) {
    constexpr int32_t w = BATTERY_NOTIFY_W;
    constexpr int32_t h = BATTERY_NOTIFY_H;
    constexpr size_t count = (size_t)w * h;
    uint32_t *pixels = calloc(count, sizeof(*pixels));
    uint8_t *rgba = malloc(count * 4);
    int r = -ENOMEM;
    if (pixels != nullptr && rgba != nullptr) {
        struct canvas c = {.pixels = pixels, .width = w, .height = h};
        int32_t body_w = w - battery_nub_w(h);
        draw_battery_level(p, &c, 0, 0, body_w, h, mark == BATTERY_MARK_ALERT);
        draw_battery_mark(&c, (float)body_w / 2, (float)h / 2, 0.68f * (float)h, mark,
                          p->cfg.background | 0xff000000);
        // the hint takes bytes in R, G, B, A order, with straight alpha
        for (size_t i = 0; i < count; i++) {
            uint32_t px = pixels[i], a = px >> 24;
            for (int k = 0; k < 3; k++) {
                uint32_t v = px >> (16 - 8 * k) & 0xff;
                v = a == 0 ? 0 : (v * 255 + a / 2) / a;
                rgba[i * 4 + (size_t)k] = (uint8_t)(v > 255 ? 255 : v);
            }
            rgba[i * 4 + 3] = (uint8_t)a;
        }
        r = sd_bus_message_open_container(m, 'e', "sv");
        r = r < 0 ? r : sd_bus_message_append(m, "s", "image-data");
        r = r < 0 ? r : sd_bus_message_open_container(m, 'v', "(iiibiiay)");
        r = r < 0 ? r : sd_bus_message_open_container(m, 'r', "iiibiiay");
        // width, height, row length, has alpha, bits per sample, channels
        r = r < 0 ? r : sd_bus_message_append(m, "iiibii", w, h, w * 4, 1, 8, 4);
        r = r < 0 ? r : sd_bus_message_append_array(m, 'y', rgba, count * 4);
        for (int k = 0; k < 3; k++) {
            r = r < 0 ? r : sd_bus_message_close_container(m);
        }
    }
    free(rgba);
    free(pixels);
    return r;
}

/* Sends a notification, in place of the one with the id `replaces` (0: a new one), and plays the
 * sound file (empty: none). palkki plays it itself: not every notification daemon can (dunst
 * doesn't), and suppress-sound keeps those that do from adding theirs. */
static void battery_notify(struct palkki *p, uint32_t replaces, enum battery_mark mark,
                           bool critical, const char *summary, const char *body,
                           const char *sound) {
    if (p->cfg.battery_sounds && sound[0] != '\0') {
        char *argv[] = {"pw-play", (char *)sound, nullptr};
        spawn_detached(argv);
    }
    if (!p->tray_ok) {
        return; // no session bus
    }
    // the theme's icon is for daemons that don't show images sent to them
    int percent = battery_percent(&p->battery);
    const char *icon = mark != BATTERY_MARK_ALERT
                           ? battery_icon(percent, battery_plugged(&p->battery))
                       : critical ? "battery-empty"
                                  : "battery-caution";
    // urgency 2 (critical) stays on screen until dismissed in most notification daemons
    sd_bus_message *m = nullptr;
    int r = sd_bus_message_new_method_call(p->tray.bus, &m, "org.freedesktop.Notifications",
                                           "/org/freedesktop/Notifications",
                                           "org.freedesktop.Notifications", "Notify");
    r = r < 0 ? r : sd_bus_message_append(m, "susssas", "palkki", replaces, icon, summary, body, 0);
    r = r < 0 ? r : sd_bus_message_open_container(m, 'a', "{sv}");
    r = r < 0 ? r
              : sd_bus_message_append(m, "{sv}{sv}", "urgency", "y", critical ? 2 : 1,
                                      "suppress-sound", "b", 1);
    r = r < 0 ? r : append_battery_image(p, m, mark);
    r = r < 0 ? r : sd_bus_message_close_container(m);
    r = r < 0 ? r : sd_bus_message_append(m, "i", -1);
    r = r < 0 ? r : sd_bus_call_async(p->tray.bus, nullptr, m, on_battery_notified, p, 0);
    sd_bus_message_unref(m);
    if (r < 0) {
        fprintf(stderr, "palkki: battery: can't send a notification: %s\n", strerror(-r));
    }
}

/* Notifies when the battery is fully charged, once until the charger is unplugged. Not when it
 * already was when palkki started or the charger was plugged in: it has to be seen under 100%
 * first, as one plugged in full can say it is charging for a moment. */
static void battery_full_notify(struct palkki *p, int percent) {
    const struct battery *b = &p->battery;
    // 100% is rounded, so while it still charges it isn't full; some never say "full", though
    bool full = b->props.state == BATTERY_FULL ||
                (percent == 100 && b->props.state != BATTERY_CHARGING && !battery_draining(b));
    if (!full) {
        p->battery_full_below = p->battery_full_below || percent < 100;
        return;
    }
    if (p->battery_full_sent || !p->battery_full_below) {
        return;
    }
    p->battery_full_sent = true; // even when off: turning it on later isn't news
    if (!p->cfg.battery_notify_full) {
        return;
    }
    p->battery_high_sent = true; // full after charging in sleep: this one says enough
    battery_notify(p, p->battery_notification, BATTERY_MARK_CHECK, false, "Battery fully charged",
                   "You can unplug the charger", p->cfg.battery_sound_full);
}

/* Notifies when the battery has charged to `battery_warn_high`, once until the charger is
 * unplugged: a battery kept full wears faster. Already full when palkki starts or the charger is
 * plugged in, nothing is charging and nothing is sent; full after charging in sleep, it is. */
static void battery_high_notify(struct palkki *p, int percent) {
    const struct battery *b = &p->battery;
    int level = p->cfg.battery_warn_high;
    if (level == 0 || percent < level) {
        p->battery_high_below = true;
        return;
    }
    if (p->battery_high_sent || battery_draining(b) ||
        (b->props.state != BATTERY_CHARGING && !p->battery_high_below)) {
        return;
    }
    p->battery_high_sent = true;
    char summary[64];
    snprintf(summary, sizeof(summary), "Battery charged to %d%%", percent);
    battery_notify(p, 0, BATTERY_MARK_HEART, false, summary,
                   "Unplug the charger to keep the battery healthy", p->cfg.battery_sound_high);
}

/* Notifies when the charger is plugged in or out, and when the charge gets to `battery_warn_low`
 * and `battery_warn_critical`: once each, until the charger is unplugged again. The warnings go by
 * whether the battery drains, not by the charger: a weak one may not keep up. */
static void battery_events_notify(struct palkki *p) {
    const struct battery *b = &p->battery;
    if (!battery_present(b) || (!b->on_battery_known && b->props.state == BATTERY_UNKNOWN)) {
        return; // UPower restarting, say, or between two states: not plugged in or out
    }
    int percent = battery_percent(b);
    bool plugged = battery_plugged(b);
    // the first state seen, when palkki starts, isn't a change
    bool changed = p->battery_power != BATTERY_POWER_UNKNOWN &&
                   (p->battery_power == BATTERY_POWER_PLUGGED) != plugged;
    p->battery_power = plugged ? BATTERY_POWER_PLUGGED : BATTERY_POWER_UNPLUGGED;
    char body[64];
    snprintf(body, sizeof(body), "Battery at %d%%", percent);
    if (changed && plugged) {
        p->battery_replugged = true;
        // seen now, as the next update may be after a sleep, with the battery full
        p->battery_high_below = percent < p->cfg.battery_warn_high;
        p->battery_full_below = percent < 100;
        // in place of the last one, if still on screen: it no longer holds. Any warning can wait:
        // the battery may say it is discharging for a moment more.
        battery_notify(p, p->battery_notification, BATTERY_MARK_PLUG, false, "Charger connected",
                       body, p->cfg.battery_sound_plug);
        return;
    }
    if (plugged) {
        battery_full_notify(p, percent); // first: it can make the other one needless
        battery_high_notify(p, percent);
    } else {
        p->battery_high_sent = false;
        p->battery_high_below = false;
        p->battery_full_sent = false;
        p->battery_full_below = false;
    }
    bool above = percent > p->cfg.battery_warn_low && percent > p->cfg.battery_warn_critical;
    // unplugged: warned of again, unless UPower's "discharging" came first and that already was
    if ((changed && p->battery_replugged) || (!battery_draining(b) && above)) {
        p->battery_warned = BATTERY_WARN_NONE;
    }
    // a level of 0 turns that warning off
    enum battery_warning warning = BATTERY_WARN_NONE;
    if (!battery_draining(b)) {
        // nothing to warn of
    } else if (p->cfg.battery_warn_critical > 0 && percent <= p->cfg.battery_warn_critical) {
        warning = BATTERY_WARN_CRITICAL;
    } else if (p->cfg.battery_warn_low > 0 && percent <= p->cfg.battery_warn_low) {
        warning = BATTERY_WARN_LOW;
    }
    if (warning <= p->battery_warned) {
        if (changed) {
            battery_notify(p, p->battery_notification, BATTERY_MARK_UNPLUGGED, false,
                           "Charger disconnected", body, p->cfg.battery_sound_unplug);
        }
        return;
    }
    // unplugged with the battery already low: the warning says enough, not two at once
    p->battery_warned = warning;
    p->battery_replugged = false;
    int min = battery_minutes(b);
    if (min >= 60) {
        snprintf(body, sizeof(body), "%d%%, %d h %d min left", percent, min / 60, min % 60);
    } else if (min > 0) {
        snprintf(body, sizeof(body), "%d%%, %d min left", percent, min);
    } else {
        snprintf(body, sizeof(body), "%d%% left", percent);
    }
    // each a new notification, except in place of a "Charger connected" that no longer holds
    uint32_t replaces = changed ? p->battery_notification : 0;
    bool critical = warning == BATTERY_WARN_CRITICAL;
    battery_notify(p, replaces, BATTERY_MARK_ALERT, critical,
                   critical ? "Battery critically low" : "Battery low", body,
                   critical ? p->cfg.battery_sound_critical : p->cfg.battery_sound_low);
}

static void on_battery_changed(void *data) {
    struct palkki *p = data;
    battery_events_notify(p);
    if (!battery_present(&p->battery)) {
        battery_popup_close(p);
    }
    schedule_redraw(p);
    update_hover(p); // the icon appearing moves the window buttons
    battery_popup_draw(p);
}

static void battery_start(struct palkki *p) {
    if (p->battery_ok || !p->cfg.battery) {
        return;
    }
    p->battery_ok = battery_init(&p->battery, on_battery_changed, p);
}

static void battery_stop(struct palkki *p) {
    if (!p->battery_ok) {
        return;
    }
    battery_popup_close(p);
    p->battery_dismissed = false;
    battery_finish(&p->battery);
    p->battery_ok = false;
    p->battery_power = BATTERY_POWER_UNKNOWN; // what happens until it is on again isn't news
    p->battery_warned = BATTERY_WARN_NONE;
    p->battery_high_sent = false;
    p->battery_high_below = false;
    p->battery_full_sent = false;
    p->battery_full_below = false;
    p->battery_replugged = false;
    schedule_redraw(p);
    update_hover(p);
}

/* ---------- audio ---------- */

/* How many of the speaker's three waves are lit. */
static int audio_level(int percent) {
    return percent <= 0 ? 0 : percent <= 33 ? 1 : percent <= 66 ? 2 : 3;
}

static void draw_audio(struct palkki *p, struct bar *b, struct canvas *c) {
    if (audio_width(p) == 0) {
        return;
    }
    const struct audio_node *n = audio_default(&p->audio, AUDIO_OUTPUT);
    int32_t x = audio_slot_x(p, c->width);
    int32_t y = 1 + PAD;
    int32_t h = c->height - y - PAD;
    if (p->audio_panel.open && p->audio_panel.bar == b) {
        fill_rounded_rect(c, x, y, AUDIO_SLOT_W, h, 4, p->cfg.button_active);
    }
    draw_speaker(c, x + (AUDIO_SLOT_W - TRAY_ICON_SIZE) / 2, y + (h - TRAY_ICON_SIZE) / 2,
                 TRAY_ICON_SIZE, audio_level(audio_percent(n)), n->mute, p->cfg.text,
                 wifi_unlit(p));
}

static bool on_audio_slot(struct palkki *p, const struct bar *b) {
    int32_t x = audio_slot_x(p, (int32_t)b->width);
    return p->pointer_x >= x && p->pointer_x < x + audio_width(p);
}

/* This wl_pointer frame's scrolling, as percent points of volume or brightness: up is more. rest
 * keeps the touchpad motion too small to count yet. */
static int scroll_percent(const struct palkki *p, double *rest) {
    if (p->axis_discrete != 0) {
        return -p->axis_discrete * AUDIO_STEP;
    }
    if ((p->axis_value > 0) != (*rest > 0)) {
        *rest = 0; // turned around: start over
    }
    *rest += p->axis_value;
    int percent = (int)(*rest / AUDIO_SCROLL_STEP);
    *rest -= percent * AUDIO_SCROLL_STEP;
    return -percent;
}

/*
 * The audio panel: an xdg_popup above the speaker, like the Wi-Fi panel. The default output with
 * its slider and the other outputs to pick from, the same for the microphone, then a slider for
 * every app playing sound. As there, layout, hit testing and drawing are one walk (audio_walk),
 * and the height is fixed while it is open: the contents scroll instead.
 */

static struct audio_hit audio_hit_none(void) { return (struct audio_hit){AT_NONE, 0}; }

static bool audio_hit_is(struct audio_hit a, enum audio_target target, uint32_t id) {
    return a.target == target && a.id == id;
}

/* The panel's background: translucent like the bar, unless `audio_transparency = off`. */
static uint32_t audio_panel_bg(const struct palkki *p, bool *translucent) {
    uint32_t opaque_bg = p->cfg.background | 0xff000000;
    *translucent = p->cfg.audio_transparency && opaque_bg != p->cfg.background;
    return *translucent ? p->cfg.background : opaque_bg;
}

struct audio_walk {
    struct palkki *p;
    struct canvas *c; // the viewport, drawn scrolled; nullptr to only measure and hit-test
    double hx, hy;    // the point to hit-test, in contents coordinates; hx < 0: none
    struct audio_hit hit;
    int32_t y; // where the next row goes, in contents coordinates
};

/* An element of the contents: hit-tests it; true if the caller should draw it. */
static bool audio_walk_item(struct audio_walk *wk, int32_t x, int32_t y, int32_t w, int32_t h,
                            enum audio_target target, uint32_t id) {
    if (target != AT_NONE && wk->hx >= 0 && in_rect(wk->hx, wk->hy, x, y, w, h)) {
        wk->hit = (struct audio_hit){target, id};
    }
    return wk->c != nullptr;
}

/* What the panel shows as n's volume: while its slider is dragged, where the pointer has it. */
static int audio_shown_percent(const struct palkki *p, const struct audio_node *n) {
    return p->audio_panel.drag_id == n->id ? p->audio_panel.drag_percent : audio_percent(n);
}

/* The percentage at the right end of a heading; returns the width it leaves free from x. */
static int32_t audio_draw_percent(struct audio_walk *wk, int32_t x, int32_t sy, int32_t h,
                                  const struct audio_node *n) {
    struct palkki *p = wk->p;
    char text[16];
    snprintf(text, sizeof(text), "%d%%", audio_shown_percent(p, n));
    int32_t w = text_width(small_font(p), text);
    int32_t right = AUDIO_W - AUDIO_PAD - 8;
    draw_text(wk->c, small_font(p), right - w, sy, h, w + 1, text, p->cfg.text_dim);
    return right - w - 10 - x;
}

/* A slider's track from x, w wide, about the line y = mid, filled up to its knob at percent. */
static void draw_slider(const struct palkki *p, struct canvas *c, int32_t x, int32_t mid, int32_t w,
                        int percent, bool hot, uint32_t color) {
    int32_t at = w * (percent > 100 ? 100 : percent) / 100, r = hot ? 8 : 6;
    fill_rounded_rect(c, x, mid - 2, w, 4, 2,
                      mix_color(p->cfg.button | 0xff000000, p->cfg.text, 25));
    fill_rounded_rect(c, x, mid - 2, at, 4, 2, color);
    fill_rounded_rect(c, x + at - r, mid - r, 2 * r, 2 * r, r, color);
}

/* The percentage a slider's track, from track_x and w wide, has at x. */
static int slider_percent(double x, int32_t track_x, int32_t w) {
    double at = (x - track_x) / w;
    return (int)((at < 0 ? 0 : at > 1 ? 1 : at) * 100 + 0.5);
}

/* A slider row: the mute button, then the track. */
static void audio_walk_slider(struct audio_walk *wk, const struct audio_node *n) {
    struct palkki *p = wk->p;
    const struct audio_panel *ap = &p->audio_panel;
    int32_t y = wk->y, by = y + (AUDIO_SLIDER_H - AUDIO_MUTE_SIZE) / 2;
    wk->y += AUDIO_SLIDER_H;
    if (audio_walk_item(wk, AUDIO_PAD, by, AUDIO_MUTE_SIZE, AUDIO_MUTE_SIZE, AT_MUTE, n->id)) {
        int32_t sy = by - ap->scroll, in = (AUDIO_MUTE_SIZE - TRAY_ICON_SIZE) / 2;
        if (audio_hit_is(ap->hover, AT_MUTE, n->id)) {
            fill_rounded_rect(wk->c, AUDIO_PAD, sy, AUDIO_MUTE_SIZE, AUDIO_MUTE_SIZE, 6,
                              p->cfg.button_active);
        }
        if (n->kind == AUDIO_INPUT) {
            draw_mic(wk->c, AUDIO_PAD + in, sy + in, TRAY_ICON_SIZE, n->mute, p->cfg.text);
        } else {
            draw_speaker(wk->c, AUDIO_PAD + in, sy + in, TRAY_ICON_SIZE,
                         audio_level(audio_shown_percent(p, n)), n->mute, p->cfg.text,
                         wifi_unlit(p));
        }
    }
    // the clickable part is the whole row, and past the track's ends so 0 and 100% are easy to hit
    if (audio_walk_item(wk, AUDIO_TRACK_X - 8, y, AUDIO_TRACK_W + 16, AUDIO_SLIDER_H, AT_SLIDER,
                        n->id)) {
        int32_t mid = y - ap->scroll + AUDIO_SLIDER_H / 2;
        bool hot =
            ap->drag_id != 0 ? ap->drag_id == n->id : audio_hit_is(ap->hover, AT_SLIDER, n->id);
        draw_slider(p, wk->c, AUDIO_TRACK_X, mid, AUDIO_TRACK_W, audio_shown_percent(p, n), hot,
                    n->mute ? p->cfg.text_dim : p->cfg.accent);
    }
}

/* "Headphones – Built-in Audio": the card's port in use, if it has one, and the device. */
static void audio_device_name(const struct palkki *p, const struct audio_node *n, char *out,
                              size_t size) {
    const char *port = audio_port(&p->audio, n);
    const char *label = n->label != nullptr ? n->label : "Unknown device";
    snprintf(out, size, "%s%s%s", port != nullptr ? port : "", port != nullptr ? " – " : "", label);
}

/* The default output's or input's heading and slider, and the devices when there is a choice. */
static void audio_walk_devices(struct audio_walk *wk, enum audio_kind kind, const char *title) {
    struct palkki *p = wk->p;
    const struct audio *a = &p->audio;
    const struct audio_node *n = audio_default(a, kind);
    if (n == nullptr) {
        return;
    }
    size_t choices = 0;
    for (size_t i = 0; i < a->node_count; i++) {
        choices += a->nodes[i]->kind == kind && audio_node_visible(a->nodes[i]);
    }
    char name[256];
    if (wk->c != nullptr) {
        int32_t sy = wk->y - p->audio_panel.scroll, x = AUDIO_PAD + 6;
        int32_t avail = audio_draw_percent(wk, x, sy, AUDIO_HEADER_H, n);
        draw_text(wk->c, &p->font, x, sy, AUDIO_HEADER_H, avail, title, p->cfg.text);
        int32_t title_w = text_width(&p->font, title) + 10;
        if (choices < 2 && avail > title_w) { // else the list says it
            audio_device_name(p, n, name, sizeof(name));
            draw_text(wk->c, small_font(p), x + title_w, sy, AUDIO_HEADER_H, avail - title_w, name,
                      p->cfg.text_dim);
        }
    }
    wk->y += AUDIO_HEADER_H;
    audio_walk_slider(wk, n);
    for (size_t i = 0; choices > 1 && i < a->node_count; i++) {
        const struct audio_node *d = a->nodes[i];
        if (d->kind != kind || !audio_node_visible(d)) {
            continue;
        }
        int32_t x = AUDIO_PAD, w = AUDIO_W - 2 * AUDIO_PAD;
        if (audio_walk_item(wk, x, wk->y, w, AUDIO_DEVICE_H, AT_DEVICE, d->id)) {
            int32_t sy = wk->y - p->audio_panel.scroll;
            if (audio_hit_is(p->audio_panel.hover, AT_DEVICE, d->id)) {
                fill_rounded_rect(wk->c, x, sy, w, AUDIO_DEVICE_H, 6, p->cfg.button_active);
            }
            // a radio button: a ring, with a dot in the one in use
            int32_t rx = x + (AUDIO_MUTE_SIZE - 14) / 2, ry = sy + (AUDIO_DEVICE_H - 14) / 2;
            fill_rounded_rect(wk->c, rx, ry, 14, 14, 7, d == n ? p->cfg.accent : p->cfg.text_dim);
            fill_rounded_rect(wk->c, rx + 2, ry + 2, 10, 10, 5, p->cfg.background | 0xff000000);
            if (d == n) {
                fill_rounded_rect(wk->c, rx + 4, ry + 4, 6, 6, 3, p->cfg.accent);
            }
            audio_device_name(p, d, name, sizeof(name));
            int32_t tx = x + AUDIO_MUTE_SIZE + 4;
            draw_text(wk->c, &p->font, tx, sy, AUDIO_DEVICE_H, x + w - 8 - tx, name, p->cfg.text);
        }
        wk->y += AUDIO_DEVICE_H;
    }
}

/* A line between sections. */
static void audio_walk_separator(struct audio_walk *wk) {
    if (wk->c != nullptr) {
        fill_rect(wk->c, AUDIO_PAD, wk->y - wk->p->audio_panel.scroll + AUDIO_SEP_H / 2,
                  AUDIO_W - 2 * AUDIO_PAD, 1, wk->p->cfg.button);
    }
    wk->y += AUDIO_SEP_H;
}

static void audio_walk_app(struct audio_walk *wk, const struct audio_node *n) {
    struct palkki *p = wk->p;
    if (wk->c != nullptr) {
        int32_t sy = wk->y - p->audio_panel.scroll;
        const char *label = n->label != nullptr ? n->label : "Unknown app";
        struct app_icon *icon = app_icon_get(p, n->binary != nullptr ? n->binary : label);
        int32_t x = AUDIO_PAD;
        if (icon != nullptr && icon->icon.pixels != nullptr) {
            draw_icon_centered(wk->c, &icon->icon, x, sy, AUDIO_MUTE_SIZE, AUDIO_HEADER_H,
                               WINDOW_ICON_SIZE, audio_panel_bg(p, &(bool){false}), 0);
        } else {
            fill_rounded_rect(wk->c, x + (AUDIO_MUTE_SIZE - 8) / 2, sy + (AUDIO_HEADER_H - 8) / 2,
                              8, 8, 4, p->cfg.text_dim);
        }
        x += AUDIO_MUTE_SIZE + 4;
        int32_t avail = audio_draw_percent(wk, x, sy, AUDIO_HEADER_H, n);
        draw_text(wk->c, &p->font, x, sy, AUDIO_HEADER_H, avail, label, p->cfg.text);
        int32_t label_w = text_width(&p->font, label) + 10;
        if (n->media != nullptr && avail > label_w) {
            draw_text(wk->c, small_font(p), x + label_w, sy, AUDIO_HEADER_H, avail - label_w,
                      n->media, p->cfg.text_dim);
        }
    }
    wk->y += AUDIO_HEADER_H;
    audio_walk_slider(wk, n);
}

static void audio_walk(struct audio_walk *wk) {
    const struct audio *a = &wk->p->audio;
    wk->hit = audio_hit_none();
    wk->y = 0;
    audio_walk_devices(wk, AUDIO_OUTPUT, "Output");
    if (audio_default(a, AUDIO_INPUT) != nullptr) {
        audio_walk_separator(wk);
        audio_walk_devices(wk, AUDIO_INPUT, "Microphone");
    }
    bool first = true;
    for (size_t i = 0; i < a->node_count; i++) {
        if (a->nodes[i]->kind == AUDIO_APP && audio_node_visible(a->nodes[i])) {
            if (first) {
                audio_walk_separator(wk);
                first = false;
            }
            audio_walk_app(wk, a->nodes[i]);
        }
    }
}

/* Measures the contents and keeps the scroll offset within them; returns their height. */
static int32_t audio_panel_layout(struct palkki *p) {
    struct audio_walk wk = {.p = p, .hx = -1};
    audio_walk(&wk);
    int32_t max = wk.y - (p->audio_panel.height - 2 * AUDIO_PAD);
    int32_t *scroll = &p->audio_panel.scroll;
    *scroll = *scroll > max ? max : *scroll;
    *scroll = *scroll < 0 ? 0 : *scroll;
    return wk.y;
}

static struct audio_hit audio_panel_hit(struct palkki *p, double x, double y) {
    if (x < 0 || x >= AUDIO_W || y < AUDIO_PAD || y >= p->audio_panel.height - AUDIO_PAD) {
        return audio_hit_none();
    }
    audio_panel_layout(p);
    struct audio_walk wk = {.p = p, .hx = x, .hy = y - AUDIO_PAD + p->audio_panel.scroll};
    audio_walk(&wk);
    return wk.hit;
}

static const struct wl_callback_listener audio_frame_listener;

/* Draws the panel, now or, with a frame in flight, once that is shown: a slider drag changes it
 * faster than the screen refreshes, and the last change must not be the one dropped. */
static void audio_panel_draw(struct palkki *p) {
    struct audio_panel *ap = &p->audio_panel;
    ap->dirty = true;
    if (!ap->open || !ap->configured || ap->frame != nullptr) {
        return;
    }
    struct palkki_buffer *buf =
        acquire_free_buffer(ap->buffers, p->shm, AUDIO_W, ap->height, nullptr);
    if (buf == nullptr) {
        return;
    }
    int32_t content_h = audio_panel_layout(p);
    struct canvas c = {.pixels = buf->pixels, .width = AUDIO_W, .height = ap->height};
    bool translucent;
    fill_rect(&c, 0, 0, c.width, c.height, audio_panel_bg(p, &translucent));
    struct canvas view = {.pixels = c.pixels + (size_t)AUDIO_PAD * AUDIO_W,
                          .width = AUDIO_W,
                          .height = ap->height - 2 * AUDIO_PAD};
    struct audio_walk wk = {.p = p, .c = &view, .hx = -1};
    audio_walk(&wk);
    if (content_h > view.height) {
        // scrollbar along the right edge
        int32_t bar_h = view.height * view.height / content_h;
        int32_t bar_y = ap->scroll * (view.height - bar_h) / (content_h - view.height);
        fill_rounded_rect(&view, AUDIO_W - 5, bar_y, 3, bar_h, 1, p->cfg.text_dim);
    }
    round_corners(&c, p->cfg.corner_radius);
    surface_blur_update(p, &ap->blur, ap->surface, translucent, AUDIO_W, ap->height);
    ap->frame = wl_surface_frame(ap->surface);
    wl_callback_add_listener(ap->frame, &audio_frame_listener, p);
    surface_present(ap->surface, buf);
    ap->dirty = false;
}

static void on_audio_frame(void *data, struct wl_callback *callback,
                           [[maybe_unused]] uint32_t time) {
    struct palkki *p = data;
    wl_callback_destroy(callback);
    p->audio_panel.frame = nullptr;
    if (p->audio_panel.dirty) {
        audio_panel_draw(p);
    }
}

static const struct wl_callback_listener audio_frame_listener = {.done = on_audio_frame};

static void audio_panel_close(struct palkki *p) {
    struct audio_panel *ap = &p->audio_panel;
    if (!ap->open) {
        return;
    }
    if (p->pointer_surface == ap->surface) {
        p->pointer_surface = nullptr;
    }
    if (p->keyboard_surface == ap->surface) {
        p->keyboard_surface = nullptr;
    }
    surface_blur_destroy(&ap->blur);
    if (ap->frame != nullptr) {
        wl_callback_destroy(ap->frame);
    }
    xdg_popup_destroy(ap->popup);
    xdg_surface_destroy(ap->xdg_surface);
    wl_surface_destroy(ap->surface);
    for (int i = 0; i < BUFFER_COUNT; i++) {
        buffer_destroy(&ap->buffers[i]);
    }
    *ap = (struct audio_panel){};
    schedule_redraw(p);
}

static void on_audio_surface_configure(void *data, struct xdg_surface *xdg_surface,
                                       uint32_t serial) {
    struct palkki *p = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    p->audio_panel.configured = true;
    audio_panel_draw(p);
}

static const struct xdg_surface_listener audio_surface_listener = {
    .configure = on_audio_surface_configure,
};

static void on_audio_popup_configure([[maybe_unused]] void *data,
                                     [[maybe_unused]] struct xdg_popup *popup,
                                     [[maybe_unused]] int32_t x, [[maybe_unused]] int32_t y,
                                     [[maybe_unused]] int32_t width,
                                     [[maybe_unused]] int32_t height) {}

static void on_audio_popup_done(void *data, [[maybe_unused]] struct xdg_popup *popup) {
    struct palkki *p = data;
    // a click outside closed it: if that was the icon, stay closed (as the calendar does)
    p->audio_dismissed = !p->audio_panel.closing;
    audio_panel_close(p);
}

static void on_audio_popup_repositioned([[maybe_unused]] void *data,
                                        [[maybe_unused]] struct xdg_popup *popup,
                                        [[maybe_unused]] uint32_t token) {}

static const struct xdg_popup_listener audio_popup_listener = {
    .configure = on_audio_popup_configure,
    .popup_done = on_audio_popup_done,
    .repositioned = on_audio_popup_repositioned,
};

static void audio_panel_open(struct palkki *p, struct bar *b, uint32_t serial) {
    if (!popup_prepare(p)) {
        return;
    }
    calendar_close(p);
    thumbnail_hide(p);
    osd_hide(p);
    struct audio_panel *ap = &p->audio_panel;
    *ap = (struct audio_panel){.open = true, .bar = b};
    int32_t height = audio_panel_layout(p) + 2 * AUDIO_PAD;
    ap->height = height > AUDIO_MAX_H ? AUDIO_MAX_H : height;
    ap->surface = wl_compositor_create_surface(p->compositor);
    ap->xdg_surface = xdg_wm_base_get_xdg_surface(p->wm_base, ap->surface);
    xdg_surface_add_listener(ap->xdg_surface, &audio_surface_listener, p);
    struct xdg_positioner *pos =
        panel_positioner(p, audio_slot_x(p, (int32_t)b->width), AUDIO_SLOT_W, AUDIO_W, ap->height);
    ap->popup = xdg_surface_get_popup(ap->xdg_surface, nullptr, pos);
    xdg_positioner_destroy(pos);
    xdg_popup_add_listener(ap->popup, &audio_popup_listener, p);
    zwlr_layer_surface_v1_get_popup(b->layer_surface, ap->popup);
    xdg_popup_grab(ap->popup, p->seat, serial);
    wl_surface_commit(ap->surface); // no buffer yet: attached on configure
    schedule_redraw(p);             // light the icon
}

static void audio_panel_hover(struct palkki *p, double x, double y) {
    struct audio_hit hit = x < 0 ? audio_hit_none() : audio_panel_hit(p, x, y);
    if (!audio_hit_is(hit, p->audio_panel.hover.target, p->audio_panel.hover.id)) {
        p->audio_panel.hover = hit;
        audio_panel_draw(p);
    }
}

/* The pointer is at x with a slider held. PipeWire is only told of whole percent changes, so a
 * fast mouse doesn't flood it. */
static void audio_drag_to(struct palkki *p, double x) {
    struct audio_panel *ap = &p->audio_panel;
    int percent = slider_percent(x, AUDIO_TRACK_X, AUDIO_TRACK_W);
    if (percent != ap->drag_percent) {
        ap->drag_percent = percent;
        audio_set_volume(&p->audio, ap->drag_id, (float)percent / 100);
        audio_panel_draw(p);
    }
}

static void audio_drag_end(struct palkki *p) {
    if (p->audio_panel.drag_id != 0) {
        p->audio_panel.drag_id = 0;
        p->audio_panel.hover = audio_panel_hit(p, p->pointer_x, p->pointer_y);
        audio_panel_draw(p);
    }
}

static void audio_panel_click(struct palkki *p, double x, double y) {
    struct audio_panel *ap = &p->audio_panel;
    struct audio_hit hit = audio_panel_hit(p, x, y);
    const struct audio_node *n = audio_node(&p->audio, hit.id);
    if (hit.target == AT_NONE || n == nullptr) {
        return;
    }
    switch (hit.target) {
    case AT_MUTE:
        audio_set_mute(&p->audio, n->id, !n->mute);
        break;
    case AT_SLIDER:
        ap->drag_id = n->id;
        ap->drag_percent = -1; // so that the press itself sets it
        audio_drag_to(p, x);
        break;
    case AT_DEVICE:
        audio_set_default(&p->audio, n->id);
        break;
    case AT_NONE:
        break;
    }
}

/* This wl_pointer frame's scrolling over the panel: a slider's volume, else the contents. */
static void audio_panel_scroll(struct palkki *p) {
    struct audio_panel *ap = &p->audio_panel;
    if (ap->drag_id != 0) {
        return;
    }
    if (ap->hover.target == AT_SLIDER) {
        int percent = scroll_percent(p, &p->audio_scroll);
        if (percent != 0) {
            audio_step(&p->audio, ap->hover.id, percent);
        }
        return;
    }
    int32_t old = ap->scroll;
    ap->scroll +=
        p->axis_discrete != 0 ? p->axis_discrete * AUDIO_SLIDER_H : (int32_t)p->axis_value;
    audio_panel_layout(p); // clamps it
    if (ap->scroll != old) {
        ap->hover = audio_panel_hit(p, p->pointer_x, p->pointer_y);
        audio_panel_draw(p);
    }
}

/* ---------- brightness ---------- */
/* The sun left of the speaker, and a popup with a slider. */

/* How many of the sun's eight rays are lit: all only at full brightness, one at the least. */
static int brightness_rays(int percent) {
    int rays = percent * 8 / 100;
    return rays < 1 ? 1 : rays;
}

static void draw_brightness(struct palkki *p, struct bar *b, struct canvas *c) {
    if (brightness_width(p) == 0) {
        return;
    }
    int32_t x = brightness_slot_x(p, c->width);
    int32_t y = 1 + PAD;
    int32_t h = c->height - y - PAD;
    if (p->brightness_panel.open && p->brightness_panel.bar == b) {
        fill_rounded_rect(c, x, y, BRIGHTNESS_SLOT_W, h, 4, p->cfg.button_active);
    }
    draw_sun(c, x + (BRIGHTNESS_SLOT_W - TRAY_ICON_SIZE) / 2, y + (h - TRAY_ICON_SIZE) / 2,
             TRAY_ICON_SIZE, brightness_rays(brightness_percent(&p->brightness)), p->cfg.text,
             wifi_unlit(p));
}

static bool on_brightness_slot(struct palkki *p, const struct bar *b) {
    int32_t x = brightness_slot_x(p, (int32_t)b->width);
    return p->pointer_x >= x && p->pointer_x < x + brightness_width(p);
}

static const struct wl_callback_listener brightness_frame_listener;

/* Draws the panel, now or once the frame in flight is shown (as audio_panel_draw). */
static void brightness_panel_draw(struct palkki *p) {
    struct brightness_panel *bp = &p->brightness_panel;
    bp->dirty = true;
    if (!bp->open || !bp->configured || bp->frame != nullptr) {
        return;
    }
    struct palkki_buffer *buf =
        acquire_free_buffer(bp->buffers, p->shm, BRIGHTNESS_W, BRIGHTNESS_H, nullptr);
    if (buf == nullptr) {
        return;
    }
    struct canvas c = {.pixels = buf->pixels, .width = BRIGHTNESS_W, .height = BRIGHTNESS_H};
    uint32_t bg = menu_background(p);
    fill_rect(&c, 0, 0, c.width, c.height, bg);
    int percent = bp->dragging ? bp->drag_percent : brightness_percent(&p->brightness);
    draw_sun(&c, BRIGHTNESS_PAD, (BRIGHTNESS_H - TRAY_ICON_SIZE) / 2, TRAY_ICON_SIZE,
             brightness_rays(percent), p->cfg.text, wifi_unlit(p));
    draw_slider(p, &c, BRIGHTNESS_TRACK_X, BRIGHTNESS_H / 2, BRIGHTNESS_TRACK_W, percent,
                bp->hover || bp->dragging, p->cfg.accent);
    char text[16];
    snprintf(text, sizeof(text), "%d%%", percent);
    int32_t tw = text_width(&p->font, text);
    draw_text(&c, &p->font, BRIGHTNESS_W - BRIGHTNESS_PAD - tw, 0, BRIGHTNESS_H, tw + 1, text,
              p->cfg.text);
    round_corners(&c, p->cfg.corner_radius);
    surface_blur_update(p, &bp->blur, bp->surface, bg >> 24 != 0xff, BRIGHTNESS_W, BRIGHTNESS_H);
    bp->frame = wl_surface_frame(bp->surface);
    wl_callback_add_listener(bp->frame, &brightness_frame_listener, p);
    surface_present(bp->surface, buf);
    bp->dirty = false;
}

static void on_brightness_frame(void *data, struct wl_callback *callback,
                                [[maybe_unused]] uint32_t time) {
    struct palkki *p = data;
    wl_callback_destroy(callback);
    p->brightness_panel.frame = nullptr;
    if (p->brightness_panel.dirty) {
        brightness_panel_draw(p);
    }
}

static const struct wl_callback_listener brightness_frame_listener = {.done = on_brightness_frame};

static void brightness_panel_close(struct palkki *p) {
    struct brightness_panel *bp = &p->brightness_panel;
    if (!bp->open) {
        return;
    }
    if (p->pointer_surface == bp->surface) {
        p->pointer_surface = nullptr;
    }
    if (p->keyboard_surface == bp->surface) {
        p->keyboard_surface = nullptr;
    }
    surface_blur_destroy(&bp->blur);
    if (bp->frame != nullptr) {
        wl_callback_destroy(bp->frame);
    }
    xdg_popup_destroy(bp->popup);
    xdg_surface_destroy(bp->xdg_surface);
    wl_surface_destroy(bp->surface);
    for (int i = 0; i < BUFFER_COUNT; i++) {
        buffer_destroy(&bp->buffers[i]);
    }
    *bp = (struct brightness_panel){};
    schedule_redraw(p);
}

static void on_brightness_surface_configure(void *data, struct xdg_surface *xdg_surface,
                                            uint32_t serial) {
    struct palkki *p = data;
    xdg_surface_ack_configure(xdg_surface, serial);
    p->brightness_panel.configured = true;
    brightness_panel_draw(p);
}

static const struct xdg_surface_listener brightness_surface_listener = {
    .configure = on_brightness_surface_configure,
};

static void on_brightness_popup_configure([[maybe_unused]] void *data,
                                          [[maybe_unused]] struct xdg_popup *popup,
                                          [[maybe_unused]] int32_t x, [[maybe_unused]] int32_t y,
                                          [[maybe_unused]] int32_t width,
                                          [[maybe_unused]] int32_t height) {}

static void on_brightness_popup_done(void *data, [[maybe_unused]] struct xdg_popup *popup) {
    struct palkki *p = data;
    // a click outside closed it: if that was the icon, stay closed (as the calendar does)
    p->brightness_dismissed = !p->brightness_panel.closing;
    brightness_panel_close(p);
}

static void on_brightness_popup_repositioned([[maybe_unused]] void *data,
                                             [[maybe_unused]] struct xdg_popup *popup,
                                             [[maybe_unused]] uint32_t token) {}

static const struct xdg_popup_listener brightness_popup_listener = {
    .configure = on_brightness_popup_configure,
    .popup_done = on_brightness_popup_done,
    .repositioned = on_brightness_popup_repositioned,
};

static void brightness_panel_open(struct palkki *p, struct bar *b, uint32_t serial) {
    if (!popup_prepare(p)) {
        return;
    }
    calendar_close(p);
    thumbnail_hide(p);
    osd_hide(p);
    struct brightness_panel *bp = &p->brightness_panel;
    *bp = (struct brightness_panel){.open = true, .bar = b};
    bp->surface = wl_compositor_create_surface(p->compositor);
    bp->xdg_surface = xdg_wm_base_get_xdg_surface(p->wm_base, bp->surface);
    xdg_surface_add_listener(bp->xdg_surface, &brightness_surface_listener, p);
    struct xdg_positioner *pos = panel_positioner(p, brightness_slot_x(p, (int32_t)b->width),
                                                  BRIGHTNESS_SLOT_W, BRIGHTNESS_W, BRIGHTNESS_H);
    bp->popup = xdg_surface_get_popup(bp->xdg_surface, nullptr, pos);
    xdg_positioner_destroy(pos);
    xdg_popup_add_listener(bp->popup, &brightness_popup_listener, p);
    zwlr_layer_surface_v1_get_popup(b->layer_surface, bp->popup);
    xdg_popup_grab(bp->popup, p->seat, serial);
    wl_surface_commit(bp->surface); // no buffer yet: attached on configure
    schedule_redraw(p);             // light the icon
}

/* Whether x is on the panel's slider: its whole height, and past the track's ends. */
static bool on_brightness_slider(double x) {
    return x >= BRIGHTNESS_TRACK_X - 8 && x < BRIGHTNESS_TRACK_X + BRIGHTNESS_TRACK_W + 8;
}

/* The pointer moved to x in the panel, or left it (x < 0). */
static void brightness_panel_motion(struct palkki *p, double x) {
    struct brightness_panel *bp = &p->brightness_panel;
    bool hover = on_brightness_slider(x);
    bool changed = hover != bp->hover;
    bp->hover = hover;
    if (bp->dragging) {
        int percent = slider_percent(x, BRIGHTNESS_TRACK_X, BRIGHTNESS_TRACK_W);
        percent = percent < 1 ? 1 : percent; // as brightness_set
        if (percent != bp->drag_percent) {
            bp->drag_percent = percent;
            brightness_set(&p->brightness, percent);
            changed = true;
        }
    }
    if (changed) {
        brightness_panel_draw(p);
    }
}

static void brightness_drag_end(struct palkki *p) {
    if (p->brightness_panel.dragging) {
        p->brightness_panel.dragging = false;
        brightness_panel_draw(p);
    }
}

/* This wl_pointer frame's scrolling, over the icon or the panel. */
static void brightness_scroll(struct palkki *p) {
    int percent = scroll_percent(p, &p->brightness_scroll);
    if (percent != 0 && !p->brightness_panel.dragging) {
        brightness_step(&p->brightness, percent);
    }
}

/* ---------- volume and brightness popup ---------- */
/*
 * Shown when the default output's volume or mute changes (media keys, another app, scrolling on
 * the icon), when the microphone is muted or unmuted, and when the screen's brightness changes,
 * unless the panel is open and shows it already. On the overlay layer, so it is seen over
 * fullscreen windows too, and with an empty input region: clicks go to what is under it.
 */

static void osd_hide(struct palkki *p) {
    struct osd *osd = &p->osd;
    if (osd->surface == nullptr) {
        return;
    }
    surface_blur_destroy(&osd->blur);
    if (osd->frame != nullptr) {
        wl_callback_destroy(osd->frame);
    }
    zwlr_layer_surface_v1_destroy(osd->layer_surface);
    wl_surface_destroy(osd->surface);
    for (int i = 0; i < BUFFER_COUNT; i++) {
        buffer_destroy(&osd->buffers[i]);
    }
    *osd = (struct osd){};
}

static const struct wl_callback_listener osd_frame_listener;

/* Draws the popup, now or once the frame in flight is shown (as audio_panel_draw). */
static void osd_draw(struct palkki *p) {
    struct osd *osd = &p->osd;
    osd->dirty = true;
    if (!osd->configured || osd->frame != nullptr) {
        return;
    }
    const struct audio_node *n = nullptr;
    if (osd->kind != OSD_BRIGHTNESS) {
        n = audio_default(&p->audio, osd->kind == OSD_INPUT ? AUDIO_INPUT : AUDIO_OUTPUT);
        if (n == nullptr) {
            osd_hide(p);
            return;
        }
    }
    struct palkki_buffer *buf = acquire_free_buffer(osd->buffers, p->shm, OSD_W, OSD_H, nullptr);
    if (buf == nullptr) {
        return;
    }
    struct canvas c = {.pixels = buf->pixels, .width = OSD_W, .height = OSD_H};
    bool translucent;
    fill_rect(&c, 0, 0, c.width, c.height, audio_panel_bg(p, &translucent));
    int percent = n != nullptr ? audio_percent(n) : brightness_percent(&p->brightness);
    bool mute = n != nullptr && n->mute;
    int32_t x = 14, icon = 22, mid = OSD_H / 2;
    if (n == nullptr) {
        draw_sun(&c, x, mid - icon / 2, icon, brightness_rays(percent), p->cfg.text, wifi_unlit(p));
    } else if (osd->kind == OSD_INPUT) {
        draw_mic(&c, x, mid - icon / 2, icon, mute, p->cfg.text);
    } else {
        draw_speaker(&c, x, mid - icon / 2, icon, audio_level(percent), mute, p->cfg.text,
                     wifi_unlit(p));
    }
    x += icon + 12;
    int32_t w = OSD_W - x - OSD_PERCENT_W - 14;
    fill_rounded_rect(&c, x, mid - 3, w, 6, 3,
                      mix_color(p->cfg.button | 0xff000000, p->cfg.text, 25));
    fill_rounded_rect(&c, x, mid - 3, w * (percent > 100 ? 100 : percent) / 100, 6, 3,
                      mute ? p->cfg.text_dim : p->cfg.accent);
    char text[16];
    snprintf(text, sizeof(text), "%d%%", percent);
    int32_t tw = text_width(&p->font, text);
    draw_text(&c, &p->font, OSD_W - 14 - tw, 0, OSD_H, tw + 1, text,
              mute ? p->cfg.text_dim : p->cfg.text);
    round_corners(&c, p->cfg.corner_radius);
    surface_blur_update(p, &osd->blur, osd->surface, translucent, OSD_W, OSD_H);
    osd->frame = wl_surface_frame(osd->surface);
    wl_callback_add_listener(osd->frame, &osd_frame_listener, p);
    surface_present(osd->surface, buf);
    osd->dirty = false;
}

static void on_osd_frame(void *data, struct wl_callback *callback, [[maybe_unused]] uint32_t time) {
    struct palkki *p = data;
    wl_callback_destroy(callback);
    p->osd.frame = nullptr;
    if (p->osd.dirty) {
        osd_draw(p);
    }
}

static const struct wl_callback_listener osd_frame_listener = {.done = on_osd_frame};

static void on_osd_layer_configure(void *data, struct zwlr_layer_surface_v1 *layer_surface,
                                   uint32_t serial, [[maybe_unused]] uint32_t width,
                                   [[maybe_unused]] uint32_t height) {
    struct palkki *p = data;
    zwlr_layer_surface_v1_ack_configure(layer_surface, serial);
    p->osd.configured = true;
    osd_draw(p);
}

static void on_osd_layer_closed(void *data,
                                [[maybe_unused]] struct zwlr_layer_surface_v1 *layer_surface) {
    osd_hide(data); // its monitor went away
}

static const struct zwlr_layer_surface_v1_listener osd_layer_listener = {
    .configure = on_osd_layer_configure,
    .closed = on_osd_layer_closed,
};

static void osd_show(struct palkki *p, enum osd_kind kind) {
    // without a bar anywhere (`monitors` matches none) palkki shows nothing at all
    if (p->osd_fd < 0 || wl_list_empty(&p->bars)) {
        return;
    }
    struct osd *osd = &p->osd;
    osd->kind = kind;
    if (osd->surface == nullptr) {
        osd->surface = wl_compositor_create_surface(p->compositor);
        struct wl_region *none = wl_compositor_create_region(p->compositor);
        wl_surface_set_input_region(osd->surface, none);
        wl_region_destroy(none);
        // no output given: the compositor puts it on the focused monitor
        osd->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
            p->layer_shell, osd->surface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "palkki-osd");
        zwlr_layer_surface_v1_add_listener(osd->layer_surface, &osd_layer_listener, p);
        zwlr_layer_surface_v1_set_anchor(osd->layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
        zwlr_layer_surface_v1_set_size(osd->layer_surface, OSD_W, OSD_H);
        zwlr_layer_surface_v1_set_margin(osd->layer_surface, 0, 0, OSD_MARGIN, 0);
        wl_surface_commit(osd->surface); // no buffer yet: attached on configure
    } else {
        osd_draw(p);
    }
    struct itimerspec its = {
        .it_value = {.tv_sec = OSD_SHOW_MS / 1000, .tv_nsec = OSD_SHOW_MS % 1000 * 1000000L}};
    timerfd_settime(p->osd_fd, 0, &its, nullptr);
}

/* Hides the popup if it shows the brightness, or else if it shows a volume. */
static void osd_hide_kind(struct palkki *p, bool brightness) {
    if ((p->osd.kind == OSD_BRIGHTNESS) == brightness) {
        osd_hide(p);
    }
}

static void on_audio_level(void *data, enum audio_kind kind) {
    struct palkki *p = data;
    if (p->cfg.volume_osd && !p->audio_panel.open) {
        osd_show(p, kind == AUDIO_INPUT ? OSD_INPUT : OSD_OUTPUT);
    }
}

static void on_osd_timer(struct palkki *p) {
    uint64_t expirations;
    if (read(p->osd_fd, &expirations, sizeof(expirations)) == sizeof(expirations)) {
        osd_hide(p); // a change just now rearmed it, and then the read fails
    }
}

static void on_audio_changed(void *data) {
    struct palkki *p = data;
    schedule_redraw(p);
    bool shown = audio_width(p) > 0;
    if (!shown) {
        audio_panel_close(p); // no output left, or PipeWire stopped
    } else if (p->audio_panel.open) {
        if (audio_node(&p->audio, p->audio_panel.drag_id) == nullptr) {
            p->audio_panel.drag_id = 0; // gone while its slider was held
        }
        audio_panel_draw(p);
    }
    if (shown != p->audio_shown) {
        p->audio_shown = shown;
        update_hover(p); // the window buttons moved
    }
}

static const struct audio_listener audio_listener = {
    .changed = on_audio_changed,
    .level = on_audio_level,
};

static void audio_start(struct palkki *p) {
    if (!p->audio_ok && p->cfg.audio) {
        p->audio_ok = audio_init(&p->audio, &audio_listener, p);
    }
}

static void audio_stop(struct palkki *p) {
    if (!p->audio_ok) {
        return;
    }
    audio_panel_close(p);
    osd_hide_kind(p, false);
    p->audio_dismissed = false;
    audio_finish(&p->audio);
    p->audio_ok = false;
    on_audio_changed(p);
}

static void on_brightness_changed(void *data) {
    struct palkki *p = data;
    schedule_redraw(p);
    brightness_panel_draw(p);
    if (p->cfg.brightness_osd && !p->brightness_panel.open) {
        osd_show(p, OSD_BRIGHTNESS);
    }
}

static void brightness_start(struct palkki *p) {
    if (p->brightness_ok || !p->cfg.brightness) {
        return;
    }
    p->brightness_ok = brightness_init(&p->brightness, on_brightness_changed, p);
    if (p->brightness_ok) {
        schedule_redraw(p);
        update_hover(p); // the window buttons moved
    }
}

static void brightness_stop(struct palkki *p) {
    if (!p->brightness_ok) {
        return;
    }
    brightness_panel_close(p);
    osd_hide_kind(p, true);
    p->brightness_dismissed = false;
    brightness_finish(&p->brightness);
    p->brightness_ok = false;
    schedule_redraw(p);
    update_hover(p);
}

/* Left click on a pinned app's button when it has no windows: start it. */
static void launcher_click(const char *app_id) {
    struct app_actions actions;
    app_actions_load(app_id, &actions);
    if (!app_launch(&actions)) {
        fprintf(stderr, "palkki: can't start %s: no Exec in its .desktop file\n", app_id);
    }
    app_actions_free(&actions);
}

/* ---------- tray callbacks ---------- */

static void on_tray_changed(void *data) {
    struct palkki *p = data;
    schedule_redraw(p);
    update_hover(p); // the tray's width moves the window buttons
}

static void on_tray_item_removed(void *data, struct tray_item *item) {
    struct palkki *p = data;
    if (p->menu.item == item) {
        menu_close(p);
    }
    if (p->menu_request.item == item) {
        p->menu_request.item = nullptr;
    }
    if (p->menu_dismissed == item) {
        p->menu_dismissed = nullptr;
    }
    if (p->tray_press.item == item) {
        p->tray_press.item = nullptr;
        p->tray_press.dragging = false;
    }
}

static void on_tray_menu(void *data, struct tray_item *item, struct tray_menu_node *root) {
    struct palkki *p = data;
    if (p->menu.item == item) {
        menu_update(p, root);
        return;
    }
    if (p->menu_request.item != item || p->menu_request.bar == nullptr || p->seat == nullptr) {
        tray_item_close_menu(item);
        tray_menu_free(root);
        return;
    }
    menu_close(p);
    p->menu.item = item;
    p->menu_request.item = nullptr;
    menu_show(p, root, p->menu_request.bar, p->menu_request.anchor_x, TRAY_SLOT_W,
              p->menu_request.serial);
}

static const struct tray_listener tray_listener = {
    .changed = on_tray_changed,
    .item_removed = on_tray_item_removed,
    .menu = on_tray_menu,
};

static void tray_shutdown(struct palkki *p) {
    if (!p->tray_ok) {
        return;
    }
    menu_close(p);
    portal_chooser_cancel(&p->wallpaper_chooser); // its bus goes away
    p->menu_request.item = nullptr;
    p->menu_dismissed = nullptr;
    p->tray_press.item = nullptr;
    p->tray_press.dragging = false;
    tray_finish(&p->tray);
    p->tray_ok = false;
    schedule_redraw(p);
}

/* ---------- pointer ---------- */

/*
 * A click on a window's button or thumbnail: the focused window minimizes, any other window is
 * activated, and unminimized first in case it was minimized. A minimized window is never the
 * focused one, so this needs no minimized state from the compositor (Hyprland reports none).
 */
static void toplevel_toggle(struct palkki *p, struct toplevel *t) {
    if (t->activated && !t->minimized) {
        zwlr_foreign_toplevel_handle_v1_set_minimized(t->handle);
        t->minimized_by_us = true;
    } else {
        zwlr_foreign_toplevel_handle_v1_unset_minimized(t->handle);
        zwlr_foreign_toplevel_handle_v1_activate(t->handle, p->seat);
        t->minimized_by_us = false;
    }
    schedule_redraw(p);
}

/*
 * The pointer moved between our surfaces. Its leave and enter come in one wl_pointer.frame:
 * deciding at the leave would hide the thumbnail the pointer is just entering.
 */
static void hover_changed(struct palkki *p) {
    if (p->pointer != nullptr &&
        wl_pointer_get_version(p->pointer) >= WL_POINTER_FRAME_SINCE_VERSION) {
        p->hover_pending = true;
    } else {
        update_hover(p);
    }
}

static struct bar *bar_of_surface(struct palkki *p, struct wl_surface *surface) {
    struct bar *b;
    wl_list_for_each(b, &p->bars, link) {
        if (b->surface == surface && surface != nullptr) {
            return b;
        }
    }
    return nullptr;
}

static void on_pointer_enter(void *data, [[maybe_unused]] struct wl_pointer *pointer,
                             uint32_t serial, struct wl_surface *surface, wl_fixed_t sx,
                             wl_fixed_t sy) {
    struct palkki *p = data;
    int k = menu_level_of_surface(p, surface);
    struct bar *b = bar_of_surface(p, surface);
    bool on_thumb = surface != nullptr && surface == p->thumb.surface;
    bool on_calendar = surface != nullptr && surface == p->calendar.surface;
    bool on_wifi = surface != nullptr && surface == p->wifi_panel.surface;
    bool on_battery = surface != nullptr && surface == p->battery_popup.surface;
    bool on_audio = surface != nullptr && surface == p->audio_panel.surface;
    bool on_brightness = surface != nullptr && surface == p->brightness_panel.surface;
    if (b == nullptr && k < 0 && !on_thumb && !on_calendar && !on_wifi && !on_battery &&
        !on_audio && !on_brightness) {
        return;
    }
    if (p->cursor_shape_device != nullptr) {
        wp_cursor_shape_device_v1_set_shape(p->cursor_shape_device, serial,
                                            WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    }
    p->pointer_surface = surface;
    p->pointer_x = wl_fixed_to_double(sx);
    p->pointer_y = wl_fixed_to_double(sy);
    if (k >= 0) {
        menu_hover(p, k, p->pointer_x, p->pointer_y);
        return;
    }
    if (on_calendar) {
        calendar_hover(p, p->pointer_x, p->pointer_y);
        return;
    }
    if (on_wifi) {
        wifi_panel_hover(p, p->pointer_x, p->pointer_y);
        return;
    }
    if (on_battery) {
        return; // nothing to hover
    }
    if (on_audio) {
        audio_panel_hover(p, p->pointer_x, p->pointer_y);
        return;
    }
    if (on_brightness) {
        brightness_panel_motion(p, p->pointer_x);
        return;
    }
    if (on_thumb) {
        hover_changed(p);
        return;
    }
    p->pointer_bar = b;
    hover_changed(p);
}

static void on_pointer_leave(void *data, [[maybe_unused]] struct wl_pointer *pointer,
                             [[maybe_unused]] uint32_t serial, struct wl_surface *surface) {
    struct palkki *p = data;
    if (p->pointer_surface == surface) {
        p->pointer_surface = nullptr;
    }
    int k = menu_level_of_surface(p, surface);
    if (k >= 0) {
        menu_hover(p, k, -1, -1);
        return;
    }
    if (surface != nullptr && surface == p->calendar.surface) {
        calendar_hover(p, -1, -1);
        return;
    }
    if (surface != nullptr && surface == p->wifi_panel.surface) {
        wifi_panel_hover(p, -1, -1);
        return;
    }
    if (surface != nullptr && surface == p->audio_panel.surface) {
        p->audio_panel.drag_id = 0; // the button's release would go elsewhere
        audio_panel_hover(p, -1, -1);
        return;
    }
    if (surface != nullptr && surface == p->brightness_panel.surface) {
        brightness_drag_end(p); // likewise
        brightness_panel_motion(p, -1);
        return;
    }
    if (surface != nullptr && surface == p->thumb.surface) {
        hover_changed(p); // hides it, unless the pointer went back onto its button
        return;
    }
    struct bar *b = bar_of_surface(p, surface);
    if (b == nullptr || b != p->pointer_bar) {
        return;
    }
    p->pointer_bar = nullptr;
    schedule_redraw(p);
    hover_changed(p);
}

/* The pointer moved far enough from where the button went down to start a drag. */
static bool past_drag_start(const struct palkki *p, double press_x) {
    return p->pointer_x - press_x >= DRAG_START || press_x - p->pointer_x >= DRAG_START;
}

/* Forgets which menu or popup the last click outside it closed: that click is over. */
static void dismissals_clear(struct palkki *p) {
    p->menu_dismissed = nullptr;
    p->window_menu_dismissed = nullptr;
    free(p->launcher_menu_dismissed);
    p->launcher_menu_dismissed = nullptr;
    p->power_menu_dismissed = false;
    p->calendar_dismissed = false;
    p->wifi_dismissed = false;
    p->battery_dismissed = false;
    p->audio_dismissed = false;
    p->brightness_dismissed = false;
}

static void on_pointer_motion(void *data, [[maybe_unused]] struct wl_pointer *pointer,
                              [[maybe_unused]] uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    struct palkki *p = data;
    p->pointer_x = wl_fixed_to_double(sx);
    p->pointer_y = wl_fixed_to_double(sy);
    dismissals_clear(p);
    int k = menu_level_of_surface(p, p->pointer_surface);
    if (k >= 0) {
        menu_hover(p, k, p->pointer_x, p->pointer_y);
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->calendar.surface) {
        calendar_hover(p, p->pointer_x, p->pointer_y);
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->wifi_panel.surface) {
        wifi_panel_hover(p, p->pointer_x, p->pointer_y);
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->audio_panel.surface) {
        if (p->audio_panel.drag_id != 0) {
            audio_drag_to(p, p->pointer_x);
        } else {
            audio_panel_hover(p, p->pointer_x, p->pointer_y);
        }
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->brightness_panel.surface) {
        brightness_panel_motion(p, p->pointer_x);
        return;
    }
    struct tray_item *pressed = p->tray_press.item;
    if (pressed != nullptr && p->pointer_bar != nullptr && p->pointer_bar == p->tray_press.bar &&
        p->pointer_surface == p->pointer_bar->surface) {
        if (!p->tray_press.dragging && past_drag_start(p, p->tray_press.press_x)) {
            p->tray_press.dragging = true;
            if (p->menu.item == pressed) {
                menu_close(p);
            }
            schedule_redraw(p);
        }
        if (p->tray_press.dragging) {
            tray_drag_motion(p);
        }
    }
    if (p->task_press.active && p->pointer_bar != nullptr && p->pointer_bar == p->task_press.bar) {
        if (!p->task_press.dragging && past_drag_start(p, p->task_press.press_x)) {
            p->task_press.dragging = true;
            schedule_redraw(p);
        }
        if (p->task_press.dragging) {
            task_drag_motion(p);
        }
    }
    if (p->pointer_bar != nullptr) {
        update_hover(p);
    }
}

static void launcher_click(const char *app_id);

/* Left button up after a press on a window or pinned app's button: a click, or a drag's end. */
static void task_release(struct palkki *p) {
    if (!p->task_press.active) {
        return;
    }
    bool dragged = p->task_press.dragging;
    struct toplevel *t = p->task_press.t;
    bool launcher = p->task_press.launcher;
    char *pin_id = p->task_press.pin_id;
    p->task_press.pin_id = nullptr;
    task_press_cancel(p); // saves a changed pinned order
    if (dragged) {
        schedule_redraw(p);
        update_hover(p);
    } else if (t != nullptr) {
        toplevel_toggle(p, t);
    } else if (launcher && pin_id != nullptr) {
        launcher_click(pin_id);
    }
    free(pin_id);
}

/* Left button up after a press on a tray icon: a click, or the end of a drag. */
static void tray_release(struct palkki *p) {
    struct tray_item *item = p->tray_press.item;
    if (item == nullptr) {
        return;
    }
    p->tray_press.item = nullptr;
    if (p->tray_press.dragging) {
        p->tray_press.dragging = false;
        tray_save_order(&p->tray);
        schedule_redraw(p);
        update_hover(p);
        return;
    }
    if (p->tray_press.swallowed || p->tray_press.bar == nullptr) {
        return;
    }
    tray_click(p, p->tray_press.bar, item, p->tray_press.cell_x, BTN_LEFT, p->tray_press.serial);
}

/* Clicks on the bar, menus and the thumbnail. A window button's left click acts through
 * toplevel_toggle, its right click opens the window's menu. */
static void on_pointer_button(void *data, [[maybe_unused]] struct wl_pointer *pointer,
                              uint32_t serial, [[maybe_unused]] uint32_t time, uint32_t button,
                              uint32_t state) {
    struct palkki *p = data;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
        if (button == BTN_LEFT) {
            tray_release(p);
            task_release(p);
            audio_drag_end(p);
            brightness_drag_end(p);
        }
        return;
    }
    int k = menu_level_of_surface(p, p->pointer_surface);
    if (k >= 0) {
        if (button == BTN_LEFT) {
            menu_click(p, k, p->pointer_x, p->pointer_y, serial);
        }
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->calendar.surface) {
        if (p->pointer_x < 0 || p->pointer_y < 0 || p->pointer_x >= CAL_WIDTH ||
            p->pointer_y >= CAL_HEIGHT) {
            // the grab sends a click outside here first, then popup_done, which closes it. Not
            // destroyed here: the pointer events still on their way for this surface leaked its
            // wl_proxy (valgrind) when it went before them. Marked, so popup_done doesn't take
            // this click as dismissing it and the next click on the clock still opens it.
            p->calendar.closing = true;
        } else if (button == BTN_LEFT) {
            calendar_click(p, p->pointer_x, p->pointer_y);
        }
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->wifi_panel.surface) {
        if (p->pointer_x < 0 || p->pointer_y < 0 || p->pointer_x >= WIFI_W ||
            p->pointer_y >= p->wifi_panel.height) {
            p->wifi_panel.closing = true; // as for the calendar: popup_done follows
        } else if (button == BTN_LEFT) {
            wifi_panel_click(p, p->pointer_x, p->pointer_y);
        }
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->battery_popup.surface) {
        if (p->pointer_x < 0 || p->pointer_y < 0 || p->pointer_x >= BATTERY_POPUP_W ||
            p->pointer_y >= BATTERY_POPUP_H) {
            p->battery_popup.closing = true; // as for the calendar: popup_done follows
        }
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->audio_panel.surface) {
        if (p->pointer_x < 0 || p->pointer_y < 0 || p->pointer_x >= AUDIO_W ||
            p->pointer_y >= p->audio_panel.height) {
            p->audio_panel.closing = true; // likewise
        } else if (button == BTN_LEFT) {
            audio_panel_click(p, p->pointer_x, p->pointer_y);
        }
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->brightness_panel.surface) {
        if (p->pointer_x < 0 || p->pointer_y < 0 || p->pointer_x >= BRIGHTNESS_W ||
            p->pointer_y >= BRIGHTNESS_H) {
            p->brightness_panel.closing = true; // likewise
        } else if (button == BTN_LEFT && on_brightness_slider(p->pointer_x)) {
            p->brightness_panel.dragging = true;
            p->brightness_panel.drag_percent = -1; // so that the press itself sets it
            brightness_panel_motion(p, p->pointer_x);
        }
        return;
    }
    if (p->pointer_surface != nullptr && p->pointer_surface == p->thumb.surface) {
        if (button == BTN_LEFT && p->thumb.toplevel != nullptr) {
            toplevel_toggle(p, p->thumb.toplevel);
        }
        return;
    }
    struct bar *b = p->pointer_bar;
    if (b == nullptr) {
        return;
    }
    int32_t cell_x;
    struct tray_item *ti = tray_item_at(p, b, p->pointer_x, &cell_x);
    if (ti != nullptr && button == BTN_LEFT) {
        // a left click acts on release, so the icon can be dragged instead
        p->tray_press.item = ti;
        p->tray_press.bar = b;
        p->tray_press.press_x = p->pointer_x;
        p->tray_press.cell_x = cell_x;
        p->tray_press.serial = serial;
        p->tray_press.dragging = false;
        p->tray_press.swallowed = p->menu_dismissed == ti;
        p->menu_dismissed = nullptr;
        return;
    }
    if (ti != nullptr) {
        tray_click(p, b, ti, cell_x, button, serial);
        return;
    }
    bool wifi_dismissed = p->wifi_dismissed;
    p->wifi_dismissed = false;
    int32_t wifi_x = wifi_slot_x(p, (int32_t)b->width);
    if (wifi_width(p) > 0 && p->pointer_x >= wifi_x && p->pointer_x < wifi_x + WIFI_SLOT_W) {
        // left or right click toggles the panel, unless this click just closed it
        if ((button == BTN_LEFT || button == BTN_RIGHT) && !wifi_dismissed) {
            if (p->wifi_panel.open) {
                wifi_panel_close(p);
            } else {
                wifi_panel_open(p, b, serial);
            }
        }
        return;
    }
    bool battery_dismissed = p->battery_dismissed;
    p->battery_dismissed = false;
    int32_t battery_x = battery_slot_x(p, (int32_t)b->width);
    if (p->pointer_x >= battery_x && p->pointer_x < battery_x + battery_width(p)) {
        // as the Wi-Fi icon
        if ((button == BTN_LEFT || button == BTN_RIGHT) && !battery_dismissed) {
            if (p->battery_popup.open) {
                battery_popup_close(p);
            } else {
                battery_popup_open(p, b, serial);
            }
        }
        return;
    }
    bool audio_dismissed = p->audio_dismissed;
    p->audio_dismissed = false;
    if (on_audio_slot(p, b)) {
        const struct audio_node *n = audio_default(&p->audio, AUDIO_OUTPUT);
        if (button == BTN_RIGHT) {
            audio_set_mute(&p->audio, n->id, !n->mute);
        } else if (button == BTN_LEFT && p->audio_panel.open) {
            audio_panel_close(p);
        } else if (button == BTN_LEFT && !audio_dismissed) { // this click may have closed it
            audio_panel_open(p, b, serial);
        }
        return;
    }
    bool brightness_dismissed = p->brightness_dismissed;
    p->brightness_dismissed = false;
    if (on_brightness_slot(p, b)) {
        // as the Wi-Fi icon
        if ((button == BTN_LEFT || button == BTN_RIGHT) && !brightness_dismissed) {
            if (p->brightness_panel.open) {
                brightness_panel_close(p);
            } else {
                brightness_panel_open(p, b, serial);
            }
        }
        return;
    }
    struct workspace *ws;
    if (button == BTN_LEFT && workspace_at(p, b, p->pointer_x, &ws)) {
        if (ws != nullptr) {
            workspace_activate(p, ws);
        } else {
            workspace_open_new(p, b);
        }
        return;
    }
    int32_t x, w;
    struct slot slot;
    bool power_dismissed = p->power_menu_dismissed;
    p->power_menu_dismissed = false;
    bool calendar_dismissed = p->calendar_dismissed;
    p->calendar_dismissed = false;
    if (!slot_at(p, b, p->pointer_x, &slot, &x, &w)) {
        // empty space (or the clock): right click toggles the power menu, a left click on the
        // clock the calendar
        bool on_clock = p->pointer_x >= (double)b->width - p->clock_width;
        if (button == BTN_LEFT && on_clock && !calendar_dismissed) {
            if (p->calendar.open) {
                calendar_close(p);
            } else {
                calendar_open(p, b, serial);
            }
        } else if (button == BTN_RIGHT && !power_dismissed) {
            if (p->menu.power) {
                menu_close(p);
            } else {
                power_menu_open(p, b, (int32_t)p->pointer_x, serial);
            }
        }
        return;
    }
    struct toplevel *t = slot.t;
    const char *pin_id = t == nullptr ? p->pins.ids[slot.pin] : nullptr;
    bool dismissed = t != nullptr ? p->window_menu_dismissed == t
                                  : p->launcher_menu_dismissed != nullptr &&
                                        strcmp(p->launcher_menu_dismissed, pin_id) == 0;
    p->window_menu_dismissed = nullptr;
    free(p->launcher_menu_dismissed);
    p->launcher_menu_dismissed = nullptr;
    if (dismissed) {
        return; // this click closed its menu; don't act on it too
    }
    if (button == BTN_LEFT) {
        // acts on release, so the button can be dragged instead
        menu_close(p);
        task_press_cancel(p);
        p->task_press.active = true;
        p->task_press.bar = b;
        p->task_press.t = t;
        p->task_press.launcher = t == nullptr;
        p->task_press.press_x = p->pointer_x;
        if (slot.pin >= 0) {
            p->task_press.pin_id = strdup(p->pins.ids[slot.pin]);
        }
    } else if (button == BTN_RIGHT) {
        if (menu_is_on(p, &slot)) {
            menu_close(p);
        } else {
            window_menu_open(p, b, &slot, x, w, serial);
        }
    }
}

static void on_pointer_frame(void *data, struct wl_pointer *pointer);

static void on_pointer_axis(void *data, struct wl_pointer *pointer,
                            [[maybe_unused]] uint32_t time, uint32_t axis, wl_fixed_t value) {
    struct palkki *p = data;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        p->axis_value += wl_fixed_to_double(value);
        if (wl_pointer_get_version(pointer) < WL_POINTER_FRAME_SINCE_VERSION) {
            on_pointer_frame(p, pointer); // no frames to wait for
        }
    }
}

static void on_pointer_frame(void *data, [[maybe_unused]] struct wl_pointer *pointer) {
    struct palkki *p = data;
    // scrolling over the calendar changes its month: a wheel by notches, a touchpad by distance
    if (p->pointer_surface != nullptr && p->pointer_surface == p->calendar.surface) {
        if (p->axis_discrete != 0) {
            calendar_show_month(p, p->axis_discrete);
        } else if (p->axis_value != 0) {
            calendar_scroll(p, p->axis_value);
        }
    }
    // and over the Wi-Fi panel scrolls its list: a notch is a row
    if (p->pointer_surface != nullptr && p->pointer_surface == p->wifi_panel.surface) {
        if (p->axis_discrete != 0) {
            wifi_panel_scroll(p, p->axis_discrete * WIFI_ROW_H);
        } else if (p->axis_value != 0) {
            wifi_panel_scroll(p, p->axis_value);
        }
    }
    if ((p->axis_discrete != 0 || p->axis_value != 0) && p->pointer_surface != nullptr &&
        p->pointer_surface == p->audio_panel.surface) {
        audio_panel_scroll(p);
    }
    // over the speaker on a bar it changes the volume
    if ((p->axis_discrete != 0 || p->axis_value != 0) && p->pointer_bar != nullptr &&
        p->pointer_surface == p->pointer_bar->surface && on_audio_slot(p, p->pointer_bar)) {
        int percent = scroll_percent(p, &p->audio_scroll);
        if (percent != 0) {
            audio_step(&p->audio, audio_default(&p->audio, AUDIO_OUTPUT)->id, percent);
        }
    }
    // and over the sun, or anywhere on its panel, the brightness
    if ((p->axis_discrete != 0 || p->axis_value != 0) && p->pointer_surface != nullptr &&
        (p->pointer_surface == p->brightness_panel.surface ||
         (p->pointer_bar != nullptr && p->pointer_surface == p->pointer_bar->surface &&
          on_brightness_slot(p, p->pointer_bar)))) {
        brightness_scroll(p);
    }
    // over the workspaces' numbers it switches between them
    struct workspace *ws;
    if ((p->axis_discrete != 0 || p->axis_value != 0) && p->pointer_bar != nullptr &&
        p->pointer_surface == p->pointer_bar->surface &&
        workspace_at(p, p->pointer_bar, p->pointer_x, &ws)) {
        workspaces_scroll(p, p->pointer_bar);
    }
    p->axis_value = 0;
    p->axis_discrete = 0;
    if (p->hover_pending) {
        p->hover_pending = false;
        update_hover(p);
    }
}

static void on_pointer_axis_source([[maybe_unused]] void *data,
                                   [[maybe_unused]] struct wl_pointer *pointer,
                                   [[maybe_unused]] uint32_t source) {}

static void on_pointer_axis_stop([[maybe_unused]] void *data,
                                 [[maybe_unused]] struct wl_pointer *pointer,
                                 [[maybe_unused]] uint32_t time, [[maybe_unused]] uint32_t axis) {}

static void on_pointer_axis_discrete(void *data, [[maybe_unused]] struct wl_pointer *pointer,
                                     uint32_t axis, int32_t discrete) {
    struct palkki *p = data;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        p->axis_discrete += discrete;
    }
}

/* wl_seat is bound at version <= 7, so the v8+ axis_value120 / axis_relative_direction never come.
 */
static const struct wl_pointer_listener pointer_listener = {
    .enter = on_pointer_enter,
    .leave = on_pointer_leave,
    .motion = on_pointer_motion,
    .button = on_pointer_button,
    .axis = on_pointer_axis,
    .frame = on_pointer_frame,
    .axis_source = on_pointer_axis_source,
    .axis_stop = on_pointer_axis_stop,
    .axis_discrete = on_pointer_axis_discrete,
};

static void release_pointer(struct palkki *p) {
    if (p->cursor_shape_device != nullptr) {
        wp_cursor_shape_device_v1_destroy(p->cursor_shape_device);
        p->cursor_shape_device = nullptr;
    }
    if (p->pointer != nullptr) {
        wl_pointer_release(p->pointer);
        p->pointer = nullptr;
    }
    p->pointer_bar = nullptr;
}

/* ---------- keyboard ---------- */
/*
 * Keys reach palkki only while the Wi-Fi or audio panel is open: a popup grab gets keyboard focus
 * (the bar's layer surface needs no keyboard interactivity for that). Only the Wi-Fi panel's
 * password field and Escape use them. xkbcommon turns them into text
 * with the user's layout; held keys repeat at the compositor's rate through repeat_fd.
 */

static void key_repeat_stop(struct palkki *p) {
    p->repeat_key = 0;
    if (p->repeat_fd >= 0) {
        timerfd_settime(p->repeat_fd, 0, &(struct itimerspec){}, nullptr);
    }
}

/* Key keycode (xkb's) pressed or repeating: handed to the panel as a keysym and its text. */
static void key_act(struct palkki *p, uint32_t keycode) {
    if (p->xkb_state == nullptr ||
        (!p->wifi_panel.open && !p->audio_panel.open && !p->brightness_panel.open)) {
        return;
    }
    xkb_keysym_t sym = xkb_state_key_get_one_sym(p->xkb_state, keycode);
    if (p->audio_panel.open) {
        if (sym == XKB_KEY_Escape) {
            audio_panel_close(p);
        }
        return;
    }
    if (p->brightness_panel.open) {
        if (sym == XKB_KEY_Escape) {
            brightness_panel_close(p);
        }
        return;
    }
    char utf8[16];
    xkb_state_key_get_utf8(p->xkb_state, keycode, utf8, sizeof(utf8));
    bool ctrl =
        xkb_state_mod_name_is_active(p->xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    wifi_panel_key(p, sym, utf8, ctrl);
    explicit_bzero(utf8, sizeof(utf8)); // a character of the password
}

static void on_key_repeat(struct palkki *p) {
    uint64_t expirations = 0;
    if (read(p->repeat_fd, &expirations, sizeof(expirations)) != sizeof(expirations) ||
        p->repeat_key == 0) {
        return;
    }
    for (uint64_t i = 0; i < expirations && i < KEY_REPEAT_MAX && p->repeat_key != 0; i++) {
        key_act(p, p->repeat_key);
    }
}

static void on_keyboard_keymap(void *data, [[maybe_unused]] struct wl_keyboard *keyboard,
                               uint32_t format, int32_t fd, uint32_t size) {
    struct palkki *p = data;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || p->xkb_context == nullptr || size == 0) {
        close(fd);
        return;
    }
    char *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        return;
    }
    // size counts the terminating NUL
    struct xkb_keymap *keymap = xkb_keymap_new_from_buffer(
        p->xkb_context, map, size - 1, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    struct xkb_state *state = keymap != nullptr ? xkb_state_new(keymap) : nullptr;
    if (state == nullptr) {
        xkb_keymap_unref(keymap);
        return;
    }
    xkb_state_unref(p->xkb_state);
    xkb_keymap_unref(p->xkb_keymap);
    p->xkb_keymap = keymap;
    p->xkb_state = state;
}

static void on_keyboard_enter(void *data, [[maybe_unused]] struct wl_keyboard *keyboard,
                              [[maybe_unused]] uint32_t serial, struct wl_surface *surface,
                              [[maybe_unused]] struct wl_array *keys) {
    struct palkki *p = data;
    p->keyboard_surface = surface;
}

static void on_keyboard_leave(void *data, [[maybe_unused]] struct wl_keyboard *keyboard,
                              [[maybe_unused]] uint32_t serial, struct wl_surface *surface) {
    struct palkki *p = data;
    if (p->keyboard_surface == surface) {
        p->keyboard_surface = nullptr;
    }
    key_repeat_stop(p);
}

static void on_keyboard_key(void *data, [[maybe_unused]] struct wl_keyboard *keyboard,
                            [[maybe_unused]] uint32_t serial, [[maybe_unused]] uint32_t time,
                            uint32_t key, uint32_t state) {
    struct palkki *p = data;
    uint32_t keycode = key + 8; // evdev to xkb
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (keycode == p->repeat_key) {
            key_repeat_stop(p);
        }
        return;
    }
    key_act(p, keycode);
    if (p->xkb_keymap != nullptr && p->repeat_rate > 0 && p->repeat_fd >= 0 &&
        xkb_keymap_key_repeats(p->xkb_keymap, keycode)) {
        p->repeat_key = keycode;
        long interval_ns = 1000000000L / p->repeat_rate;
        struct itimerspec its = {
            .it_value = {.tv_sec = p->repeat_delay / 1000,
                         .tv_nsec = (long)(p->repeat_delay % 1000) * 1000000L},
            .it_interval = {.tv_sec = interval_ns / 1000000000L,
                            .tv_nsec = interval_ns % 1000000000L},
        };
        if (its.it_value.tv_sec == 0 && its.it_value.tv_nsec == 0) {
            its.it_value.tv_nsec = 1; // a zero delay would disarm it
        }
        timerfd_settime(p->repeat_fd, 0, &its, nullptr);
    } else {
        key_repeat_stop(p);
    }
}

static void on_keyboard_modifiers(void *data, [[maybe_unused]] struct wl_keyboard *keyboard,
                                  [[maybe_unused]] uint32_t serial, uint32_t depressed,
                                  uint32_t latched, uint32_t locked, uint32_t group) {
    struct palkki *p = data;
    if (p->xkb_state != nullptr) {
        xkb_state_update_mask(p->xkb_state, depressed, latched, locked, 0, 0, group);
    }
}

static void on_keyboard_repeat_info(void *data, [[maybe_unused]] struct wl_keyboard *keyboard,
                                    int32_t rate, int32_t delay) {
    struct palkki *p = data;
    p->repeat_rate = rate < 0 ? 0 : rate;
    p->repeat_delay = delay < 0 ? 0 : delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = on_keyboard_keymap,
    .enter = on_keyboard_enter,
    .leave = on_keyboard_leave,
    .key = on_keyboard_key,
    .modifiers = on_keyboard_modifiers,
    .repeat_info = on_keyboard_repeat_info,
};

static void release_keyboard(struct palkki *p) {
    key_repeat_stop(p);
    if (p->keyboard != nullptr) {
        wl_keyboard_release(p->keyboard);
        p->keyboard = nullptr;
    }
    xkb_state_unref(p->xkb_state);
    p->xkb_state = nullptr;
    xkb_keymap_unref(p->xkb_keymap);
    p->xkb_keymap = nullptr;
    p->keyboard_surface = nullptr;
}

static void on_seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    struct palkki *p = data;
    bool has_keyboard = (caps & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
    if (has_keyboard && p->keyboard == nullptr) {
        if (p->xkb_context == nullptr) {
            p->xkb_context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        }
        p->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(p->keyboard, &keyboard_listener, p);
    } else if (!has_keyboard && p->keyboard != nullptr) {
        release_keyboard(p);
    }
    bool has_pointer = (caps & WL_SEAT_CAPABILITY_POINTER) != 0;
    if (has_pointer && p->pointer == nullptr) {
        p->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(p->pointer, &pointer_listener, p);
        if (p->cursor_shape_manager != nullptr) {
            p->cursor_shape_device =
                wp_cursor_shape_manager_v1_get_pointer(p->cursor_shape_manager, p->pointer);
        }
    } else if (!has_pointer && p->pointer != nullptr) {
        release_pointer(p);
        update_hover(p);
    }
}

static void on_seat_name([[maybe_unused]] void *data, [[maybe_unused]] struct wl_seat *seat,
                         [[maybe_unused]] const char *name) {}

static const struct wl_seat_listener seat_listener = {
    .capabilities = on_seat_capabilities,
    .name = on_seat_name,
};

/* ---------- foreign toplevels ---------- */

static void toplevel_destroy(struct toplevel *t) {
    if (t->p->thumb.toplevel == t) {
        thumbnail_hide(t->p);
    }
    wl_list_remove(&t->link); // first: closing its menu updates the hover over the others
    if (t->p->menu.window == t) {
        menu_close(t->p);
    }
    if (t->p->window_menu_dismissed == t) {
        t->p->window_menu_dismissed = nullptr;
    }
    if (t->p->task_press.active && t->p->task_press.t == t) {
        task_press_cancel(t->p); // its button is gone: no click, no more drag
        schedule_redraw(t->p);
    }
    if (t->mapping != nullptr) {
        hyprland_toplevel_window_mapping_handle_v1_destroy(t->mapping);
    }
    zwlr_foreign_toplevel_handle_v1_destroy(t->handle);
    free(t->workspace);
    free(t->title);
    free(t->app_id);
    free(t);
}

static void on_toplevel_title(void *data,
                              [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *handle,
                              const char *title) {
    struct toplevel *t = data;
    replace_str(&t->title, title);
}

static void on_toplevel_app_id(void *data,
                               [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *handle,
                               const char *app_id) {
    struct toplevel *t = data;
    replace_str(&t->app_id, app_id);
}

/* Hyprland puts a window on one output at a time: leave the old one, enter the new one. */
static void on_toplevel_output_enter(void *data,
                                     [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *h,
                                     struct wl_output *output) {
    struct toplevel *t = data;
    t->output = output; // takes effect at done
}

static void on_toplevel_output_leave(void *data,
                                     [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *h,
                                     struct wl_output *output) {
    struct toplevel *t = data;
    if (t->output == output) {
        t->output = nullptr;
    }
}

static void on_toplevel_state(void *data,
                              [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *handle,
                              struct wl_array *states) {
    struct toplevel *t = data;
    t->activated = false;
    t->minimized = false;
    uint32_t *state;
    wl_array_for_each(state, states) {
        if (*state == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) {
            t->activated = true;
        } else if (*state == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) {
            t->minimized = true;
        }
    }
    if (t->activated) {
        t->minimized_by_us = false; // brought back some other way (a key bind, a click elsewhere)
    }
}

/* The cached icon for app_id, looked up the first time an app id is seen. */
static struct app_icon *app_icon_get(struct palkki *p, const char *app_id) {
    struct app_icon *a;
    wl_list_for_each(a, &p->app_icons, link) {
        if (strcmp(a->app_id, app_id) == 0) {
            return a;
        }
    }
    a = calloc(1, sizeof(*a));
    if (a == nullptr || (a->app_id = strdup(app_id)) == nullptr) {
        free(a);
        return nullptr;
    }
    icon_for_app(&p->icon_theme, app_id, WINDOW_ICON_SIZE, &a->icon);
    wl_list_insert(&p->app_icons, &a->link);
    return a;
}

static void on_toplevel_done(void *data,
                             [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *handle) {
    struct toplevel *t = data;
    if (t->app_id != nullptr && (t->icon == nullptr || strcmp(t->icon->app_id, t->app_id) != 0)) {
        t->icon = app_icon_get(t->p, t->app_id);
    }
    struct thumbnail *th = &t->p->thumb;
    if (th->toplevel == t && th->surface != nullptr && th->capture.pixels != nullptr) {
        thumbnail_present(t->p); // the title may have changed; a still window sends no frame
    }
    schedule_redraw(t->p);
    update_hover(t->p); // a new window may have shifted the buttons
}

static void on_toplevel_closed(void *data,
                               [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *handle) {
    struct toplevel *t = data;
    struct palkki *p = t->p;
    toplevel_destroy(t);
    schedule_redraw(p);
    update_hover(p);
}

static void on_toplevel_parent([[maybe_unused]] void *data,
                               [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *handle,
                               [[maybe_unused]] struct zwlr_foreign_toplevel_handle_v1 *parent) {}

static const struct zwlr_foreign_toplevel_handle_v1_listener toplevel_listener = {
    .title = on_toplevel_title,
    .app_id = on_toplevel_app_id,
    .output_enter = on_toplevel_output_enter,
    .output_leave = on_toplevel_output_leave,
    .state = on_toplevel_state,
    .done = on_toplevel_done,
    .closed = on_toplevel_closed,
    .parent = on_toplevel_parent,
};

static void toplevel_mapped(struct toplevel *t, uint64_t address) {
    hyprland_toplevel_window_mapping_handle_v1_destroy(t->mapping);
    t->mapping = nullptr;
    t->address = address;
    t->p->hypr.stale = true; // the window may have been in the last answer, not known as this one
}

static void
on_mapping_address(void *data,
                   [[maybe_unused]] struct hyprland_toplevel_window_mapping_handle_v1 *mapping,
                   uint32_t hi, uint32_t lo) {
    toplevel_mapped(data, (uint64_t)hi << 32 | lo);
}

static void
on_mapping_failed(void *data,
                  [[maybe_unused]] struct hyprland_toplevel_window_mapping_handle_v1 *mapping) {
    toplevel_mapped(data, 0);
}

static const struct hyprland_toplevel_window_mapping_handle_v1_listener mapping_listener = {
    .window_address = on_mapping_address,
    .failed = on_mapping_failed,
};

/* Asks Hyprland which workspace each window is on, after its events said that may have changed. */
static void toplevels_update_workspaces(struct palkki *p) {
    struct hypr_client *clients = nullptr;
    size_t count = 0;
    if (!hypr_clients(&p->hypr, &clients, &count)) {
        return;
    }
    struct toplevel *t;
    wl_list_for_each(t, &p->toplevels, link) {
        for (size_t i = 0; i < count && t->address != 0; i++) {
            if (clients[i].address != t->address) {
                continue;
            }
            t->pinned = clients[i].pinned;
            // minimized: it still belongs to the workspace it left. This also tells of windows
            // minimized by their title bar, or before palkki started
            t->minimized_by_us = strcmp(clients[i].workspace, MINIMIZED_WORKSPACE) == 0;
            if (!t->minimized_by_us) {
                replace_str(&t->workspace, clients[i].workspace);
            }
            break;
        }
    }
    free(clients);
    schedule_redraw(p);
    update_hover(p);
}

static void on_manager_toplevel(void *data,
                                [[maybe_unused]] struct zwlr_foreign_toplevel_manager_v1 *manager,
                                struct zwlr_foreign_toplevel_handle_v1 *handle) {
    struct palkki *p = data;
    struct toplevel *t = calloc(1, sizeof(*t));
    if (t == nullptr) {
        zwlr_foreign_toplevel_handle_v1_destroy(handle);
        return;
    }
    t->p = p;
    t->handle = handle;
    wl_list_insert(p->toplevels.prev, &t->link); // append: keep creation order
    zwlr_foreign_toplevel_handle_v1_add_listener(handle, &toplevel_listener, t);
    if (p->mapping_manager != nullptr && p->hypr_ok) {
        t->mapping = hyprland_toplevel_mapping_manager_v1_get_window_for_toplevel_wlr(
            p->mapping_manager, handle);
        hyprland_toplevel_window_mapping_handle_v1_add_listener(t->mapping, &mapping_listener, t);
    }
}

static void on_manager_finished(void *data, struct zwlr_foreign_toplevel_manager_v1 *manager) {
    struct palkki *p = data;
    zwlr_foreign_toplevel_manager_v1_destroy(manager);
    p->toplevel_manager = nullptr;
}

static const struct zwlr_foreign_toplevel_manager_v1_listener toplevel_manager_listener = {
    .toplevel = on_manager_toplevel,
    .finished = on_manager_finished,
};

/* ---------- bars ---------- */

static void on_layer_configure(void *data, struct zwlr_layer_surface_v1 *layer_surface,
                               uint32_t serial, uint32_t width, uint32_t height) {
    struct bar *b = data;
    zwlr_layer_surface_v1_ack_configure(layer_surface, serial);
    if (width == 0 || height == 0) {
        return;
    }
    b->width = width;
    b->height = height;
    b->configured = true;
    bar_schedule_redraw(b);
    update_hover(b->p); // the bar's width moves the tray and window buttons
}

static void bar_destroy(struct bar *b);

static void on_layer_closed(void *data,
                            [[maybe_unused]] struct zwlr_layer_surface_v1 *layer_surface) {
    bar_destroy(data); // e.g. its monitor went away; the others stay
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
    .configure = on_layer_configure,
    .closed = on_layer_closed,
};

static void bar_create(struct palkki *p, struct output *o) {
    struct bar *b = calloc(1, sizeof(*b));
    if (b == nullptr) {
        return;
    }
    b->p = p;
    b->output = o;
    b->surface = wl_compositor_create_surface(p->compositor);
    b->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        p->layer_shell, b->surface, o->wl_output, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "palkki");
    zwlr_layer_surface_v1_add_listener(b->layer_surface, &layer_surface_listener, b);
    zwlr_layer_surface_v1_set_anchor(b->layer_surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                           ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                                           ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(b->layer_surface, 0, BAR_HEIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(b->layer_surface, (int32_t)BAR_HEIGHT);
    wl_surface_commit(b->surface); // initial commit without buffer -> triggers configure
    o->bar = b;
    wl_list_insert(p->bars.prev, &b->link);
}

/* Destroys bar b, dropping everything that pointed into it. */
static void bar_destroy(struct bar *b) {
    struct palkki *p = b->p;
    if (p->menu.bar == b) {
        menu_close(p);
    }
    if (p->calendar.bar == b) {
        calendar_close(p);
    }
    if (p->wifi_panel.bar == b) {
        wifi_panel_close(p);
    }
    if (p->battery_popup.bar == b) {
        battery_popup_close(p);
    }
    if (p->audio_panel.bar == b) {
        audio_panel_close(p);
    }
    if (p->brightness_panel.bar == b) {
        brightness_panel_close(p);
    }
    if (p->menu_request.bar == b) {
        p->menu_request.bar = nullptr;
    }
    if (p->thumb.bar == b) {
        thumbnail_hide(p);
    }
    if (p->tray_press.bar == b) {
        p->tray_press.bar = nullptr;
        p->tray_press.dragging = false;
    }
    if (p->task_press.bar == b) {
        task_press_cancel(p);
    }
    if (p->pointer_bar == b) {
        p->pointer_bar = nullptr;
    }
    if (p->pointer_surface == b->surface) {
        p->pointer_surface = nullptr;
    }
    if (b->output != nullptr) {
        b->output->bar = nullptr;
    }
    if (b->frame_callback != nullptr) {
        wl_callback_destroy(b->frame_callback);
    }
    for (int i = 0; i < BUFFER_COUNT; i++) {
        buffer_destroy(&b->buffers[i]);
    }
    if (b->effect != nullptr) {
        ext_background_effect_surface_v1_destroy(b->effect);
    }
    zwlr_layer_surface_v1_destroy(b->layer_surface);
    wl_surface_destroy(b->surface);
    wl_list_remove(&b->link);
    free(b);
}

/* Gives a bar to every known monitor the config picks, and takes it from the others. */
static void bars_update(struct palkki *p) {
    if (p->compositor == nullptr || p->shm == nullptr || p->layer_shell == nullptr) {
        return; // not bound yet: main calls this again once they are
    }
    struct output *o;
    wl_list_for_each(o, &p->outputs, link) {
        bool want = o->ready && config_wants_monitor(&p->cfg, o->name);
        if (want && o->bar == nullptr) {
            bar_create(p, o);
        } else if (!want && o->bar != nullptr) {
            bar_destroy(o->bar);
        }
    }
}

/* ---------- workspace events ---------- */
/* Changes are drawn at the manager's done, which follows every batch of them. */

static void workspace_destroy(struct workspace *ws) {
    ext_workspace_handle_v1_destroy(ws->handle);
    wl_list_remove(&ws->link);
    free(ws->name);
    free(ws);
}

static void workspace_group_destroy(struct workspace_group *g) {
    struct workspace *ws;
    wl_list_for_each(ws, &g->p->workspaces, link) {
        if (ws->group == g) {
            ws->group = nullptr;
        }
    }
    ext_workspace_group_handle_v1_destroy(g->handle);
    wl_list_remove(&g->link);
    free(g);
}

static void on_workspace_id([[maybe_unused]] void *data,
                            [[maybe_unused]] struct ext_workspace_handle_v1 *handle,
                            [[maybe_unused]] const char *id) {}

static void on_workspace_name(void *data, [[maybe_unused]] struct ext_workspace_handle_v1 *handle,
                              const char *name) {
    struct workspace *ws = data;
    replace_str(&ws->name, name);
}

static void on_workspace_coordinates([[maybe_unused]] void *data,
                                     [[maybe_unused]] struct ext_workspace_handle_v1 *handle,
                                     [[maybe_unused]] struct wl_array *coordinates) {}

static void on_workspace_state(void *data, [[maybe_unused]] struct ext_workspace_handle_v1 *handle,
                               uint32_t state) {
    struct workspace *ws = data;
    ws->state = state;
    ws->state_fresh = true;
}

static void on_workspace_capabilities([[maybe_unused]] void *data,
                                      [[maybe_unused]] struct ext_workspace_handle_v1 *handle,
                                      [[maybe_unused]] uint32_t capabilities) {}

static void on_workspace_removed(void *data,
                                 [[maybe_unused]] struct ext_workspace_handle_v1 *handle) {
    workspace_destroy(data);
}

static const struct ext_workspace_handle_v1_listener workspace_listener = {
    .id = on_workspace_id,
    .name = on_workspace_name,
    .coordinates = on_workspace_coordinates,
    .state = on_workspace_state,
    .capabilities = on_workspace_capabilities,
    .removed = on_workspace_removed,
};

static void on_group_capabilities([[maybe_unused]] void *data,
                                  [[maybe_unused]] struct ext_workspace_group_handle_v1 *handle,
                                  [[maybe_unused]] uint32_t capabilities) {}

static void workspace_group_drop_output(struct workspace_group *g, struct wl_output *output) {
    for (int i = 0; i < g->output_count; i++) {
        if (g->outputs[i] == output) {
            g->outputs[i--] = g->outputs[--g->output_count];
        }
    }
}

static void on_group_output_enter(void *data,
                                  [[maybe_unused]] struct ext_workspace_group_handle_v1 *handle,
                                  struct wl_output *output) {
    struct workspace_group *g = data;
    workspace_group_drop_output(g, output); // listed once, even if it is announced twice
    if (output != nullptr && g->output_count < CONFIG_MAX_MONITORS) {
        g->outputs[g->output_count++] = output;
    }
}

static void on_group_output_leave(void *data,
                                  [[maybe_unused]] struct ext_workspace_group_handle_v1 *handle,
                                  struct wl_output *output) {
    workspace_group_drop_output(data, output);
}

static void on_group_workspace_enter(void *data,
                                     [[maybe_unused]] struct ext_workspace_group_handle_v1 *handle,
                                     struct ext_workspace_handle_v1 *workspace) {
    struct workspace *ws =
        workspace != nullptr ? ext_workspace_handle_v1_get_user_data(workspace) : nullptr;
    if (ws == nullptr) {
        return;
    }
    // The shown workspace of an unplugged monitor moves behind another monitor's, but Hyprland
    // doesn't send that it is no longer active
    struct workspace *other;
    wl_list_for_each(other, &ws->p->workspaces, link) {
        if (other != ws && other->group == data && workspace_is_active(other) &&
            (other->state & EXT_WORKSPACE_HANDLE_V1_STATE_HIDDEN) == 0 && !ws->state_fresh) {
            ws->state &= ~(uint32_t)EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE;
        }
    }
    ws->group = data;
}

static void on_group_workspace_leave(void *data,
                                     [[maybe_unused]] struct ext_workspace_group_handle_v1 *handle,
                                     struct ext_workspace_handle_v1 *workspace) {
    struct workspace *ws =
        workspace != nullptr ? ext_workspace_handle_v1_get_user_data(workspace) : nullptr;
    if (ws != nullptr && ws->group == data) {
        ws->group = nullptr;
    }
}

static void on_group_removed(void *data,
                             [[maybe_unused]] struct ext_workspace_group_handle_v1 *handle) {
    workspace_group_destroy(data);
}

static const struct ext_workspace_group_handle_v1_listener workspace_group_listener = {
    .capabilities = on_group_capabilities,
    .output_enter = on_group_output_enter,
    .output_leave = on_group_output_leave,
    .workspace_enter = on_group_workspace_enter,
    .workspace_leave = on_group_workspace_leave,
    .removed = on_group_removed,
};

static void on_manager_workspace_group(void *data,
                                       [[maybe_unused]] struct ext_workspace_manager_v1 *manager,
                                       struct ext_workspace_group_handle_v1 *handle) {
    struct palkki *p = data;
    struct workspace_group *g = calloc(1, sizeof(*g));
    if (g == nullptr) {
        ext_workspace_group_handle_v1_destroy(handle);
        return;
    }
    g->p = p;
    g->handle = handle;
    wl_list_insert(p->workspace_groups.prev, &g->link);
    ext_workspace_group_handle_v1_add_listener(handle, &workspace_group_listener, g);
}

static void on_manager_workspace(void *data,
                                 [[maybe_unused]] struct ext_workspace_manager_v1 *manager,
                                 struct ext_workspace_handle_v1 *handle) {
    struct palkki *p = data;
    struct workspace *ws = calloc(1, sizeof(*ws));
    if (ws == nullptr) {
        ext_workspace_handle_v1_destroy(handle);
        return;
    }
    ws->p = p;
    ws->handle = handle;
    wl_list_insert(p->workspaces.prev, &ws->link);
    ext_workspace_handle_v1_add_listener(handle, &workspace_listener, ws);
}

static void on_workspaces_done(void *data,
                               [[maybe_unused]] struct ext_workspace_manager_v1 *manager) {
    struct palkki *p = data;
    struct workspace *ws;
    wl_list_for_each(ws, &p->workspaces, link) { ws->state_fresh = false; }
    schedule_redraw(p);
    update_hover(p); // other windows' buttons may be under the pointer now
}

static void on_workspaces_finished(void *data, struct ext_workspace_manager_v1 *manager) {
    struct palkki *p = data;
    ext_workspace_manager_v1_destroy(manager);
    p->workspace_manager = nullptr;
}

static const struct ext_workspace_manager_v1_listener workspace_manager_listener = {
    .workspace_group = on_manager_workspace_group,
    .workspace = on_manager_workspace,
    .done = on_workspaces_done,
    .finished = on_workspaces_finished,
};

/* ---------- outputs ---------- */

static void on_output_geometry([[maybe_unused]] void *data,
                               [[maybe_unused]] struct wl_output *wl_output,
                               [[maybe_unused]] int32_t x, [[maybe_unused]] int32_t y,
                               [[maybe_unused]] int32_t physical_width,
                               [[maybe_unused]] int32_t physical_height,
                               [[maybe_unused]] int32_t subpixel, [[maybe_unused]] const char *make,
                               [[maybe_unused]] const char *model,
                               [[maybe_unused]] int32_t transform) {}

static void on_output_mode([[maybe_unused]] void *data,
                           [[maybe_unused]] struct wl_output *wl_output,
                           [[maybe_unused]] uint32_t flags, [[maybe_unused]] int32_t width,
                           [[maybe_unused]] int32_t height, [[maybe_unused]] int32_t refresh) {}

static void on_output_done(void *data, [[maybe_unused]] struct wl_output *wl_output) {
    struct output *o = data;
    o->ready = true;
    bars_update(o->p);
}

static void on_output_scale([[maybe_unused]] void *data,
                            [[maybe_unused]] struct wl_output *wl_output,
                            [[maybe_unused]] int32_t factor) {}

static void on_output_name(void *data, [[maybe_unused]] struct wl_output *wl_output,
                           const char *name) {
    struct output *o = data;
    free(o->name);
    o->name = strdup(name);
}

static void on_output_description([[maybe_unused]] void *data,
                                  [[maybe_unused]] struct wl_output *wl_output,
                                  [[maybe_unused]] const char *description) {}

static const struct wl_output_listener output_listener = {
    .geometry = on_output_geometry,
    .mode = on_output_mode,
    .done = on_output_done,
    .scale = on_output_scale,
    .name = on_output_name,
    .description = on_output_description,
};

static void output_destroy(struct output *o) {
    if (o->bar != nullptr) {
        bar_destroy(o->bar);
    }
    // Its windows move to another monitor, but Hyprland names the new one only when a window
    // changes workspace: until then they are on no known monitor and show on every bar.
    struct palkki *p = o->p;
    bool moved = false;
    struct toplevel *t;
    wl_list_for_each(t, &p->toplevels, link) {
        if (t->output == o->wl_output) {
            t->output = nullptr;
            moved = true;
        }
    }
    if (moved) {
        schedule_redraw(p);
        update_hover(p);
    }
    struct workspace_group *g;
    wl_list_for_each(g, &p->workspace_groups, link) {
        workspace_group_drop_output(g, o->wl_output);
    }
    wl_output_release(o->wl_output);
    wl_list_remove(&o->link);
    free(o->name);
    free(o);
}

/* ---------- registry ---------- */

static void on_wm_base_ping([[maybe_unused]] void *data, struct xdg_wm_base *wm_base,
                            uint32_t serial) {
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {.ping = on_wm_base_ping};

static uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void on_background_effect_capabilities(
    void *data, [[maybe_unused]] struct ext_background_effect_manager_v1 *manager, uint32_t flags) {
    struct palkki *p = data;
    p->blur_capable = (flags & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR) != 0;
    struct bar *b;
    wl_list_for_each(b, &p->bars, link) {
        b->blur_width = -1; // set the region again, or clear it
        bar_schedule_redraw(b);
    }
    calendar_draw(p);
}

static const struct ext_background_effect_manager_v1_listener background_effect_listener = {
    .capabilities = on_background_effect_capabilities,
};

static void on_global(void *data, struct wl_registry *registry, uint32_t name,
                      const char *interface, uint32_t version) {
    struct palkki *p = data;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        p->compositor =
            wl_registry_bind(registry, name, &wl_compositor_interface, min_u32(version, 4));
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        p->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, wl_output_interface.name) == 0 && version >= 3) {
        // v4 for its name, which the config refers to; v3 has none (then only `all` matches)
        struct output *o = calloc(1, sizeof(*o));
        if (o != nullptr) {
            o->p = p;
            o->global = name;
            o->wl_output =
                wl_registry_bind(registry, name, &wl_output_interface, min_u32(version, 4));
            wl_output_add_listener(o->wl_output, &output_listener, o);
            wl_list_insert(p->outputs.prev, &o->link);
        }
    } else if (strcmp(interface, wl_seat_interface.name) == 0 && p->seat == nullptr) {
        p->seat = wl_registry_bind(registry, name, &wl_seat_interface, min_u32(version, 7));
        wl_seat_add_listener(p->seat, &seat_listener, p);
    } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
        p->layer_shell =
            wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, min_u32(version, 4));
    } else if (strcmp(interface, zwlr_foreign_toplevel_manager_v1_interface.name) == 0) {
        // bound by main once the outputs are: the windows it lists at once name their output
        p->toplevel_manager_global = name;
        p->toplevel_manager_version = min_u32(version, 3);
    } else if (strcmp(interface, hyprland_toplevel_export_manager_v1_interface.name) == 0 &&
               version >= 2) {
        p->export_manager =
            wl_registry_bind(registry, name, &hyprland_toplevel_export_manager_v1_interface, 2);
    } else if (strcmp(interface, hyprland_toplevel_mapping_manager_v1_interface.name) == 0) {
        p->mapping_manager =
            wl_registry_bind(registry, name, &hyprland_toplevel_mapping_manager_v1_interface, 1);
    } else if (strcmp(interface, ext_workspace_manager_v1_interface.name) == 0) {
        p->workspace_manager_global = name; // bound by main once the outputs are, as above
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        p->wm_base_version = min_u32(version, 3); // 3: xdg_popup.reposition
        p->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, p->wm_base_version);
        xdg_wm_base_add_listener(p->wm_base, &wm_base_listener, p);
    } else if (strcmp(interface, ext_background_effect_manager_v1_interface.name) == 0) {
        p->background_effect_manager =
            wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1);
        ext_background_effect_manager_v1_add_listener(p->background_effect_manager,
                                                      &background_effect_listener, p);
    } else if (strcmp(interface, wp_cursor_shape_manager_v1_interface.name) == 0) {
        p->cursor_shape_manager =
            wl_registry_bind(registry, name, &wp_cursor_shape_manager_v1_interface, 1);
    }
}

static void on_global_remove(void *data, [[maybe_unused]] struct wl_registry *registry,
                             uint32_t name) {
    struct palkki *p = data;
    struct output *o, *tmp;
    wl_list_for_each_safe(o, tmp, &p->outputs, link) {
        if (o->global == name) {
            output_destroy(o);
        }
    }
}

static const struct wl_registry_listener registry_listener = {
    .global = on_global,
    .global_remove = on_global_remove,
};

/* ---------- clock ---------- */

/*
 * Width that fits format whatever the time: the format rendered with every digit replaced by the
 * font's widest digit, so the buttons don't shift as the minutes change.
 */
static int32_t clock_text_width(struct font *font, const char *format) {
    char widest = '0';
    int32_t widest_w = 0;
    for (char d = '0'; d <= '9'; d++) {
        char s[2] = {d, '\0'};
        int32_t w = text_width(font, s);
        if (w > widest_w) {
            widest_w = w;
            widest = d;
        }
    }
    char text[64];
    time_t now = calendar_now();
    struct tm tm;
    if (localtime_r(&now, &tm) == nullptr || strftime(text, sizeof(text), format, &tm) == 0) {
        return 0;
    }
    for (char *s = text; *s != '\0'; s++) {
        if (*s >= '0' && *s <= '9') {
            *s = widest;
        }
    }
    return text_width(font, text);
}

/* The clock area fits the time and the date under it. */
static int32_t clock_area_width(struct palkki *p) {
    int32_t tw = clock_text_width(&p->font, CLOCK_FORMAT);
    int32_t dw = clock_text_width(small_font(p), CLOCK_DATE_FORMAT);
    return (tw > dw ? tw : dw) + 2 * CLOCK_PAD;
}

/*
 * Arms the clock timer for the start of the next minute. Absolute CLOCK_REALTIME with
 * TFD_TIMER_CANCEL_ON_SET: a clock change (NTP step, resume from suspend) wakes it early too.
 */
static void clock_arm(int fd) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    struct itimerspec its = {.it_value = {.tv_sec = (now.tv_sec / 60 + 1) * 60}};
    if (timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &its, nullptr) == -1) {
        perror("timerfd_settime");
    }
}

static void on_clock_timer(struct palkki *p) {
    uint64_t expirations;
    // ECANCELED: the wall clock was set; either way redraw and re-arm
    if (read(p->clock_fd, &expirations, sizeof(expirations)) == -1 && errno == EAGAIN) {
        return;
    }
    clock_arm(p->clock_fd);
    schedule_redraw(p);
    calendar_draw(p); // the day may have changed
}

/* ---------- config ---------- */

constexpr uint32_t CONFIG_WATCH_EVENTS =
    IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM;

/* Watches the directories of the files the config includes (a matugen colour file), so
 * regenerating one reloads too. inotify doesn't add a directory twice. */
static void config_watch_includes(struct palkki *p) {
    if (p->config_fd < 0) {
        return;
    }
    for (int i = 0; i < p->cfg.include_count; i++) {
        char dir[PATH_MAX];
        snprintf(dir, sizeof(dir), "%s", p->cfg.includes[i]);
        char *slash = strrchr(dir, '/');
        if (slash != nullptr) {
            *slash = '\0';
            inotify_add_watch(p->config_fd, dir[0] != '\0' ? dir : "/", CONFIG_WATCH_EVENTS);
        }
    }
}

/* Whether an inotify event names the config or one of its includes (by file name only: a
 * same-named file in another watched directory reloads needlessly, which is harmless). */
static bool config_event_matters(const struct palkki *p, const char *name) {
    if (strcmp(name, "config") == 0) {
        return true;
    }
    for (int i = 0; i < p->cfg.include_count; i++) {
        const char *slash = strrchr(p->cfg.includes[i], '/');
        if (strcmp(name, slash != nullptr ? slash + 1 : p->cfg.includes[i]) == 0) {
            return true;
        }
    }
    return false;
}

/* Loads the config and watches its directory, so saving the file (also by an editor that
 * writes a new file and renames it over the old one) reloads it. */
static void config_init(struct palkki *p) {
    p->config_fd = -1;
    if (!config_paths(p->config_file, p->config_dir)) {
        config_defaults(&p->cfg);
        return;
    }
    config_load(&p->cfg, p->config_file);
    p->config_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (p->config_fd >= 0 &&
        inotify_add_watch(p->config_fd, p->config_dir, CONFIG_WATCH_EVENTS) < 0) {
        close(p->config_fd); // no config directory: nothing to watch until a restart
        p->config_fd = -1;
    }
    config_watch_includes(p);
}

static void on_config_changed(struct palkki *p) {
    alignas(struct inotify_event) char buf[4096];
    bool reload = false;
    ssize_t n;
    while ((n = read(p->config_fd, buf, sizeof(buf))) > 0) {
        for (char *at = buf; at < buf + n;) {
            const struct inotify_event *ev = (const struct inotify_event *)at;
            if (ev->len > 0 && config_event_matters(p, ev->name)) {
                reload = true;
            }
            at += sizeof(*ev) + ev->len;
        }
    }
    if (!reload) {
        return;
    }
    config_load(&p->cfg, p->config_file);
    config_watch_includes(p); // a new `include`
    bars_update(p); // `monitors` may have changed
    schedule_redraw(p);
    update_hover(p); // `thumbnails = off` hides an open one
    for (int k = 0; k < p->menu.depth; k++) {
        menu_draw(p, &p->menu.levels[k]);
    }
    calendar_draw(p); // colors, `calendar_transparency`, `corner_radius`, `blur`
    if (p->cfg.wifi) {
        wifi_start(p);
    } else {
        wifi_stop(p);
    }
    wifi_panel_draw(p); // likewise, `wifi_transparency`
    if (p->cfg.battery) {
        battery_start(p);
    } else {
        battery_stop(p);
    }
    battery_popup_draw(p);
    if (p->cfg.audio) {
        audio_start(p);
    } else {
        audio_stop(p);
    }
    audio_panel_draw(p); // `audio_transparency`
    if (p->cfg.brightness) {
        brightness_start(p);
    } else {
        brightness_stop(p);
    }
    brightness_panel_draw(p);
    if (!p->cfg.volume_osd) {
        osd_hide_kind(p, false);
    }
    if (!p->cfg.brightness_osd) {
        osd_hide_kind(p, true);
    }
    if (p->thumb.surface != nullptr && p->thumb.capture.pixels != nullptr) {
        thumbnail_present(p); // likewise for the thumbnail
    }
}

/* ---------- main ---------- */

static void cleanup(struct palkki *p) {
    tray_shutdown(p);
    wifi_stop(p);
    battery_stop(p);
    audio_stop(p);
    brightness_stop(p);
    calendar_close(p);
    thumbnail_hide(p);
    struct toplevel *t, *tmp;
    wl_list_for_each_safe(t, tmp, &p->toplevels, link) { toplevel_destroy(t); }
    release_pointer(p);
    release_keyboard(p);
    xkb_context_unref(p->xkb_context);
    if (p->seat != nullptr) {
        wl_seat_release(p->seat);
    }
    if (p->cursor_shape_manager != nullptr) {
        wp_cursor_shape_manager_v1_destroy(p->cursor_shape_manager);
    }
    if (p->wm_base != nullptr) {
        xdg_wm_base_destroy(p->wm_base);
    }
    if (p->background_effect_manager != nullptr) {
        ext_background_effect_manager_v1_destroy(p->background_effect_manager);
    }
    if (p->export_manager != nullptr) {
        hyprland_toplevel_export_manager_v1_destroy(p->export_manager);
    }
    if (p->toplevel_manager != nullptr) {
        zwlr_foreign_toplevel_manager_v1_destroy(p->toplevel_manager);
    }
    if (p->mapping_manager != nullptr) {
        hyprland_toplevel_mapping_manager_v1_destroy(p->mapping_manager);
    }
    struct workspace *ws, *wstmp;
    wl_list_for_each_safe(ws, wstmp, &p->workspaces, link) { workspace_destroy(ws); }
    struct workspace_group *g, *gtmp;
    wl_list_for_each_safe(g, gtmp, &p->workspace_groups, link) { workspace_group_destroy(g); }
    if (p->workspace_manager != nullptr) {
        ext_workspace_manager_v1_destroy(p->workspace_manager);
    }
    if (p->hypr_ok) {
        hypr_finish(&p->hypr);
    }
    struct output *o, *otmp;
    wl_list_for_each_safe(o, otmp, &p->outputs, link) { output_destroy(o); }
    if (p->layer_shell != nullptr) {
        zwlr_layer_shell_v1_destroy(p->layer_shell);
    }
    if (p->shm != nullptr) {
        wl_shm_destroy(p->shm);
    }
    if (p->compositor != nullptr) {
        wl_compositor_destroy(p->compositor);
    }
    if (p->registry != nullptr) {
        wl_registry_destroy(p->registry);
    }
    wl_display_disconnect(p->display);
    if (p->clock_fd >= 0) {
        close(p->clock_fd);
    }
    if (p->config_fd >= 0) {
        close(p->config_fd);
    }
    if (p->repeat_fd >= 0) {
        close(p->repeat_fd);
    }
    if (p->osd_fd >= 0) {
        close(p->osd_fd);
    }
    struct app_icon *a, *atmp;
    wl_list_for_each_safe(a, atmp, &p->app_icons, link) {
        icon_free(&a->icon);
        free(a->app_id);
        free(a);
    }
    icon_theme_finish(&p->icon_theme);
    font_finish(&p->font);
    if (p->font_small_ok) {
        font_finish(&p->font_small);
    }
    free(p->task_press.pin_id);
    pins_free(&p->pins);
    free(p->launcher_menu_dismissed);
}

int main(void) {
    struct palkki p = {.running = true, .clock_fd = -1, .repeat_fd = -1, .osd_fd = -1};
    config_init(&p);
    wl_list_init(&p.outputs);
    wl_list_init(&p.bars);
    wl_list_init(&p.app_icons);
    icon_theme_init(&p.icon_theme);
    wl_list_init(&p.toplevels);
    wl_list_init(&p.workspace_groups);
    wl_list_init(&p.workspaces);
    pins_load(&p.pins);

    struct sigaction sa = {.sa_handler = on_signal}; // no SA_RESTART: interrupt poll()
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    if (!font_init(&p.font, FONT_PATTERN, FONT_SIZE)) {
        return PALKKI_ERR_FONT;
    }
    p.font_small_ok = font_init(&p.font_small, FONT_PATTERN, FONT_SIZE_SMALL);
    setlocale(LC_TIME, ""); // calendar names and first weekday; nothing else follows the locale
    tzset();
    p.clock_width = clock_area_width(&p);
    p.clock_fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (p.clock_fd == -1) {
        perror("timerfd_create"); // the clock still shows, it just won't tick
    } else {
        clock_arm(p.clock_fd);
    }
    p.display = wl_display_connect(nullptr);
    if (p.display == nullptr) {
        font_finish(&p.font);
        if (p.font_small_ok) {
            font_finish(&p.font_small);
        }
        return PALKKI_ERR_NO_WL_DISPLAY;
    }
    p.registry = wl_display_get_registry(p.display);
    if (p.registry == nullptr) {
        cleanup(&p);
        return PALKKI_ERR_NO_WL_REGISTRY;
    }
    wl_registry_add_listener(p.registry, &registry_listener, &p);
    if (wl_display_roundtrip(p.display) == -1) {
        cleanup(&p);
        return PALKKI_ERR_WL_DISPLAY_ROUNDTRIP;
    }
    if (p.compositor == nullptr || p.shm == nullptr || p.layer_shell == nullptr) {
        fprintf(stderr, "palkki: compositor lacks wl_compositor, wl_shm or layer-shell\n");
        cleanup(&p);
        return PALKKI_ERR_MISSING_GLOBALS;
    }
    if (p.workspace_manager_global != 0) {
        p.workspace_manager = wl_registry_bind(p.registry, p.workspace_manager_global,
                                               &ext_workspace_manager_v1_interface, 1);
        ext_workspace_manager_v1_add_listener(p.workspace_manager, &workspace_manager_listener, &p);
    }
    p.hypr_ok = hypr_init(&p.hypr); // before the windows arrive, to ask for their addresses
    if (p.toplevel_manager_global != 0) {
        p.toplevel_manager = wl_registry_bind(p.registry, p.toplevel_manager_global,
                                              &zwlr_foreign_toplevel_manager_v1_interface,
                                              p.toplevel_manager_version);
        zwlr_foreign_toplevel_manager_v1_add_listener(p.toplevel_manager,
                                                      &toplevel_manager_listener, &p);
    }
    if (p.toplevel_manager == nullptr) {
        fprintf(stderr, "palkki: no zwlr_foreign_toplevel_manager_v1, window list disabled\n");
    }
    if (p.export_manager == nullptr) {
        fprintf(stderr,
                "palkki: no hyprland_toplevel_export_manager_v1 (v2), thumbnails disabled\n");
    }

    p.tray_ok = tray_init(&p.tray, TRAY_ICON_SIZE, &tray_listener, &p);
    if (p.tray_ok) {
        sd_bus_add_match_async(p.tray.bus, nullptr,
                               "type='signal',sender='org.freedesktop.DBus',"
                               "interface='org.freedesktop.DBus',member='NameOwnerChanged',"
                               "arg0='org.freedesktop.Notifications'",
                               on_notifications_owner_changed, nullptr, &p);
    }
    wifi_start(&p);
    battery_start(&p);
    audio_start(&p);
    brightness_start(&p);
    p.repeat_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    p.osd_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);

    // the outputs' names and done events: each monitor the config picks gets its bar
    if (wl_display_roundtrip(p.display) == -1) {
        cleanup(&p);
        return PALKKI_ERR_WL_DISPLAY_ROUNDTRIP;
    }
    bars_update(&p);
    if (wl_list_empty(&p.bars)) {
        fprintf(stderr, "palkki: no monitor matches `monitors` in %s; waiting for one\n",
                p.config_file);
    }

    // Own poll loop: wl_display_dispatch() retries poll() on EINTR, so signals would not wake it.
    int ret = PALKKI_OK;
    struct pollfd fds[12] = {
        {.fd = wl_display_get_fd(p.display), .events = POLLIN},
        {.fd = p.clock_fd, .events = POLLIN}, // a negative fd is ignored by poll()
        {.fd = -1},                           // D-Bus (tray)
        {.fd = p.config_fd, .events = POLLIN},
        {.fd = -1}, // D-Bus (Wi-Fi), the system bus
        {.fd = p.repeat_fd, .events = POLLIN},
        {.fd = -1},                   // D-Bus (battery), the system bus
        {.fd = -1, .events = POLLIN}, // PipeWire
        {.fd = p.osd_fd, .events = POLLIN},
        {.fd = -1},                    // D-Bus (brightness), the system bus
        {.fd = -1, .events = POLLPRI}, // the backlight's sysfs file
        {.fd = -1, .events = POLLIN},  // Hyprland's events
    };
    struct pollfd *pfd = &fds[0];
    while (p.running && !quit_requested) {
        if (p.tray_ok && !tray_dispatch(&p.tray)) {
            tray_shutdown(&p);
        }
        if (p.wifi_ok && !wifi_dispatch(&p.wifi)) {
            wifi_stop(&p);
        }
        if (p.battery_ok && !battery_dispatch(&p.battery)) {
            battery_stop(&p);
        }
        if (p.audio_ok) {
            audio_dispatch(&p.audio);
        }
        if (p.brightness_ok && !brightness_dispatch(&p.brightness)) {
            brightness_stop(&p);
        }
        if (p.hypr_ok && !hypr_dispatch_events(&p.hypr)) {
            p.hypr_ok = false; // every window is listed from now on
            schedule_redraw(&p);
        }
        if (p.hypr_ok && p.hypr.stale) {
            toplevels_update_workspaces(&p);
        }
        while (wl_display_prepare_read(p.display) != 0) {
            wl_display_dispatch_pending(p.display);
        }
        wl_display_flush(p.display);
        int timeout = -1;
        fds[2].fd = -1;
        if (p.tray_ok) {
            // after Wayland dispatch: its handlers may have queued D-Bus calls
            fds[2].fd = tray_fd(&p.tray);
            fds[2].events = tray_events(&p.tray);
            timeout = tray_timeout_ms(&p.tray);
        }
        fds[4].fd = -1;
        if (p.wifi_ok) {
            fds[4].fd = wifi_fd(&p.wifi);
            fds[4].events = wifi_events(&p.wifi);
            int t = wifi_timeout_ms(&p.wifi);
            if (t >= 0 && (timeout < 0 || t < timeout)) {
                timeout = t;
            }
        }
        fds[6].fd = -1;
        if (p.battery_ok) {
            fds[6].fd = battery_fd(&p.battery);
            fds[6].events = battery_events(&p.battery);
            int t = battery_timeout_ms(&p.battery);
            if (t >= 0 && (timeout < 0 || t < timeout)) {
                timeout = t;
            }
        }
        fds[11].fd = p.hypr_ok ? p.hypr.fd : -1;
        fds[7].fd = p.audio_ok ? audio_fd(&p.audio) : -1;
        fds[9].fd = fds[10].fd = -1;
        if (p.brightness_ok) {
            fds[9].fd = brightness_fd(&p.brightness);
            fds[9].events = brightness_events(&p.brightness);
            fds[10].fd = brightness_watch_fd(&p.brightness);
            int t = brightness_timeout_ms(&p.brightness);
            if (t >= 0 && (timeout < 0 || t < timeout)) {
                timeout = t;
            }
        }
        if (poll(fds, 12, timeout) == -1) {
            wl_display_cancel_read(p.display);
            if (errno == EINTR) {
                continue;
            }
            ret = PALKKI_ERR_WL_DISPLAY_ROUNDTRIP;
            break;
        }
        if (pfd->revents & (POLLERR | POLLHUP)) {
            wl_display_cancel_read(p.display);
            ret = PALKKI_ERR_WL_DISPLAY_ROUNDTRIP;
            break;
        }
        if (pfd->revents & POLLIN) {
            if (wl_display_read_events(p.display) == -1) {
                ret = PALKKI_ERR_WL_DISPLAY_ROUNDTRIP;
                break;
            }
        } else {
            wl_display_cancel_read(p.display);
        }
        if (wl_display_dispatch_pending(p.display) == -1) {
            ret = PALKKI_ERR_WL_DISPLAY_ROUNDTRIP;
            break;
        }
        if (fds[1].revents & POLLIN) {
            on_clock_timer(&p);
        }
        if (fds[3].revents & POLLIN) {
            on_config_changed(&p);
        }
        if (fds[5].revents & POLLIN) {
            on_key_repeat(&p);
        }
        if (fds[8].revents & POLLIN) {
            on_osd_timer(&p);
        }
    }
    if (p.failed) {
        ret = PALKKI_ERR_BUFFER;
    }

    cleanup(&p);
    return ret;
}
