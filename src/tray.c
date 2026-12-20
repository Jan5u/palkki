#define _GNU_SOURCE
#include "tray.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

constexpr char WATCHER_NAME[] = "org.kde.StatusNotifierWatcher";
constexpr char WATCHER_PATH[] = "/StatusNotifierWatcher";
constexpr char WATCHER_IFACE[] = "org.kde.StatusNotifierWatcher";
constexpr char ITEM_IFACE[] = "org.kde.StatusNotifierItem";
constexpr char ITEM_DEFAULT_PATH[] = "/StatusNotifierItem";
constexpr char MENU_IFACE[] = "com.canonical.dbusmenu";
constexpr int32_t MAX_PIXMAP_SIDE = 1024;

/* ---------- helpers ---------- */

/* ---------- reading properties ---------- */

/* Reads a variant holding a string or object path into *out; skips anything else. */
static int read_variant_str(sd_bus_message *m, char **out) {
    char type;
    const char *contents;
    int r = sd_bus_message_peek_type(m, &type, &contents);
    if (r < 0) {
        return r;
    }
    if (contents == nullptr || (strcmp(contents, "s") != 0 && strcmp(contents, "o") != 0)) {
        return sd_bus_message_skip(m, "v");
    }
    const char *s;
    r = sd_bus_message_read(m, "v", contents, &s);
    if (r >= 0) {
        replace_str(out, s);
    }
    return r;
}

static int read_variant_bool(sd_bus_message *m, bool *out) {
    char type;
    const char *contents;
    int r = sd_bus_message_peek_type(m, &type, &contents);
    if (r < 0) {
        return r;
    }
    if (contents == nullptr || strcmp(contents, "b") != 0) {
        return sd_bus_message_skip(m, "v");
    }
    int v;
    r = sd_bus_message_read(m, "v", "b", &v);
    *out = v != 0;
    return r;
}

static int read_variant_int(sd_bus_message *m, int32_t *out) {
    char type;
    const char *contents;
    int r = sd_bus_message_peek_type(m, &type, &contents);
    if (r < 0) {
        return r;
    }
    if (contents == nullptr || strcmp(contents, "i") != 0) {
        return sd_bus_message_skip(m, "v");
    }
    return sd_bus_message_read(m, "v", "i", out);
}

/* IconPixmap: a(iiay), ARGB32 in network byte order, not premultiplied. Keeps the best size. */
static int read_pixmaps(sd_bus_message *m, int32_t want, struct icon *out) {
    char type;
    const char *contents;
    int r = sd_bus_message_peek_type(m, &type, &contents);
    if (r < 0) {
        return r;
    }
    if (contents == nullptr || strcmp(contents, "a(iiay)") != 0) {
        return sd_bus_message_skip(m, "v");
    }
    if ((r = sd_bus_message_enter_container(m, 'v', "a(iiay)")) < 0 ||
        (r = sd_bus_message_enter_container(m, 'a', "(iiay)")) < 0) {
        return r;
    }
    int32_t best = -1;
    while ((r = sd_bus_message_enter_container(m, 'r', "iiay")) > 0) {
        int32_t w, h;
        const uint8_t *data;
        size_t len;
        if ((r = sd_bus_message_read(m, "ii", &w, &h)) < 0 ||
            (r = sd_bus_message_read_array(m, 'y', (const void **)&data, &len)) < 0 ||
            (r = sd_bus_message_exit_container(m)) < 0) {
            return r;
        }
        if (w <= 0 || h <= 0 || w > MAX_PIXMAP_SIDE || h > MAX_PIXMAP_SIDE ||
            len != (size_t)w * (size_t)h * 4) {
            continue;
        }
        int32_t score = w >= want ? 100000 - w : w;
        if (score <= best) {
            continue;
        }
        uint32_t *pixels = malloc(len);
        if (pixels == nullptr) {
            continue;
        }
        for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
            const uint8_t *px = data + i * 4;
            uint32_t a = px[0];
            uint32_t rr = px[1] * a / 255, g = px[2] * a / 255, b = px[3] * a / 255;
            pixels[i] = a << 24 | rr << 16 | g << 8 | b;
        }
        icon_free(out);
        *out = (struct icon){.pixels = pixels, .width = w, .height = h};
        best = score;
    }
    if (r < 0) {
        return r;
    }
    if ((r = sd_bus_message_exit_container(m)) < 0) {
        return r;
    }
    return sd_bus_message_exit_container(m);
}

