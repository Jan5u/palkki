#define _GNU_SOURCE
#include "wifi.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "util.h"

constexpr char NM_NAME[] = "org.freedesktop.NetworkManager";
constexpr char NM_PATH[] = "/org/freedesktop/NetworkManager";
constexpr char NM_IFACE[] = "org.freedesktop.NetworkManager";
constexpr char DEVICE_IFACE[] = "org.freedesktop.NetworkManager.Device";
constexpr char WIRELESS_IFACE[] = "org.freedesktop.NetworkManager.Device.Wireless";
constexpr char AP_IFACE[] = "org.freedesktop.NetworkManager.AccessPoint";
constexpr char SETTINGS_PATH[] = "/org/freedesktop/NetworkManager/Settings";
constexpr char SETTINGS_IFACE[] = "org.freedesktop.NetworkManager.Settings";
constexpr char CONNECTION_IFACE[] = "org.freedesktop.NetworkManager.Settings.Connection";
constexpr char ACTIVE_IFACE[] = "org.freedesktop.NetworkManager.Connection.Active";
constexpr char AGENT_MANAGER_PATH[] = "/org/freedesktop/NetworkManager/AgentManager";
constexpr char AGENT_MANAGER_IFACE[] = "org.freedesktop.NetworkManager.AgentManager";
constexpr char AGENT_PATH[] = "/org/freedesktop/NetworkManager/SecretAgent";
constexpr char AGENT_IFACE[] = "org.freedesktop.NetworkManager.SecretAgent";
constexpr char AGENT_ID[] = "palkki";
constexpr char ERR_USER_CANCELED[] = "org.freedesktop.NetworkManager.SecretAgent.UserCanceled";
constexpr char ERR_AGENT_CANCELED[] = "org.freedesktop.NetworkManager.SecretAgent.AgentCanceled";
constexpr char ERR_NO_SECRETS[] = "org.freedesktop.NetworkManager.SecretAgent.NoSecrets";
constexpr char WIRELESS_SECURITY[] = "802-11-wireless-security";

constexpr uint32_t NM_DEVICE_TYPE_WIFI = 2;
// NMDeviceState
constexpr uint32_t STATE_UNAVAILABLE = 20;
constexpr uint32_t STATE_DISCONNECTED = 30;
constexpr uint32_t STATE_PREPARE = 40;
constexpr uint32_t STATE_ACTIVATED = 100;
constexpr uint32_t STATE_FAILED = 120;
// NM80211ApFlags / NM80211ApSecurityFlags
constexpr uint32_t AP_FLAGS_PRIVACY = 0x1;
constexpr uint32_t AP_SEC_KEY_MGMT_802_1X = 0x200;
// NMSecretAgentGetSecretsFlags
constexpr uint32_t SECRETS_ALLOW_INTERACTION = 0x1;
constexpr uint32_t SECRETS_REQUEST_NEW = 0x2;

constexpr uint64_t CALL_TIMEOUT_US = 2 * 1000 * 1000; // NM answers reads in milliseconds

struct wifi_ap {
    char *path;
    char *ssid; // nullptr: hidden
    uint8_t strength;
    uint32_t flags, wpa_flags, rsn_flags;
};

struct wifi_saved {
    char *path;
    char *ssid;
};

/* ---------- helpers ---------- */

/* An SSID's bytes as text: invalid UTF-8 and control bytes become '?'. nullptr if empty. */
static char *ssid_text(const uint8_t *bytes, size_t n) {
    if (n == 0) {
        return nullptr;
    }
    char *out = malloc(n + 1);
    if (out == nullptr) {
        return nullptr;
    }
    size_t i = 0;
    while (i < n) {
        uint8_t c = bytes[i];
        size_t len = c < 0x80             ? 1
                     : (c & 0xe0) == 0xc0 ? 2
                     : (c & 0xf0) == 0xe0 ? 3
                     : (c & 0xf8) == 0xf0 ? 4
                                          : 0;
        bool ok = len > 0 && i + len <= n && (len > 1 || c >= 0x20);
        for (size_t k = 1; ok && k < len; k++) {
            ok = (bytes[i + k] & 0xc0) == 0x80;
        }
        if (!ok) {
            out[i++] = '?';
            continue;
        }
        memcpy(out + i, bytes + i, len);
        i += len;
    }
    out[n] = '\0';
    return out;
}

/* Reads a variant holding "ay" as an SSID into *out (replacing it). */
static int read_ssid_variant(sd_bus_message *m, char **out) {
    int r = sd_bus_message_enter_container(m, 'v', "ay");
    if (r <= 0) {
        return r < 0 ? r : sd_bus_message_skip(m, "v");
    }
    const void *bytes;
    size_t n;
    r = sd_bus_message_read_array(m, 'y', &bytes, &n);
    if (r < 0) {
        return r;
    }
    free(*out);
    *out = ssid_text(bytes, n);
    return sd_bus_message_exit_container(m);
}

/* Reads a variant of the given basic type into out, or skips it if it holds another. */
static int read_variant_basic(sd_bus_message *m, char type, void *out) {
    char t;
    const char *contents;
    int r = sd_bus_message_peek_type(m, &t, &contents);
    if (r < 0) {
        return r;
    }
    if (contents == nullptr || contents[0] != type || contents[1] != '\0') {
        return sd_bus_message_skip(m, "v");
    }
    return sd_bus_message_read(m, "v", contents, out);
}

static int read_variant_path(sd_bus_message *m, char **out) {
    const char *s = nullptr;
    int r = read_variant_basic(m, 'o', &s);
    if (r >= 0 && s != nullptr) {
        replace_str(out, strcmp(s, "/") == 0 ? nullptr : s);
    }
    return r;
}

/*
 * Walks an a{sv} at the read position: prop(ctx, name, m) reads the variant (or returns 0 for
 * the caller to skip it).
 */
