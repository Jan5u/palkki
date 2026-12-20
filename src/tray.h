#pragma once

#include <stddef.h>
#include <stdint.h>
#include <systemd/sd-bus.h>
#include <wayland-util.h>

#include "icons.h"

/*
 * System tray: StatusNotifierItem host over D-Bus (sd-bus). palkki becomes the
 * org.kde.StatusNotifierWatcher when no other one runs; otherwise it registers as a host with
 * the existing watcher. Item menus come over com.canonical.dbusmenu.
 */

enum tray_toggle {
    TRAY_TOGGLE_NONE,
    TRAY_TOGGLE_CHECK,
    TRAY_TOGGLE_RADIO,
};

struct tray_menu_node {
    int32_t id;
    char *label; // mnemonic underscores removed; never nullptr
    bool enabled;
    bool visible;
    bool separator;
    enum tray_toggle toggle;
    bool toggled;
    bool submenu; // has children, or will get them on AboutToShow (children-display)
    struct tray_menu_node *children;
    size_t child_count;
};

struct tray;

struct tray_item {
    struct wl_list link; // tray.items
    struct tray *tray;
    char *service; // as registered: a unique or well-known bus name
    char *owner;   // unique bus name: calls and signal matches go here
    char *path;
    char *id;     // the item's Id property (stable across restarts), nullptr if none
    bool ready;   // properties arrived at least once
    bool passive; // Status "Passive": hidden
    struct icon icon;
    char *menu_path; // dbusmenu object, nullptr if none
    bool item_is_menu;
    bool menu_wanted; // a menu is open (or opening): layout updates are fetched and reported
    sd_bus_slot *props_call;
    sd_bus_slot *item_signals;
    sd_bus_slot *menu_call;
    sd_bus_slot *menu_signals;
};

struct tray_listener {
    void (*changed)(void *data); // items added, removed or redrawn
    void (*item_removed)(void *data, struct tray_item *item); // before it is freed
    // A menu layout for an item with menu_wanted; the callee owns root (tray_menu_free)
    void (*menu)(void *data, struct tray_item *item, struct tray_menu_node *root);
};

struct tray {
    sd_bus *bus;
    struct wl_list items;
    int32_t icon_size;
    bool is_watcher;
    char host_name[64];
    const struct tray_listener *listener;
    void *data;
    struct icon_theme theme;
    char **order; // saved icon order: item Ids, leftmost first (tray_save_order)
    size_t order_count;
};

bool tray_init(struct tray *t, int32_t icon_size, const struct tray_listener *listener,
               void *data);
void tray_finish(struct tray *t);

/* Poll integration: the fd, the events to wait for and the timeout (-1 = none) in ms. */
int tray_fd(struct tray *t);
short tray_events(struct tray *t);
int tray_timeout_ms(struct tray *t);
/* Handles everything pending on the bus. Returns false if the connection is lost. */
bool tray_dispatch(struct tray *t);

static inline bool tray_item_visible(const struct tray_item *item) {
    return item->ready && !item->passive;
}

/*
 * Moves item next to other (before it, or after it if after) in tray.items. Items are placed
 * by the saved order when they appear; tray_save_order writes the current order to
 * $XDG_STATE_HOME/palkki/tray-order (one Id per line) so it holds across restarts.
 */
void tray_item_move(struct tray_item *item, struct tray_item *other, bool after);
void tray_save_order(struct tray *t);

void tray_item_activate(struct tray_item *item);           // left click
void tray_item_secondary_activate(struct tray_item *item); // middle click
void tray_item_context_menu(struct tray_item *item);       // right click without a dbusmenu

/* Fetches the dbusmenu layout; listener.menu gets it, and again on every change until close. */
void tray_item_open_menu(struct tray_item *item);
void tray_item_close_menu(struct tray_item *item);
void tray_menu_about_to_show(struct tray_item *item, int32_t id);
void tray_menu_clicked(struct tray_item *item, int32_t id);
void tray_menu_free(struct tray_menu_node *root);