/* ---------- saved icon order ---------- */

constexpr char ORDER_FILE[] = "tray-order";

static void order_load(struct tray *t) {
    char path[PATH_MAX];
    if (state_file(ORDER_FILE, path, false)) {
        lines_load(path, &t->order, &t->order_count);
    }
}

/* Index of id in the saved order, or -1 if it has no saved position. */
static long order_rank(const struct tray *t, const char *id) {
    return str_index(t->order, t->order_count, id);
}

/* Moves item to its saved position: before the first item ranked after it or not ranked. */
static void item_place(struct tray_item *item) {
    struct tray *t = item->tray;
    long rank = order_rank(t, item->id);
    if (rank < 0) {
        return; // unknown: stays at the end, where it was added
    }
    wl_list_remove(&item->link);
    struct tray_item *other;
    wl_list_for_each(other, &t->items, link) {
        long r = order_rank(t, other->id);
        if (r < 0 || r > rank) {
            wl_list_insert(other->link.prev, &item->link);
            return;
        }
    }
    wl_list_insert(t->items.prev, &item->link);
}

void tray_item_move(struct tray_item *item, struct tray_item *other, bool after) {
    list_move_beside(&item->link, &other->link, after);
}

void tray_save_order(struct tray *t) {
    // the items present, left to right ...
    char **next = nullptr;
    size_t count = 0;
    struct tray_item *item;
    wl_list_for_each(item, &t->items, link) {
        if (item->id != nullptr && strchr(item->id, '\n') == nullptr &&
            str_index(next, count, item->id) < 0) {
            str_append(&next, &count, item->id);
        }
    }
    // ... and the remembered ones that are not running, each after the Id it followed before
    for (size_t i = 0; i < t->order_count; i++) {
        const char *id = t->order[i];
        if (str_index(next, count, id) >= 0 || !str_append(&next, &count, id)) {
            continue;
        }
        size_t at = 0;
        for (size_t j = i; j-- > 0;) {
            for (size_t k = 0; k + 1 < count; k++) {
                if (strcmp(next[k], t->order[j]) == 0) {
                    at = k + 1;
                    goto found;
                }
            }
        }
    found:;
        char *moved = next[count - 1];
        memmove(&next[at + 1], &next[at], (count - 1 - at) * sizeof(*next));
        next[at] = moved;
    }
    str_list_free(&t->order, &t->order_count);
    t->order = next;
    t->order_count = count;

    char path[PATH_MAX];
    if (state_file(ORDER_FILE, path, true)) {
        lines_save(path, t->order, t->order_count);
    }
}

/* ---------- items ---------- */

static int on_item_props(sd_bus_message *m, void *userdata, sd_bus_error *ret_error);

static void item_fetch(struct tray_item *item) {
    sd_bus_slot_unref(item->props_call);
    item->props_call = nullptr;
    int r = sd_bus_call_method_async(item->tray->bus, &item->props_call, item->owner, item->path,
                                     "org.freedesktop.DBus.Properties", "GetAll", on_item_props,
                                     item, "s", ITEM_IFACE);
    if (r < 0) {
        fprintf(stderr, "palkki: tray: GetAll on %s%s: %s\n", item->owner, item->path,
                strerror(-r));
    }
}