static int read_props(sd_bus_message *m,
                      int (*prop)(void *ctx, const char *name, sd_bus_message *m), void *ctx) {
    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r <= 0) {
        return r;
    }
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *name;
        r = sd_bus_message_read(m, "s", &name);
        if (r < 0) {
            return r;
        }
        r = prop(ctx, name, m);
        if (r == 0) {
            r = sd_bus_message_skip(m, "v");
        }
        if (r < 0) {
            return r;
        }
        r = sd_bus_message_exit_container(m);
        if (r < 0) {
            return r;
        }
    }
    if (r < 0) {
        return r;
    }
    return sd_bus_message_exit_container(m);
}

/* org.freedesktop.DBus.Properties.GetAll, synchronously; nullptr on failure. */
static sd_bus_message *get_all(struct wifi *w, const char *path, const char *iface) {
    sd_bus_message *reply = nullptr;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(w->bus, NM_NAME, path, "org.freedesktop.DBus.Properties", "GetAll",
                               &err, &reply, "s", iface);
    sd_bus_error_free(&err);
    return r < 0 ? nullptr : reply;
}

static void notify_changed(struct wifi *w) {
    if (w->listener->changed != nullptr) {
        w->listener->changed(w->data);
    }
}

/* ---------- the network list ---------- */

static int compare_networks(const void *a, const void *b) {
    const struct wifi_network *x = a, *y = b;
    if (x->active != y->active) {
        return x->active ? -1 : 1;
    }
    if (x->saved != y->saved) {
        return x->saved ? -1 : 1;
    }
    if (x->strength != y->strength) {
        return x->strength > y->strength ? -1 : 1;
    }
    return strcoll(x->ssid, y->ssid);
}

static bool ssid_saved(const struct wifi *w, const char *ssid) {
    for (size_t i = 0; i < w->saved_count; i++) {
        if (w->saved[i].ssid != nullptr && strcmp(w->saved[i].ssid, ssid) == 0) {
            return true;
        }
    }
    return false;
}

static const struct wifi_ap *ap_find(const struct wifi *w, const char *path) {
    for (size_t i = 0; path != nullptr && i < w->ap_count; i++) {
        if (strcmp(w->aps[i].path, path) == 0) {
            return &w->aps[i];
        }
    }
    return nullptr;
}

static void networks_free(struct wifi *w) {
    for (size_t i = 0; i < w->network_count; i++) {
        free(w->networks[i].ssid);
        free(w->networks[i].ap_path);
    }
    free(w->networks);
    w->networks = nullptr;
    w->network_count = 0;
}

/* The device's SSID right now: of its active access point, else the one being joined. */
static const char *active_ssid(const struct wifi *w) {
    const struct wifi_ap *ap = ap_find(w, w->active_ap);
    if (ap != nullptr && ap->ssid != nullptr) {
        return ap->ssid;
    }
    return w->pending_ssid;
}

static void order_clear(struct wifi *w) {
    for (size_t i = 0; i < w->order_count; i++) {
        free(w->order[i]);
    }
    free(w->order);
    w->order = nullptr;
    w->order_count = 0;
}

/*
 * While the order is held: the networks listed before stay where they were (a placeholder for
 * those gone out of range), and new ones follow, sorted among themselves, and join the order.
 */
static void networks_keep_order(struct wifi *w) {
    size_t total = w->order_count + w->network_count;
    struct wifi_network *out = total > 0 ? calloc(total, sizeof(*out)) : nullptr;
    char **order = total > 0 ? calloc(total, sizeof(*order)) : nullptr;
    if (total == 0 || out == nullptr || order == nullptr) {
        free(out);
        free(order);
        return; // out of memory: the sorted list it is
    }
    bool *placed = calloc(w->network_count + 1, sizeof(*placed));
    if (placed == nullptr) {
        free(out);
        free(order);
        return;
    }
    size_t n = 0;
    for (size_t i = 0; i < w->order_count; i++) {
        size_t k = 0;
        while (k < w->network_count && strcmp(w->networks[k].ssid, w->order[i]) != 0) {
            k++;
        }
        if (k < w->network_count) {
            out[n] = w->networks[k];
            placed[k] = true;
        } else {
            out[n] = (struct wifi_network){.ssid = strdup(w->order[i]), .gone = true};
            out[n].saved = out[n].ssid != nullptr && ssid_saved(w, out[n].ssid);
            if (out[n].ssid == nullptr) {
                continue;
            }
        }
        order[n] = w->order[i]; // moved
        n++;
    }
    for (size_t k = 0; k < w->network_count; k++) { // still sorted: new ones in sorted order
        if (!placed[k]) {
            out[n] = w->networks[k];
            order[n] = strdup(w->networks[k].ssid);
            n++;
        }
    }
    free(placed);
    for (size_t i = 0; i < w->order_count; i++) {
        bool moved = false;
        for (size_t k = 0; k < n && !moved; k++) {
            moved = order[k] == w->order[i];
        }
        if (!moved) {
            free(w->order[i]); // its placeholder's strdup failed
        }
    }
    free(w->order);
    free(w->networks);
    w->order = order;
    w->order_count = n;
    w->networks = out;
    w->network_count = n;
}

