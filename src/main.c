#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <linux/input-event-codes.h>
#include <locale.h>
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

#include "apps.h"
#include "calendar.h"
#include "config.h"
#include "cursor-shape-v1-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "hyprland-toplevel-export-v1-client-protocol.h"
#include "icons.h"
#include "pins.h"
#include "portal.h"
#include "render.h"
#include "tray.h"
#include "util.h"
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
    bool minimized_by_us;     // palkki minimized it and it hasn't been activated since
    struct app_icon *icon;    // for app_id; nullptr until the app id is known
    struct wl_output *output; // the monitor it is on; nullptr until the compositor says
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
    bool hover_pending; // focus moved between our surfaces: update_hover at wl_pointer.frame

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
    struct pins pins;                       // apps pinned to the bar, leftmost first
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

/* Window buttons fill [0, task_area_width) of the bar; tray and clock take the rest. */
static int32_t task_area_width(struct palkki *p, int32_t bar_width) {
    return bar_width - tray_width(p) - p->clock_width;
}

/* The tray item whose cell is under x on bar b, and that cell's left edge. */
static struct tray_item *tray_item_at(struct palkki *p, struct bar *b, double x, int32_t *cell_x) {
    if (!p->tray_ok || b == nullptr) {
        return nullptr;
    }
    int32_t left = task_area_width(p, (int32_t)b->width) + PAD;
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
    int32_t left = task_area_width(p, (int32_t)b->width) + PAD;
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
 * plus any whose monitor is not known yet, so no window goes missing from every bar.
 */
static bool bar_shows(const struct palkki *p, const struct bar *b, const struct toplevel *t) {
    return p->cfg.all_windows || t->output == nullptr || t->output == b->output->wl_output;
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
        int32_t w = button_width(task_area_width(p, (int32_t)b->width), (int32_t)count);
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
    int32_t w = button_width(task_area_width(p, (int32_t)b->width), (int32_t)count);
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
    int32_t w = button_width(task_area_width(p, c->width), (int32_t)count);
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

static void draw_tray(struct palkki *p, struct canvas *c) {
    if (!p->tray_ok) {
        return;
    }
    int32_t x = task_area_width(p, c->width) + PAD;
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

static void draw(struct bar *b, struct canvas *c) {
    struct palkki *p = b->p;
    fill_rect(c, 0, 0, c->width, c->height, p->cfg.background);
    if (p->cfg.show_border) {
        fill_rect(c, 0, 0, c->width, 1, p->cfg.border);
    }
    draw_toplevels(p, b, c);
    draw_tray(p, c);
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
    // translucent like the bar, or as `menu_opacity` says, unless `menu_transparency = off`
    uint32_t bg = p->cfg.background;
    if (p->cfg.menu_opacity >= 0) {
        bg = (bg & 0xffffff) | (uint32_t)(p->cfg.menu_opacity * 255 + 50) / 100 << 24;
    }
    if (!p->cfg.menu_transparency) {
        bg |= 0xff000000;
    }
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
    if (p->menu_request.item != nullptr) {
        tray_item_close_menu(p->menu_request.item); // a tray menu still loading: drop it
        p->menu_request.item = nullptr;
    }
    return true;
}

static void menu_open_level(struct palkki *p, int k, struct tray_menu_node *node) {
    if (k == 0) {
        calendar_close(p); // one popup holds the grab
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
    if (b == nullptr && k < 0 && !on_thumb && !on_calendar) {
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

static void on_seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    struct palkki *p = data;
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
    zwlr_foreign_toplevel_handle_v1_destroy(t->handle);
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
    if (p->thumb.surface != nullptr && p->thumb.capture.pixels != nullptr) {
        thumbnail_present(p); // likewise for the thumbnail
    }
}

/* ---------- main ---------- */

static void cleanup(struct palkki *p) {
    tray_shutdown(p);
    calendar_close(p);
    thumbnail_hide(p);
    struct toplevel *t, *tmp;
    wl_list_for_each_safe(t, tmp, &p->toplevels, link) { toplevel_destroy(t); }
    release_pointer(p);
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
    struct palkki p = {.running = true, .clock_fd = -1};
    config_init(&p);
    wl_list_init(&p.outputs);
    wl_list_init(&p.bars);
    wl_list_init(&p.app_icons);
    icon_theme_init(&p.icon_theme);
    wl_list_init(&p.toplevels);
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
    struct pollfd fds[4] = {
        {.fd = wl_display_get_fd(p.display), .events = POLLIN},
        {.fd = p.clock_fd, .events = POLLIN}, // a negative fd is ignored by poll()
        {.fd = -1},                           // D-Bus (tray)
        {.fd = p.config_fd, .events = POLLIN},
    };
    struct pollfd *pfd = &fds[0];
    while (p.running && !quit_requested) {
        if (p.tray_ok && !tray_dispatch(&p.tray)) {
            tray_shutdown(&p);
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
        if (poll(fds, 4, timeout) == -1) {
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
    }
    if (p.failed) {
        ret = PALKKI_ERR_BUFFER;
    }

    cleanup(&p);
    return ret;
}