static int on_item_props(sd_bus_message *m, void *userdata,
                         [[maybe_unused]] sd_bus_error *ret_error) {
    struct tray_item *item = userdata;
    struct tray *t = item->tray;
    if (sd_bus_message_is_method_error(m, nullptr)) {
        const sd_bus_error *e = sd_bus_message_get_error(m);
        fprintf(stderr, "palkki: tray: %s%s: %s\n", item->owner, item->path,
                e != nullptr && e->message != nullptr ? e->message : "error");
        return 0;
    }

    char *status = nullptr, *icon_name = nullptr, *attention_name = nullptr;
    char *theme_path = nullptr, *menu = nullptr, *id = nullptr;
    bool item_is_menu = false;
    struct icon pixmap = {}, attention_pixmap = {};

    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    while (r >= 0 && (r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key;
        if ((r = sd_bus_message_read(m, "s", &key)) < 0) {
            break;
        }
        if (strcmp(key, "Status") == 0) {
            r = read_variant_str(m, &status);
        } else if (strcmp(key, "IconName") == 0) {
            r = read_variant_str(m, &icon_name);
        } else if (strcmp(key, "AttentionIconName") == 0) {
            r = read_variant_str(m, &attention_name);
        } else if (strcmp(key, "IconThemePath") == 0) {
            r = read_variant_str(m, &theme_path);
        } else if (strcmp(key, "Id") == 0) {
            r = read_variant_str(m, &id);
        } else if (strcmp(key, "Menu") == 0) {
            r = read_variant_str(m, &menu);
        } else if (strcmp(key, "ItemIsMenu") == 0) {
            r = read_variant_bool(m, &item_is_menu);
        } else if (strcmp(key, "IconPixmap") == 0) {
            r = read_pixmaps(m, t->icon_size, &pixmap);
        } else if (strcmp(key, "AttentionIconPixmap") == 0) {
            r = read_pixmaps(m, t->icon_size, &attention_pixmap);
        } else {
            r = sd_bus_message_skip(m, "v");
        }
        if (r >= 0) {
            r = sd_bus_message_exit_container(m);
        }
    }
    if (r < 0) {
        fprintf(stderr, "palkki: tray: bad properties from %s%s: %s\n", item->owner, item->path,
                strerror(-r));
    }

    bool attention = status != nullptr && strcmp(status, "NeedsAttention") == 0;
    item->passive = status != nullptr && strcmp(status, "Passive") == 0;
    item->item_is_menu = item_is_menu;
    if (menu != nullptr && (menu[0] == '\0' || strcmp(menu, "/") == 0)) {
        replace_str(&menu, nullptr);
    }
    if ((menu == nullptr) != (item->menu_path == nullptr) ||
        (menu != nullptr && strcmp(menu, item->menu_path) != 0)) {
        item->menu_signals = sd_bus_slot_unref(item->menu_signals);
        replace_str(&item->menu_path, menu);
    }

    // a themed name first (it follows the icon theme), the app's own pixels otherwise
    struct icon icon = {};
    const char *names[] = {attention ? attention_name : nullptr, icon_name};
    struct icon *pixmaps[] = {attention ? &attention_pixmap : nullptr, &pixmap};
    for (int i = 0; i < 2 && icon.pixels == nullptr; i++) {
        if (names[i] != nullptr && names[i][0] != '\0' &&
            icon_theme_load(&t->theme, names[i], theme_path, t->icon_size, &icon)) {
            break;
        }
        if (pixmaps[i] != nullptr && pixmaps[i]->pixels != nullptr) {
            icon = *pixmaps[i];
            *pixmaps[i] = (struct icon){};
        }
    }
    icon_free(&item->icon);
    item->icon = icon;
    item->ready = true;
    if (item->id == nullptr && id != nullptr && id[0] != '\0') {
        item->id = id;
        id = nullptr;
        item_place(item); // first time its Id is known: take its saved position
    }

    icon_free(&pixmap);
    icon_free(&attention_pixmap);
    free(status);
    free(icon_name);
    free(attention_name);
    free(theme_path);
    free(menu);
    free(id);
    t->listener->changed(t->data);
    return 0;
}

static int on_item_signal(sd_bus_message *m, void *userdata,
                          [[maybe_unused]] sd_bus_error *ret_error) {
    const char *member = sd_bus_message_get_member(m);
    if (member != nullptr && strncmp(member, "New", 3) == 0) { // NewIcon, NewStatus, NewMenu, ...
        item_fetch(userdata);
    }
    return 0;
}

static struct tray_item *item_find(struct tray *t, const char *owner, const char *path) {
    struct tray_item *item;
    wl_list_for_each(item, &t->items, link) {
        if (strcmp(item->owner, owner) == 0 && strcmp(item->path, path) == 0) {
            return item;
        }
    }
    return nullptr;
}

static struct tray_item *item_add(struct tray *t, const char *service, const char *owner,
                                  const char *path) {
    struct tray_item *item = item_find(t, owner, path);
    if (item != nullptr) {
        item_fetch(item); // re-registered: refresh
        return nullptr;
    }
    item = calloc(1, sizeof(*item));
    if (item == nullptr) {
        return nullptr;
    }
    item->tray = t;
    item->service = strdup(service);
    item->owner = strdup(owner);
    item->path = strdup(path);
    wl_list_insert(t->items.prev, &item->link);
    sd_bus_match_signal_async(t->bus, &item->item_signals, owner, path, ITEM_IFACE, nullptr,
                              on_item_signal, nullptr, item);
    item_fetch(item);
    return item;
}

/* Unlinks and frees item, telling no one. */
static void item_free(struct tray_item *item) {
    wl_list_remove(&item->link);
    sd_bus_slot_unref(item->props_call);
    sd_bus_slot_unref(item->item_signals);
    sd_bus_slot_unref(item->menu_call);
    sd_bus_slot_unref(item->menu_signals);
    icon_free(&item->icon);
    free(item->service);
    free(item->owner);
    free(item->path);
    free(item->id);
    free(item->menu_path);
    free(item);
}

static void item_remove(struct tray_item *item) {
    struct tray *t = item->tray;
    t->listener->item_removed(t->data, item);
    item_free(item);
    t->listener->changed(t->data);
}

/* An item as the watcher names it: "service/path". */
static void item_name(char out[512], const char *service, const char *path) {
    snprintf(out, 512, "%s%s", service, path);
}

/* "service/path" or "service" (default path) -> parts; *service_out is allocated. */
static void split_item_id(const char *id, char **service_out, const char **path_out) {
    const char *slash = strchr(id, '/');
    if (slash == nullptr) {
        *service_out = strdup(id);
        *path_out = ITEM_DEFAULT_PATH;
    } else {
        *service_out = strndup(id, (size_t)(slash - id));
        *path_out = slash;
    }
}

/* ---------- watcher (when palkki owns org.kde.StatusNotifierWatcher) ---------- */

static void emit_watcher_signal(struct tray *t, const char *member, const char *id) {
    if (id != nullptr) {
        sd_bus_emit_signal(t->bus, WATCHER_PATH, WATCHER_IFACE, member, "s", id);
    } else {
        sd_bus_emit_signal(t->bus, WATCHER_PATH, WATCHER_IFACE, member, "");
    }
}

static int method_register_item(sd_bus_message *m, void *userdata,
                                [[maybe_unused]] sd_bus_error *ret_error) {
    struct tray *t = userdata;
    const char *arg;
    int r = sd_bus_message_read(m, "s", &arg);
    if (r < 0) {
        return r;
    }
    const char *sender = sd_bus_message_get_sender(m);
    // Ayatana/libappindicator pass an object path, everyone else a bus name
    const char *service = arg[0] == '/' ? sender : arg;
    const char *path = arg[0] == '/' ? arg : ITEM_DEFAULT_PATH;
    if (item_add(t, service, sender, path) != nullptr) {
        char id[512];
        item_name(id, service, path);
        emit_watcher_signal(t, "StatusNotifierItemRegistered", id);
    }
    return sd_bus_reply_method_return(m, "");
}

static int method_register_host(sd_bus_message *m, void *userdata,
                                [[maybe_unused]] sd_bus_error *ret_error) {
    emit_watcher_signal(userdata, "StatusNotifierHostRegistered", nullptr);
    return sd_bus_reply_method_return(m, "");
}

static int prop_items([[maybe_unused]] sd_bus *bus, [[maybe_unused]] const char *path,
                      [[maybe_unused]] const char *interface, [[maybe_unused]] const char *property,
                      sd_bus_message *reply, void *userdata,
                      [[maybe_unused]] sd_bus_error *ret_error) {
    struct tray *t = userdata;
    int r = sd_bus_message_open_container(reply, 'a', "s");
    struct tray_item *item;
    wl_list_for_each(item, &t->items, link) {
        if (r < 0) {
            return r;
        }
        char id[512];
        item_name(id, item->service, item->path);
        r = sd_bus_message_append(reply, "s", id);
    }
    return r < 0 ? r : sd_bus_message_close_container(reply);
}

static int prop_host_registered([[maybe_unused]] sd_bus *bus, [[maybe_unused]] const char *path,
                                [[maybe_unused]] const char *interface,
                                [[maybe_unused]] const char *property, sd_bus_message *reply,
                                [[maybe_unused]] void *userdata,
                                [[maybe_unused]] sd_bus_error *ret_error) {
    return sd_bus_message_append(reply, "b", 1);
}

static int prop_protocol_version([[maybe_unused]] sd_bus *bus, [[maybe_unused]] const char *path,
                                 [[maybe_unused]] const char *interface,
                                 [[maybe_unused]] const char *property, sd_bus_message *reply,
                                 [[maybe_unused]] void *userdata,
                                 [[maybe_unused]] sd_bus_error *ret_error) {
    return sd_bus_message_append(reply, "i", 0);
}

static const sd_bus_vtable watcher_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", method_register_item,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RegisterStatusNotifierHost", "s", "", method_register_host,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", prop_items, 0,
                    SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", prop_host_registered, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ProtocolVersion", "i", prop_protocol_version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierHostRegistered", "", 0),
    SD_BUS_SIGNAL("StatusNotifierHostUnregistered", "", 0),
    SD_BUS_VTABLE_END,
};