/* Rebuilds w->networks from the access points, one per SSID, and tells the listener. */
static void networks_update(struct wifi *w) {
    networks_free(w);
    if (w->ap_count > 0) {
        w->networks = calloc(w->ap_count, sizeof(*w->networks));
    }
    const char *active = wifi_state(w) >= WIFI_CONNECTING ? active_ssid(w) : nullptr;
    for (size_t i = 0; w->networks != nullptr && i < w->ap_count; i++) {
        const struct wifi_ap *ap = &w->aps[i];
        if (ap->ssid == nullptr) {
            continue;
        }
        struct wifi_network *n = nullptr;
        for (size_t k = 0; k < w->network_count; k++) {
            if (strcmp(w->networks[k].ssid, ap->ssid) == 0) {
                n = &w->networks[k];
                break;
            }
        }
        if (n != nullptr && n->strength >= ap->strength) {
            continue;
        }
        if (n == nullptr) {
            n = &w->networks[w->network_count];
            n->ssid = strdup(ap->ssid);
            if (n->ssid == nullptr) {
                continue;
            }
            w->network_count++;
        }
        replace_str(&n->ap_path, ap->path);
        n->strength = ap->strength;
        uint32_t sec = ap->wpa_flags | ap->rsn_flags;
        n->secured = (ap->flags & AP_FLAGS_PRIVACY) != 0 || sec != 0;
        n->enterprise = (sec & AP_SEC_KEY_MGMT_802_1X) != 0;
        n->saved = ssid_saved(w, n->ssid);
        n->active = active != nullptr && strcmp(active, n->ssid) == 0;
    }
    qsort(w->networks, w->network_count, sizeof(*w->networks), compare_networks);
    if (w->order_held) {
        networks_keep_order(w);
    }
    notify_changed(w);
}

void wifi_hold_order(struct wifi *w, bool hold) {
    if (w->order_held == hold) {
        return;
    }
    w->order_held = hold;
    order_clear(w);
    if (hold) {
        // the list as it is now is what the user sees first
        w->order = calloc(w->network_count > 0 ? w->network_count : 1, sizeof(*w->order));
        for (size_t i = 0; w->order != nullptr && i < w->network_count; i++) {
            if (!w->networks[i].gone && (w->order[w->order_count] = strdup(w->networks[i].ssid))) {
                w->order_count++;
            }
        }
    } else {
        networks_update(w); // sorted again; drops the placeholders
    }
}

/* ---------- access points ---------- */

static int ap_prop(void *ctx, const char *name, sd_bus_message *m) {
    struct wifi_ap *ap = ctx;
    if (strcmp(name, "Ssid") == 0) {
        return read_ssid_variant(m, &ap->ssid);
    }
    if (strcmp(name, "Strength") == 0) {
        return read_variant_basic(m, 'y', &ap->strength);
    }
    if (strcmp(name, "Flags") == 0) {
        return read_variant_basic(m, 'u', &ap->flags);
    }
    if (strcmp(name, "WpaFlags") == 0) {
        return read_variant_basic(m, 'u', &ap->wpa_flags);
    }
    if (strcmp(name, "RsnFlags") == 0) {
        return read_variant_basic(m, 'u', &ap->rsn_flags);
    }
    return 0;
}

static void ap_free(struct wifi_ap *ap) {
    free(ap->path);
    free(ap->ssid);
}

/* Fetches the access point at path and adds it (or refreshes it). */
static void ap_add(struct wifi *w, const char *path) {
    struct wifi_ap *ap = (struct wifi_ap *)ap_find(w, path);
    if (ap == nullptr) {
        struct wifi_ap *aps = realloc(w->aps, (w->ap_count + 1) * sizeof(*aps));
        if (aps == nullptr) {
            return;
        }
        w->aps = aps;
        ap = &aps[w->ap_count];
        *ap = (struct wifi_ap){.path = strdup(path)};
        if (ap->path == nullptr) {
            return;
        }
        w->ap_count++;
    }
    sd_bus_message *reply = get_all(w, path, AP_IFACE);
    if (reply != nullptr) {
        read_props(reply, ap_prop, ap);
        sd_bus_message_unref(reply);
    }
}

static void ap_remove(struct wifi *w, const char *path) {
    struct wifi_ap *ap = (struct wifi_ap *)ap_find(w, path);
    if (ap == nullptr) {
        return;
    }
    ap_free(ap);
    *ap = w->aps[--w->ap_count];
}

static void aps_clear(struct wifi *w) {
    for (size_t i = 0; i < w->ap_count; i++) {
        ap_free(&w->aps[i]);
    }
    free(w->aps);
    w->aps = nullptr;
    w->ap_count = 0;
}

/* ---------- saved connections ---------- */