/* An item's bus name went away (app quit, or released its well-known name): drop the item. */
static int on_name_owner_changed(sd_bus_message *m, void *userdata,
                                 [[maybe_unused]] sd_bus_error *ret_error) {
    struct tray *t = userdata;
    const char *name, *old_owner, *new_owner;
    if (sd_bus_message_read(m, "sss", &name, &old_owner, &new_owner) < 0 || new_owner[0] != '\0') {
        return 0;
    }
    struct tray_item *item, *tmp;
    wl_list_for_each_safe(item, tmp, &t->items, link) {
        if (strcmp(item->owner, name) == 0 || strcmp(item->service, name) == 0) {
            if (t->is_watcher) {
                char id[512];
                item_name(id, item->service, item->path);
                emit_watcher_signal(t, "StatusNotifierItemUnregistered", id);
            }
            item_remove(item);
        }
    }
    return 0;
}

/* ---------- host (another process is the watcher) ---------- */

static void host_add(struct tray *t, const char *id) {
    char *service;
    const char *path;
    split_item_id(id, &service, &path);
    char *owner = nullptr;
    if (service[0] == ':') {
        owner = strdup(service);
    } else {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        sd_bus_message *reply = nullptr;
        const char *unique;
        if (sd_bus_call_method(t->bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                               "org.freedesktop.DBus", "GetNameOwner", &err, &reply, "s",
                               service) >= 0 &&
            sd_bus_message_read(reply, "s", &unique) >= 0) {
            owner = strdup(unique);
        }
        sd_bus_message_unref(reply);
        sd_bus_error_free(&err);
    }
    if (owner != nullptr) {
        item_add(t, service, owner, path);
    }
    free(owner);
    free(service);
}

static int on_watcher_signal(sd_bus_message *m, void *userdata,
                             [[maybe_unused]] sd_bus_error *ret_error) {
    struct tray *t = userdata;
    const char *member = sd_bus_message_get_member(m);
    const char *id;
    if (t->is_watcher || member == nullptr || sd_bus_message_read(m, "s", &id) < 0) {
        return 0;
    }
    if (strcmp(member, "StatusNotifierItemRegistered") == 0) {
        host_add(t, id);
    } else if (strcmp(member, "StatusNotifierItemUnregistered") == 0) {
        char *service;
        const char *path;
        split_item_id(id, &service, &path);
        struct tray_item *item, *tmp;
        wl_list_for_each_safe(item, tmp, &t->items, link) {
            if ((strcmp(item->service, service) == 0 || strcmp(item->owner, service) == 0) &&
                strcmp(item->path, path) == 0) {
                item_remove(item);
            }
        }
        free(service);
    }
    return 0;
}

static void host_init(struct tray *t) {
    sd_bus_match_signal_async(t->bus, nullptr, nullptr, WATCHER_PATH, WATCHER_IFACE, nullptr,
                              on_watcher_signal, nullptr, t);
    sd_bus_error err = SD_BUS_ERROR_NULL;
    if (sd_bus_call_method(t->bus, WATCHER_NAME, WATCHER_PATH, WATCHER_IFACE,
                           "RegisterStatusNotifierHost", &err, nullptr, "s", t->host_name) < 0) {
        fprintf(stderr, "palkki: tray: RegisterStatusNotifierHost: %s\n", err.message);
    }
    sd_bus_error_free(&err);
    char **ids = nullptr;
    if (sd_bus_get_property_strv(t->bus, WATCHER_NAME, WATCHER_PATH, WATCHER_IFACE,
                                 "RegisteredStatusNotifierItems", &err, &ids) >= 0) {
        for (char **id = ids; id != nullptr && *id != nullptr; id++) { // nullptr when empty
            host_add(t, *id);
            free(*id);
        }
        free(ids);
    }
    sd_bus_error_free(&err);
}