/* GetSettings' a{sa{sv}}: the SSID of a wifi profile, else nullptr. */
static char *settings_ssid(sd_bus_message *m) {
    char *ssid = nullptr;
    bool wifi = false;
    if (sd_bus_message_enter_container(m, 'a', "{sa{sv}}") <= 0) {
        return nullptr;
    }
    while (sd_bus_message_enter_container(m, 'e', "sa{sv}") > 0) {
        const char *setting;
        if (sd_bus_message_read(m, "s", &setting) < 0) {
            break;
        }
        bool wanted = strcmp(setting, "802-11-wireless") == 0;
        bool conn = strcmp(setting, "connection") == 0;
        if ((!wanted && !conn) || sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) {
            sd_bus_message_skip(m, "a{sv}");
            sd_bus_message_exit_container(m);
            continue;
        }
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *key;
            sd_bus_message_read(m, "s", &key);
            if (wanted && strcmp(key, "ssid") == 0) {
                read_ssid_variant(m, &ssid);
            } else if (conn && strcmp(key, "type") == 0) {
                const char *type = nullptr;
                read_variant_basic(m, 's', &type);
                wifi = type != nullptr && strcmp(type, "802-11-wireless") == 0;
            } else {
                sd_bus_message_skip(m, "v");
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
        sd_bus_message_exit_container(m);
    }
    if (!wifi) {
        free(ssid);
        return nullptr;
    }
    return ssid;
}

static void saved_remove(struct wifi *w, const char *path) {
    for (size_t i = 0; i < w->saved_count; i++) {
        if (strcmp(w->saved[i].path, path) == 0) {
            free(w->saved[i].path);
            free(w->saved[i].ssid);
            w->saved[i] = w->saved[--w->saved_count];
            return;
        }
    }
}

/* Reads the profile at path: kept if it is a wifi one, else dropped. */
static void saved_add(struct wifi *w, const char *path) {
    saved_remove(w, path);
    sd_bus_message *reply = nullptr;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(w->bus, NM_NAME, path, CONNECTION_IFACE, "GetSettings", &err, &reply,
                               "");
    sd_bus_error_free(&err);
    if (r < 0) {
        return;
    }
    char *ssid = settings_ssid(reply);
    sd_bus_message_unref(reply);
    if (ssid == nullptr) {
        return;
    }
    struct wifi_saved *saved = realloc(w->saved, (w->saved_count + 1) * sizeof(*saved));
    char *p = strdup(path);
    if (saved == nullptr || p == nullptr) {
        free(ssid);
        free(p);
        if (saved != nullptr) {
            w->saved = saved;
        }
        return;
    }
    w->saved = saved;
    saved[w->saved_count++] = (struct wifi_saved){.path = p, .ssid = ssid};
}

static void saved_clear(struct wifi *w) {
    for (size_t i = 0; i < w->saved_count; i++) {
        free(w->saved[i].path);
        free(w->saved[i].ssid);
    }
    free(w->saved);
    w->saved = nullptr;
    w->saved_count = 0;
}

static void saved_load(struct wifi *w) {
    saved_clear(w);
    sd_bus_message *reply = nullptr;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(w->bus, NM_NAME, SETTINGS_PATH, SETTINGS_IFACE, "ListConnections",
                               &err, &reply, "");
    sd_bus_error_free(&err);
    if (r < 0) {
        return;
    }
    char **paths = nullptr;
    if (sd_bus_message_read_strv(reply, &paths) >= 0 && paths != nullptr) {
        for (char **p = paths; *p != nullptr; p++) {
            saved_add(w, *p);
            free(*p);
        }
        free(paths);
    }
    sd_bus_message_unref(reply);
}

/* ---------- NetworkManager and the device ---------- */

static int nm_prop(void *ctx, const char *name, sd_bus_message *m) {
    struct wifi *w = ctx;
    if (strcmp(name, "WirelessEnabled") == 0) {
        int on = w->enabled;
        int r = read_variant_basic(m, 'b', &on);
        w->enabled = on != 0;
        return r;
    }
    return 0;
}

/* An object path property, synchronously; nullptr on failure or for "/". */
static char *get_path_property(struct wifi *w, const char *path, const char *iface,
                               const char *name) {
    sd_bus_message *reply = nullptr;
    const char *value = nullptr;
    char *out = nullptr;
    if (sd_bus_get_property(w->bus, NM_NAME, path, iface, name, nullptr, &reply, "o") >= 0 &&
        sd_bus_message_read(reply, "o", &value) >= 0 && strcmp(value, "/") != 0) {
        out = strdup(value);
    }
    sd_bus_message_unref(reply);
    return out;
}

/* The profile the device is connected with now (its active connection's), or nullptr. */
static char *device_profile(struct wifi *w) {
    char *active = get_path_property(w, w->device, DEVICE_IFACE, "ActiveConnection");
    char *profile =
        active != nullptr ? get_path_property(w, active, ACTIVE_IFACE, "Connection") : nullptr;
    free(active);
    return profile;
}

/* Deletes the profile wifi_connect made, which never got connected. */
static void added_conn_drop(struct wifi *w) {
    sd_bus_call_method_async(w->bus, nullptr, NM_NAME, w->added_conn, CONNECTION_IFACE, "Delete",
                             nullptr, nullptr, "");
    free(w->added_conn);
    w->added_conn = nullptr;
}

static int device_prop(void *ctx, const char *name, sd_bus_message *m) {
    struct wifi *w = ctx;
    if (strcmp(name, "State") == 0) {
        uint32_t old = w->device_state;
        int r = read_variant_basic(m, 'u', &w->device_state);
        if (w->device_state != old) {
            // the join ended, one way or another. Not at a disconnect coming from DEACTIVATING:
            // that is the old network going, before the new one starts.
            bool aborted = w->device_state == STATE_DISCONNECTED && old >= STATE_PREPARE &&
                           old < STATE_ACTIVATED;
            if (w->added_conn != nullptr && w->device_state == STATE_ACTIVATED) {
                // Connected, but maybe with another profile: picking another network (or nmcli
                // doing so) while the new one waits for its password abandons it on the way
                // through DEACTIVATING, and only this tells the two apart.
                // Unknown (NM didn't say) counts as joined: keeping a profile too many is better
                // than a later failure deleting one that works.
                char *profile = device_profile(w);
                if (profile != nullptr && strcmp(profile, w->added_conn) != 0) {
                    added_conn_drop(w);
                } else {
                    free(w->added_conn); // joined: the new profile stays
                    w->added_conn = nullptr;
                }
                free(profile);
            } else if (w->added_conn != nullptr && (w->device_state == STATE_FAILED || aborted)) {
                // never connected (no password given, the wrong one, or left waiting for one):
                // don't keep it
                added_conn_drop(w);
            }
            if (w->device_state == STATE_ACTIVATED || w->device_state == STATE_FAILED ||
                w->device_state < STATE_DISCONNECTED || aborted) {
                free(w->pending_ssid);
                w->pending_ssid = nullptr;
            }
        }
        return r;
    }
    if (strcmp(name, "ActiveAccessPoint") == 0) {
        return read_variant_path(m, &w->active_ap);
    }
    if (strcmp(name, "LastScan") == 0) {
        int64_t old = w->last_scan;
        int r = read_variant_basic(m, 'x', &w->last_scan);
        if (w->last_scan != old) {
            w->scanning = false;
        }
        return r;
    }
    return 0;
}

static void read_device(struct wifi *w) {
    const char *ifaces[] = {DEVICE_IFACE, WIRELESS_IFACE};
    for (size_t i = 0; i < 2; i++) {
        sd_bus_message *reply = get_all(w, w->device, ifaces[i]);
        if (reply != nullptr) {
            read_props(reply, device_prop, w);
            sd_bus_message_unref(reply);
        }
    }
}

/* The first wifi device NM has, or nullptr. */
static char *find_device(struct wifi *w) {
    sd_bus_message *reply = nullptr;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(w->bus, NM_NAME, NM_PATH, NM_IFACE, "GetDevices", &err, &reply, "");
    sd_bus_error_free(&err);
    if (r < 0) {
        return nullptr;
    }
    char **paths = nullptr;
    char *found = nullptr;
    if (sd_bus_message_read_strv(reply, &paths) >= 0 && paths != nullptr) {
        for (char **p = paths; *p != nullptr; p++) {
            uint32_t type = 0;
            sd_bus_error e = SD_BUS_ERROR_NULL;
            if (found == nullptr &&
                sd_bus_get_property_trivial(w->bus, NM_NAME, *p, DEVICE_IFACE, "DeviceType", &e,
                                            'u', &type) >= 0 &&
                type == NM_DEVICE_TYPE_WIFI) {
                found = *p;
            } else {
                free(*p);
            }
            sd_bus_error_free(&e);
        }
        free(paths);
    }
    sd_bus_message_unref(reply);
    return found;
}

static void load_aps(struct wifi *w) {
    aps_clear(w);
    sd_bus_message *reply = nullptr;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(w->bus, NM_NAME, w->device, WIRELESS_IFACE, "GetAllAccessPoints",
                               &err, &reply, "");
    sd_bus_error_free(&err);
    if (r < 0) {
        return;
    }
    char **paths = nullptr;
    if (sd_bus_message_read_strv(reply, &paths) >= 0 && paths != nullptr) {
        for (char **p = paths; *p != nullptr; p++) {
            ap_add(w, *p);
            free(*p);
        }
        free(paths);
    }
    sd_bus_message_unref(reply);
}

static void request_clear(struct wifi_request *rq) {
    sd_bus_message_unref(rq->call);
    free(rq->conn_path);
    free(rq->setting);
    free(rq->key);
    free(rq->ssid);
    *rq = (struct wifi_request){};
}

/* Answers the pending GetSecrets with error name, and forgets it. */
static void request_fail(struct wifi *w, const char *name, const char *message) {
    if (w->request.call == nullptr) {
        return;
    }
    sd_bus_reply_method_errorf(w->request.call, name, "%s", message);
    request_clear(&w->request);
    if (w->listener->request != nullptr) {
        w->listener->request(w->data);
    }
}

static void forget_nm(struct wifi *w) {
    request_fail(w, ERR_AGENT_CANCELED, "NetworkManager went away");
    w->nm_running = false;
    w->agent_registered = false;
    free(w->nm_owner);
    w->nm_owner = nullptr;
    free(w->device);
    w->device = nullptr;
    free(w->active_ap);
    w->active_ap = nullptr;
    free(w->pending_ssid);
    w->pending_ssid = nullptr;
    free(w->added_conn);
    w->added_conn = nullptr;
    w->device_state = 0;
    w->scanning = false;
    aps_clear(w);
    saved_clear(w);
}

/* Reads everything from a (re)started NM, and registers palkki as its secret agent. */
static void load_nm(struct wifi *w) {
    forget_nm(w);
    sd_bus_message *reply = get_all(w, NM_PATH, NM_IFACE);
    if (reply == nullptr) {
        networks_update(w);
        return;
    }
    w->nm_running = true;
    read_props(reply, nm_prop, w);
    sd_bus_message_unref(reply);
    const char *owner = nullptr;
    sd_bus_message *owner_reply = nullptr;
    if (sd_bus_call_method(w->bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                           "org.freedesktop.DBus", "GetNameOwner", nullptr, &owner_reply, "s",
                           NM_NAME) >= 0 &&
        sd_bus_message_read(owner_reply, "s", &owner) >= 0) {
        replace_str(&w->nm_owner, owner);
    }
    sd_bus_message_unref(owner_reply);
    w->device = find_device(w);
    if (w->device != nullptr) {
        read_device(w);
        load_aps(w);
    }
    saved_load(w);
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(w->bus, NM_NAME, AGENT_MANAGER_PATH, AGENT_MANAGER_IFACE, "Register",
                               &err, nullptr, "s", AGENT_ID);
    if (r < 0) {
        fprintf(stderr, "palkki: wifi: can't register as NetworkManager's secret agent: %s\n",
                err.message != nullptr ? err.message : strerror(-r));
    }
    w->agent_registered = r >= 0;
    sd_bus_error_free(&err);
    networks_update(w);
}

/* ---------- signals ---------- */

static int on_properties_changed(sd_bus_message *m, void *userdata,
                                 [[maybe_unused]] sd_bus_error *ret_error) {
    struct wifi *w = userdata;
    const char *path = sd_bus_message_get_path(m);
    const char *iface;
    if (path == nullptr || sd_bus_message_read(m, "s", &iface) < 0) {
        return 0;
    }
    if (strcmp(path, NM_PATH) == 0 && strcmp(iface, NM_IFACE) == 0) {
        read_props(m, nm_prop, w);
    } else if (w->device != nullptr && strcmp(path, w->device) == 0 &&
               (strcmp(iface, DEVICE_IFACE) == 0 || strcmp(iface, WIRELESS_IFACE) == 0)) {
        read_props(m, device_prop, w);
    } else if (strcmp(iface, AP_IFACE) == 0) {
        struct wifi_ap *ap = (struct wifi_ap *)ap_find(w, path);
        if (ap == nullptr) {
            return 0;
        }
        read_props(m, ap_prop, ap);
    } else {
        return 0;
    }
    networks_update(w);
    return 0;
}

static int on_ap_added(sd_bus_message *m, void *userdata, [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    const char *path = sd_bus_message_get_path(m);
    const char *ap;
    if (w->device == nullptr || path == nullptr || strcmp(path, w->device) != 0 ||
        sd_bus_message_read(m, "o", &ap) < 0) {
        return 0;
    }
    ap_add(w, ap);
    networks_update(w);
    return 0;
}

static int on_ap_removed(sd_bus_message *m, void *userdata, [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    const char *path = sd_bus_message_get_path(m);
    const char *ap;
    if (w->device == nullptr || path == nullptr || strcmp(path, w->device) != 0 ||
        sd_bus_message_read(m, "o", &ap) < 0) {
        return 0;
    }
    ap_remove(w, ap);
    networks_update(w);
    return 0;
}

static int on_connection_new(sd_bus_message *m, void *userdata, [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    const char *path;
    if (sd_bus_message_read(m, "o", &path) >= 0) {
        saved_add(w, path);
        networks_update(w);
    }
    return 0;
}

static int on_connection_removed(sd_bus_message *m, void *userdata,
                                 [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    const char *path;
    if (sd_bus_message_read(m, "o", &path) >= 0) {
        saved_remove(w, path);
        networks_update(w);
    }
    return 0;
}

static int on_connection_updated(sd_bus_message *m, void *userdata,
                                 [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    const char *path = sd_bus_message_get_path(m);
    if (path != nullptr) {
        saved_add(w, path); // its SSID may have changed
        networks_update(w);
    }
    return 0;
}

static int on_name_owner_changed(sd_bus_message *m, void *userdata,
                                 [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    const char *name, *old_owner, *new_owner;
    if (sd_bus_message_read(m, "sss", &name, &old_owner, &new_owner) < 0 ||
        strcmp(name, NM_NAME) != 0) {
        return 0;
    }
    if (new_owner[0] != '\0') {
        load_nm(w); // NM (re)started: a new NM knows no agents
    } else {
        forget_nm(w);
        networks_update(w);
    }
    return 0;
}

/* ---------- secret agent ---------- */

/*
 * NM's D-Bus policy lets anyone on the system bus call a SecretAgent: without this check any
 * local program could make palkki ask for a password and get the answer.
 */
static bool from_nm(const struct wifi *w, sd_bus_message *m) {
    const char *sender = sd_bus_message_get_sender(m);
    return sender != nullptr && w->nm_owner != nullptr && strcmp(sender, w->nm_owner) == 0;
}

static int reply_denied(sd_bus_message *m) {
    return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_ACCESS_DENIED,
                                      "only NetworkManager may ask palkki for secrets");
}

/*
 * The parts of GetSecrets' connection (a{sa{sv}}) the prompt needs: the SSID, and the key
 * management, which says which secret to give.
 */
static void read_request_connection(sd_bus_message *m, char **ssid, char **key_mgmt) {
    if (sd_bus_message_enter_container(m, 'a', "{sa{sv}}") <= 0) {
        return;
    }
    while (sd_bus_message_enter_container(m, 'e', "sa{sv}") > 0) {
        const char *setting;
        sd_bus_message_read(m, "s", &setting);
        bool wireless = strcmp(setting, "802-11-wireless") == 0;
        bool security = strcmp(setting, WIRELESS_SECURITY) == 0;
        if ((!wireless && !security) || sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) {
            sd_bus_message_skip(m, "a{sv}");
            sd_bus_message_exit_container(m);
            continue;
        }
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *key;
            sd_bus_message_read(m, "s", &key);
            if (wireless && strcmp(key, "ssid") == 0) {
                read_ssid_variant(m, ssid);
            } else if (security && strcmp(key, "key-mgmt") == 0) {
                const char *v = nullptr;
                read_variant_basic(m, 's', &v);
                replace_str(key_mgmt, v);
            } else {
                sd_bus_message_skip(m, "v");
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
}

/*
 * GetSecrets(a{sa{sv}} connection, o path, s setting, as hints, u flags) -> a{sa{sv}}. Not
 * answered here: the call is kept until the user types the password or cancels.
 */
static int agent_get_secrets(sd_bus_message *m, void *userdata,
                             [[maybe_unused]] sd_bus_error *ret_error) {
    struct wifi *w = userdata;
    if (!from_nm(w, m)) {
        return reply_denied(m);
    }
    char *ssid = nullptr, *key_mgmt = nullptr;
    read_request_connection(m, &ssid, &key_mgmt);
    const char *conn_path, *setting;
    uint32_t flags = 0;
    int r = sd_bus_message_read(m, "os", &conn_path, &setting);
    if (r >= 0) {
        r = sd_bus_message_skip(m, "as");
    }
    if (r >= 0) {
        r = sd_bus_message_read(m, "u", &flags);
    }
    // only a Wi-Fi password, and only when NM lets the user be asked
    const char *key = nullptr;
    if (r >= 0 && strcmp(setting, WIRELESS_SECURITY) == 0 && ssid != nullptr &&
        (flags & SECRETS_ALLOW_INTERACTION) != 0) {
        if (key_mgmt == nullptr || strcmp(key_mgmt, "wpa-psk") == 0 ||
            strcmp(key_mgmt, "sae") == 0) {
            key = "psk";
        } else if (strcmp(key_mgmt, "none") == 0) {
            key = "wep-key0";
        }
    }
    free(key_mgmt);
    if (key == nullptr) {
        free(ssid);
        return sd_bus_reply_method_errorf(m, ERR_NO_SECRETS,
                                          "palkki asks only for Wi-Fi passwords");
    }
    request_fail(w, ERR_USER_CANCELED, "another password was asked for");
    w->request = (struct wifi_request){
        .call = sd_bus_message_ref(m),
        .conn_path = strdup(conn_path),
        .setting = strdup(setting),
        .key = strdup(key),
        .ssid = ssid,
        .retry = (flags & SECRETS_REQUEST_NEW) != 0,
    };
    if (w->listener->request != nullptr) {
        w->listener->request(w->data);
    }
    return 1;
}

static int agent_cancel_get_secrets(sd_bus_message *m, void *userdata,
                                    [[maybe_unused]] sd_bus_error *ret_error) {
    struct wifi *w = userdata;
    const char *path, *setting;
    if (!from_nm(w, m)) {
        return reply_denied(m);
    }
    if (sd_bus_message_read(m, "os", &path, &setting) >= 0 && w->request.call != nullptr &&
        strcmp(path, w->request.conn_path) == 0 && strcmp(setting, w->request.setting) == 0) {
        request_fail(w, ERR_AGENT_CANCELED, "NetworkManager canceled the request");
    }
    return sd_bus_reply_method_return(m, "");
}

/* NM keeps the secrets in the profile itself, so there is nothing to save or delete here. */
static int agent_nothing(sd_bus_message *m, [[maybe_unused]] void *userdata,
                         [[maybe_unused]] sd_bus_error *ret_error) {
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable agent_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetSecrets", "a{sa{sv}}osasu", "a{sa{sv}}", agent_get_secrets,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CancelGetSecrets", "os", "", agent_cancel_get_secrets,
                  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SaveSecrets", "a{sa{sv}}o", "", agent_nothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DeleteSecrets", "a{sa{sv}}o", "", agent_nothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

/* ---------- public ---------- */

bool wifi_init(struct wifi *w, const struct wifi_listener *listener, void *data) {
    *w = (struct wifi){.listener = listener, .data = data};
    int r = sd_bus_open_system(&w->bus);
    if (r < 0) {
        fprintf(stderr, "palkki: wifi: no system bus: %s\n", strerror(-r));
        return false;
    }
    sd_bus_set_method_call_timeout(w->bus, CALL_TIMEOUT_US);
    // turning Wi-Fi on or off may ask for the user's password (polkit)
    sd_bus_set_allow_interactive_authorization(w->bus, true);
    sd_bus_add_object_vtable(w->bus, nullptr, AGENT_PATH, AGENT_IFACE, agent_vtable, w);
    sd_bus_match_signal_async(w->bus, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                              "org.freedesktop.DBus", "NameOwnerChanged", on_name_owner_changed,
                              nullptr, w);
    sd_bus_match_signal_async(w->bus, nullptr, NM_NAME, nullptr, "org.freedesktop.DBus.Properties",
                              "PropertiesChanged", on_properties_changed, nullptr, w);
    sd_bus_match_signal_async(w->bus, nullptr, NM_NAME, nullptr, WIRELESS_IFACE, "AccessPointAdded",
                              on_ap_added, nullptr, w);
    sd_bus_match_signal_async(w->bus, nullptr, NM_NAME, nullptr, WIRELESS_IFACE,
                              "AccessPointRemoved", on_ap_removed, nullptr, w);
    sd_bus_match_signal_async(w->bus, nullptr, NM_NAME, SETTINGS_PATH, SETTINGS_IFACE,
                              "NewConnection", on_connection_new, nullptr, w);
    sd_bus_match_signal_async(w->bus, nullptr, NM_NAME, SETTINGS_PATH, SETTINGS_IFACE,
                              "ConnectionRemoved", on_connection_removed, nullptr, w);
    sd_bus_match_signal_async(w->bus, nullptr, NM_NAME, nullptr, CONNECTION_IFACE, "Updated",
                              on_connection_updated, nullptr, w);
    load_nm(w);
    return true;
}

void wifi_finish(struct wifi *w) {
    if (w->bus == nullptr) {
        return;
    }
    request_fail(w, ERR_USER_CANCELED, "palkki exited");
    if (w->agent_registered) {
        sd_bus_call_method(w->bus, NM_NAME, AGENT_MANAGER_PATH, AGENT_MANAGER_IFACE, "Unregister",
                           nullptr, nullptr, "");
    }
    forget_nm(w);
    networks_free(w);
    order_clear(w);
    sd_bus_flush_close_unref(w->bus);
    *w = (struct wifi){};
}

enum wifi_state wifi_state(const struct wifi *w) {
    if (!wifi_present(w) || !w->enabled || w->device_state <= STATE_UNAVAILABLE) {
        return WIFI_UNAVAILABLE;
    }
    if (w->device_state == STATE_ACTIVATED) {
        return WIFI_CONNECTED;
    }
    if ((w->device_state >= STATE_PREPARE && w->device_state < STATE_ACTIVATED) ||
        w->pending_ssid != nullptr) {
        return WIFI_CONNECTING;
    }
    return WIFI_DISCONNECTED;
}

const struct wifi_network *wifi_active(const struct wifi *w) {
    for (size_t i = 0; i < w->network_count; i++) {
        if (w->networks[i].active) {
            return &w->networks[i];
        }
    }
    return nullptr;
}

int wifi_fd(struct wifi *w) { return sd_bus_get_fd(w->bus); }

short wifi_events(struct wifi *w) {
    int e = sd_bus_get_events(w->bus);
    return e < 0 ? 0 : (short)e;
}

int wifi_timeout_ms(struct wifi *w) {
    uint64_t until;
    if (sd_bus_get_timeout(w->bus, &until) < 0 || until == UINT64_MAX) {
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

bool wifi_dispatch(struct wifi *w) {
    int r;
    while ((r = sd_bus_process(w->bus, nullptr)) > 0) {
    }
    if (r < 0) {
        fprintf(stderr, "palkki: wifi: D-Bus connection lost: %s\n", strerror(-r));
        return false;
    }
    return true;
}

static int on_scan_reply(sd_bus_message *m, void *userdata, [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    if (sd_bus_message_is_method_error(m, nullptr)) {
        w->scanning = false; // e.g. scanned a moment ago: NM refuses, and the list is fresh
        notify_changed(w);
    }
    return 0;
}

void wifi_scan(struct wifi *w) {
    if (!wifi_present(w) || !w->enabled) {
        return;
    }
    w->scanning = true;
    sd_bus_call_method_async(w->bus, nullptr, NM_NAME, w->device, WIRELESS_IFACE, "RequestScan",
                             on_scan_reply, w, "a{sv}", 0);
    notify_changed(w);
}

void wifi_set_enabled(struct wifi *w, bool on) {
    if (!w->nm_running) {
        return;
    }
    sd_bus_call_method_async(w->bus, nullptr, NM_NAME, NM_PATH, "org.freedesktop.DBus.Properties",
                             "Set", nullptr, nullptr, "ssv", NM_IFACE, "WirelessEnabled", "b",
                             (int)on);
}

static const struct wifi_network *network_find(const struct wifi *w, const char *ssid) {
    for (size_t i = 0; i < w->network_count; i++) {
        if (!w->networks[i].gone && strcmp(w->networks[i].ssid, ssid) == 0) {
            return &w->networks[i];
        }
    }
    return nullptr;
}

static const char *saved_path(const struct wifi *w, const char *ssid) {
    for (size_t i = 0; i < w->saved_count; i++) {
        if (w->saved[i].ssid != nullptr && strcmp(w->saved[i].ssid, ssid) == 0) {
            return w->saved[i].path;
        }
    }
    return nullptr;
}

static int on_add_and_activate_reply(sd_bus_message *m, void *userdata,
                                     [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    const char *path;
    if (sd_bus_message_is_method_error(m, nullptr)) {
        const sd_bus_error *err = sd_bus_message_get_error(m);
        fprintf(stderr, "palkki: wifi: can't join: %s\n",
                err != nullptr && err->message != nullptr ? err->message : "unknown error");
        free(w->pending_ssid);
        w->pending_ssid = nullptr;
        networks_update(w);
        return 0;
    }
    if (sd_bus_message_read(m, "o", &path) >= 0) {
        replace_str(&w->added_conn, path);
    }
    return 0;
}

static int on_activate_reply(sd_bus_message *m, void *userdata, [[maybe_unused]] sd_bus_error *e) {
    struct wifi *w = userdata;
    if (sd_bus_message_is_method_error(m, nullptr)) {
        const sd_bus_error *err = sd_bus_message_get_error(m);
        fprintf(stderr, "palkki: wifi: can't connect: %s\n",
                err != nullptr && err->message != nullptr ? err->message : "unknown error");
        free(w->pending_ssid);
        w->pending_ssid = nullptr;
        networks_update(w);
    }
    return 0;
}

void wifi_connect(struct wifi *w, const char *ssid) {
    const struct wifi_network *n = network_find(w, ssid);
    if (!wifi_present(w) || n == nullptr || n->enterprise) {
        return;
    }
    const char *conn = saved_path(w, ssid);
    if (conn != nullptr) {
        sd_bus_call_method_async(w->bus, nullptr, NM_NAME, NM_PATH, NM_IFACE, "ActivateConnection",
                                 on_activate_reply, w, "ooo", conn, w->device, n->ap_path);
    } else {
        // An empty profile: NM fills it in from the access point (SSID, WPA-PSK or SAE) and
        // asks the agent, palkki, for the password, the same path a wrong password takes.
        sd_bus_call_method_async(w->bus, nullptr, NM_NAME, NM_PATH, NM_IFACE,
                                 "AddAndActivateConnection", on_add_and_activate_reply, w,
                                 "a{sa{sv}}oo", 0, w->device, n->ap_path);
    }
    replace_str(&w->pending_ssid, ssid);
    networks_update(w);
}

void wifi_disconnect(struct wifi *w) {
    if (!wifi_present(w)) {
        return;
    }
    sd_bus_call_method_async(w->bus, nullptr, NM_NAME, w->device, DEVICE_IFACE, "Disconnect",
                             nullptr, nullptr, "");
}

void wifi_forget(struct wifi *w, const char *ssid) {
    for (size_t i = 0; i < w->saved_count; i++) {
        if (w->saved[i].ssid != nullptr && strcmp(w->saved[i].ssid, ssid) == 0) {
            sd_bus_call_method_async(w->bus, nullptr, NM_NAME, w->saved[i].path, CONNECTION_IFACE,
                                     "Delete", nullptr, nullptr, "");
        }
    }
}

void wifi_secrets_reply(struct wifi *w, char *secret) {
    struct wifi_request *rq = &w->request;
    if (rq->call == nullptr) {
        explicit_bzero(secret, strlen(secret));
        return;
    }
    sd_bus_message *reply = nullptr;
    int r = sd_bus_message_new_method_return(rq->call, &reply);
    if (r >= 0) {
        r = sd_bus_message_append(reply, "a{sa{sv}}", 1, rq->setting, 1, rq->key, "s", secret);
    }
    explicit_bzero(secret, strlen(secret));
    if (r >= 0) {
        sd_bus_send(w->bus, reply, nullptr);
    } else {
        sd_bus_reply_method_errorf(rq->call, ERR_NO_SECRETS, "palkki couldn't build the reply");
    }
    sd_bus_message_unref(reply);
    request_clear(rq);
    if (w->listener->request != nullptr) {
        w->listener->request(w->data);
    }
}

void wifi_secrets_cancel(struct wifi *w) {
    request_fail(w, ERR_USER_CANCELED, "the user canceled");
}