/* ---------- public ---------- */

bool tray_init(struct tray *t, int32_t icon_size, const struct tray_listener *listener,
               void *data) {
    *t = (struct tray){.icon_size = icon_size, .listener = listener, .data = data};
    wl_list_init(&t->items);
    int r = sd_bus_open_user(&t->bus);
    if (r < 0) {
        fprintf(stderr, "palkki: tray: no session bus: %s\n", strerror(-r));
        return false;
    }
    icon_theme_init(&t->theme);
    order_load(t);

    sd_bus_add_object_vtable(t->bus, nullptr, WATCHER_PATH, WATCHER_IFACE, watcher_vtable, t);
    sd_bus_match_signal_async(t->bus, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                              "org.freedesktop.DBus", "NameOwnerChanged", on_name_owner_changed,
                              nullptr, t);

    snprintf(t->host_name, sizeof(t->host_name), "org.kde.StatusNotifierHost-%d", (int)getpid());
    sd_bus_request_name(t->bus, t->host_name, 0);
    r = sd_bus_request_name(t->bus, WATCHER_NAME, 0);
    if (r >= 0) {
        t->is_watcher = true;
        emit_watcher_signal(t, "StatusNotifierHostRegistered", nullptr);
    } else {
        host_init(t); // e.g. KDE or another bar is the watcher
    }
    return true;
}

void tray_finish(struct tray *t) {
    struct tray_item *item, *tmp;
    wl_list_for_each_safe(item, tmp, &t->items, link) { item_free(item); }
    icon_theme_finish(&t->theme);
    str_list_free(&t->order, &t->order_count);
    sd_bus_flush_close_unref(t->bus);
    *t = (struct tray){};
}

int tray_fd(struct tray *t) { return sd_bus_get_fd(t->bus); }

short tray_events(struct tray *t) {
    int e = sd_bus_get_events(t->bus);
    return e < 0 ? 0 : (short)e;
}

int tray_timeout_ms(struct tray *t) {
    uint64_t until;
    if (sd_bus_get_timeout(t->bus, &until) < 0 || until == UINT64_MAX) {
        return -1;
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint64_t now_us = (uint64_t)now.tv_sec * 1000000 + (uint64_t)now.tv_nsec / 1000;
    if (until <= now_us) {
        return 0;
    }
    uint64_t ms = (until - now_us + 999) / 1000;
    return ms > INT32_MAX ? INT32_MAX : (int)ms;
}

bool tray_dispatch(struct tray *t) {
    int r;
    while ((r = sd_bus_process(t->bus, nullptr)) > 0) {
    }
    if (r < 0) {
        fprintf(stderr, "palkki: tray: D-Bus connection lost: %s\n", strerror(-r));
        return false;
    }
    return true;
}

static void item_call(struct tray_item *item, const char *member) {
    sd_bus_call_method_async(item->tray->bus, nullptr, item->owner, item->path, ITEM_IFACE, member,
                             nullptr, nullptr, "ii", 0, 0);
}

void tray_item_activate(struct tray_item *item) { item_call(item, "Activate"); }
void tray_item_secondary_activate(struct tray_item *item) { item_call(item, "SecondaryActivate"); }
void tray_item_context_menu(struct tray_item *item) { item_call(item, "ContextMenu"); }

/* ---------- dbusmenu ---------- */

/* "_File" -> "File", "a__b" -> "a_b" */
static char *strip_mnemonic(const char *s) {
    char *out = malloc(strlen(s) + 1);
    if (out == nullptr) {
        return nullptr;
    }
    char *o = out;
    for (; *s != '\0'; s++) {
        if (*s == '_') {
            if (s[1] != '_') {
                continue;
            }
            s++;
        }
        *o++ = *s;
    }
    *o = '\0';
    return out;
}

static void node_free(struct tray_menu_node *n) {
    for (size_t i = 0; i < n->child_count; i++) {
        node_free(&n->children[i]);
    }
    free(n->children);
    free(n->label);
}

void tray_menu_free(struct tray_menu_node *root) {
    if (root != nullptr) {
        node_free(root);
        free(root);
    }
}

/* Reads one (ia{sv}av) layout node; the struct container is entered by the caller. */
static int parse_node(sd_bus_message *m, struct tray_menu_node *n) {
    *n = (struct tray_menu_node){.enabled = true, .visible = true};
    int r = sd_bus_message_read(m, "i", &n->id);
    if (r < 0 || (r = sd_bus_message_enter_container(m, 'a', "{sv}")) < 0) {
        return r;
    }
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key;
        if ((r = sd_bus_message_read(m, "s", &key)) < 0) {
            return r;
        }
        char *str = nullptr;
        if (strcmp(key, "label") == 0) {
            r = read_variant_str(m, &str);
            if (str != nullptr) {
                free(n->label);
                n->label = strip_mnemonic(str);
            }
        } else if (strcmp(key, "enabled") == 0) {
            r = read_variant_bool(m, &n->enabled);
        } else if (strcmp(key, "visible") == 0) {
            r = read_variant_bool(m, &n->visible);
        } else if (strcmp(key, "type") == 0) {
            r = read_variant_str(m, &str);
            n->separator = str != nullptr && strcmp(str, "separator") == 0;
        } else if (strcmp(key, "toggle-type") == 0) {
            r = read_variant_str(m, &str);
            n->toggle = str == nullptr                   ? TRAY_TOGGLE_NONE
                        : strcmp(str, "checkmark") == 0 ? TRAY_TOGGLE_CHECK
                        : strcmp(str, "radio") == 0     ? TRAY_TOGGLE_RADIO
                                                        : TRAY_TOGGLE_NONE;
        } else if (strcmp(key, "children-display") == 0) {
            r = read_variant_str(m, &str);
            n->submenu = str != nullptr && strcmp(str, "submenu") == 0;
        } else if (strcmp(key, "toggle-state") == 0) {
            int32_t state = 0;
            r = read_variant_int(m, &state);
            n->toggled = state == 1;
        } else {
            r = sd_bus_message_skip(m, "v");
        }
        free(str);
        if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0) {
            return r;
        }
    }
    if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0) {
        return r;
    }
    if (n->label == nullptr) {
        n->label = strdup("");
    }

    if ((r = sd_bus_message_enter_container(m, 'a', "v")) < 0) {
        return r;
    }
    while ((r = sd_bus_message_enter_container(m, 'v', "(ia{sv}av)")) > 0) {
        if ((r = sd_bus_message_enter_container(m, 'r', "ia{sv}av")) < 0) {
            return r;
        }
        struct tray_menu_node *children =
            realloc(n->children, (n->child_count + 1) * sizeof(*children));
        if (children == nullptr) {
            return -ENOMEM;
        }
        n->children = children;
        r = parse_node(m, &n->children[n->child_count]);
        n->child_count++; // counted even when partial, so node_free sees it
        if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0 ||
            (r = sd_bus_message_exit_container(m)) < 0) {
            return r;
        }
    }
    if (r < 0) {
        return r;
    }
    n->submenu = n->submenu || n->child_count > 0;
    return sd_bus_message_exit_container(m);
}

static int on_menu_layout(sd_bus_message *m, void *userdata,
                          [[maybe_unused]] sd_bus_error *ret_error) {
    struct tray_item *item = userdata;
    if (!item->menu_wanted) {
        return 0;
    }
    if (sd_bus_message_is_method_error(m, nullptr)) {
        const sd_bus_error *e = sd_bus_message_get_error(m);
        fprintf(stderr, "palkki: tray: menu of %s: %s\n", item->owner,
                e != nullptr && e->message != nullptr ? e->message : "error");
        return 0;
    }
    struct tray_menu_node *root = calloc(1, sizeof(*root));
    if (root == nullptr) {
        return 0;
    }
    uint32_t revision;
    int r = sd_bus_message_read(m, "u", &revision);
    if (r >= 0 && (r = sd_bus_message_enter_container(m, 'r', "ia{sv}av")) >= 0) {
        r = parse_node(m, root);
    }
    if (r < 0) {
        fprintf(stderr, "palkki: tray: bad menu layout from %s: %s\n", item->owner, strerror(-r));
        tray_menu_free(root);
        return 0;
    }
    item->tray->listener->menu(item->tray->data, item, root);
    return 0;
}

static void menu_fetch(struct tray_item *item) {
    sd_bus_slot_unref(item->menu_call);
    item->menu_call = nullptr;
    const char *props[] = {nullptr}; // all properties
    sd_bus_message *call = nullptr;
    int r = sd_bus_message_new_method_call(item->tray->bus, &call, item->owner, item->menu_path,
                                           MENU_IFACE, "GetLayout");
    if (r >= 0) {
        r = sd_bus_message_append(call, "ii", 0, -1);
    }
    if (r >= 0) {
        r = sd_bus_message_append_strv(call, (char **)props);
    }
    if (r >= 0) {
        r = sd_bus_call_async(item->tray->bus, &item->menu_call, call, on_menu_layout, item, 0);
    }
    sd_bus_message_unref(call);
    if (r < 0) {
        fprintf(stderr, "palkki: tray: GetLayout: %s\n", strerror(-r));
    }
}

static int on_menu_signal(sd_bus_message *m, void *userdata,
                          [[maybe_unused]] sd_bus_error *ret_error) {
    struct tray_item *item = userdata;
    const char *member = sd_bus_message_get_member(m);
    if (item->menu_wanted && member != nullptr &&
        (strcmp(member, "LayoutUpdated") == 0 || strcmp(member, "ItemsPropertiesUpdated") == 0)) {
        menu_fetch(item);
    }
    return 0;
}

void tray_item_open_menu(struct tray_item *item) {
    if (item->menu_path == nullptr) {
        return;
    }
    item->menu_wanted = true;
    if (item->menu_signals == nullptr) {
        sd_bus_match_signal_async(item->tray->bus, &item->menu_signals, item->owner,
                                  item->menu_path, MENU_IFACE, nullptr, on_menu_signal, nullptr,
                                  item);
    }
    tray_menu_about_to_show(item, 0);
    menu_fetch(item);
}

void tray_item_close_menu(struct tray_item *item) {
    // a reply still on its way is dropped by on_menu_layout; the slot is not unref'd here
    // because this can run inside that very callback
    item->menu_wanted = false;
}

void tray_menu_about_to_show(struct tray_item *item, int32_t id) {
    if (item->menu_path != nullptr) {
        sd_bus_call_method_async(item->tray->bus, nullptr, item->owner, item->menu_path,
                                 MENU_IFACE, "AboutToShow", nullptr, nullptr, "i", id);
    }
}

void tray_menu_clicked(struct tray_item *item, int32_t id) {
    if (item->menu_path != nullptr) {
        sd_bus_call_method_async(item->tray->bus, nullptr, item->owner, item->menu_path,
                                 MENU_IFACE, "Event", nullptr, nullptr, "isvu", id, "clicked", "i",
                                 0, (uint32_t)time(nullptr));
    }
}
