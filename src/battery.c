#define _GNU_SOURCE
#include "battery.h"

#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

constexpr char UPOWER_NAME[] = "org.freedesktop.UPower";
constexpr char UPOWER_PATH[] = "/org/freedesktop/UPower";
constexpr char UPOWER_IFACE[] = "org.freedesktop.UPower";
constexpr char DISPLAY_DEVICE_PATH[] = "/org/freedesktop/UPower/devices/DisplayDevice";
constexpr char DEVICE_IFACE[] = "org.freedesktop.UPower.Device";
constexpr char PROPERTIES_IFACE[] = "org.freedesktop.DBus.Properties";

constexpr char POWER_SUPPLY_DIR[] = "/sys/class/power_supply";

constexpr uint32_t TYPE_BATTERY = 2;
constexpr uint32_t WARNING_LOW = 3; // then critical and action

/* ---------- state ---------- */

bool battery_present(const struct battery *b) {
    return b->props.type == TYPE_BATTERY && b->props.is_present;
}

int battery_percent(const struct battery *b) {
    if (b->capacity >= 0) {
        return b->capacity;
    }
    double v = b->props.percentage;
    return v >= 100 ? 100 : v > 0 ? (int)(v + 0.5) : 0;
}

bool battery_plugged(const struct battery *b) {
    if (b->on_battery_known) {
        return !b->on_battery;
    }
    return b->props.state == BATTERY_CHARGING || b->props.state == BATTERY_FULL ||
           b->props.state == BATTERY_PENDING_CHARGE;
}

bool battery_draining(const struct battery *b) {
    // UPower's state can be old, after waking from sleep say: the kernel may know better
    return !b->not_draining &&
           (b->props.state == BATTERY_DISCHARGING || b->props.state == BATTERY_EMPTY ||
            b->props.state == BATTERY_PENDING_DISCHARGE);
}

bool battery_low(const struct battery *b) {
    return battery_draining(b) && b->props.warning_level >= WARNING_LOW;
}

int battery_minutes(const struct battery *b) {
    int64_t s = b->props.state == BATTERY_CHARGING      ? b->props.time_to_full
                : b->props.state == BATTERY_DISCHARGING ? b->props.time_to_empty
                                                        : 0;
    return s <= 0 ? 0 : s > INT32_MAX ? INT32_MAX / 60 : (int)((s + 30) / 60);
}

int battery_deciwatts(const struct battery *b) {
    double w = b->props.energy_rate;
    return w > 0 && w < 10000 ? (int)(w * 10 + 0.5) : 0;
}

/* Whether what is shown, or notified of, differs: UPower also signals changes too small to see. */
static bool differs(const struct battery *a, const struct battery *b) {
    if (!battery_present(a) && !battery_present(b)) {
        return false;
    }
    return battery_present(a) != battery_present(b) || battery_percent(a) != battery_percent(b) ||
           a->props.state != b->props.state || battery_plugged(a) != battery_plugged(b) ||
           battery_draining(a) != battery_draining(b) || battery_low(a) != battery_low(b) ||
           battery_minutes(a) != battery_minutes(b) || battery_deciwatts(a) != battery_deciwatts(b);
}

/* ---------- the kernel's percentage and status ---------- */

static int64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* A sysfs attribute's first line into out; false if it can't be read. */
static bool read_attr(const char *file, char *out, int size) {
    FILE *f = fopen(file, "re");
    if (f == nullptr) {
        return false;
    }
    bool ok = fgets(out, size, f) != nullptr;
    fclose(f);
    if (ok) {
        out[strcspn(out, "\n")] = '\0';
    }
    return ok;
}

/* The percentage in a battery's `capacity`, or -1. */
static int read_capacity(const char *file) {
    char text[16];
    int percent;
    if (!read_attr(file, text, sizeof(text)) || sscanf(text, "%d", &percent) != 1 || percent < 0) {
        return -1;
    }
    return percent > 100 ? 100 : percent;
}

/* Reads the laptop's battery in dir, when there is exactly one; those of mice and the like say
 * `scope` Device. It is looked for each time: a battery can be added or taken out, and a read
 * that failed (around sleep, say) works again the next time. */
static void read_kernel(struct battery *b, const char *dir) {
    b->capacity = -1;
    b->not_draining = false;
    DIR *d = opendir(dir);
    if (d == nullptr) {
        return;
    }
    int count = 0;
    char file[PATH_MAX], text[32], name[NAME_MAX + 1] = "";
    struct dirent *e;
    while ((e = readdir(d)) != nullptr) {
        if (e->d_name[0] == '.') {
            continue;
        }
        snprintf(file, sizeof(file), "%s/%s/type", dir, e->d_name);
        if (!read_attr(file, text, sizeof(text)) || strcmp(text, "Battery") != 0) {
            continue;
        }
        snprintf(file, sizeof(file), "%s/%s/scope", dir, e->d_name);
        if (read_attr(file, text, sizeof(text)) && strcmp(text, "Device") == 0) {
            continue;
        }
        count++;
        snprintf(name, sizeof(name), "%s", e->d_name);
    }
    closedir(d);
    if (count != 1) {
        return;
    }
    snprintf(file, sizeof(file), "%s/%s/capacity", dir, name);
    b->capacity = read_capacity(file);
    snprintf(file, sizeof(file), "%s/%s/status", dir, name);
    b->not_draining = read_attr(file, text, sizeof(text)) &&
                      (strcmp(text, "Charging") == 0 || strcmp(text, "Full") == 0 ||
                       strcmp(text, "Not charging") == 0);
}

/* ---------- D-Bus ---------- */

/* Reads an a{sv} of Device properties into props; those not in it keep their values. */
static int read_props(sd_bus_message *m, struct battery_props *props) {
    struct {
        const char *name;
        const char *type;
        void *value;
    } fields[] = {
        {"Type", "u", &props->type},
        {"IsPresent", "b", &props->is_present},
        {"Percentage", "d", &props->percentage},
        {"State", "u", &props->state},
        {"WarningLevel", "u", &props->warning_level},
        {"EnergyRate", "d", &props->energy_rate},
        {"TimeToEmpty", "x", &props->time_to_empty},
        {"TimeToFull", "x", &props->time_to_full},
    };
    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r < 0) {
        return r;
    }
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *name;
        r = sd_bus_message_read(m, "s", &name);
        if (r < 0) {
            return r;
        }
        bool known = false;
        for (size_t i = 0; !known && i < sizeof(fields) / sizeof(fields[0]); i++) {
            if (strcmp(name, fields[i].name) == 0) {
                known = true;
                r = sd_bus_message_read(m, "v", fields[i].type, fields[i].value);
            }
        }
        if (!known) {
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
    return r < 0 ? r : sd_bus_message_exit_container(m);
}

static int on_props_reply(sd_bus_message *m, void *userdata, [[maybe_unused]] sd_bus_error *e) {
    struct battery *b = userdata;
    b->loading = sd_bus_slot_unref(b->loading);
    struct battery_props props = {};
    if (sd_bus_message_is_method_error(m, nullptr) || read_props(m, &props) < 0) {
        props = (struct battery_props){}; // no UPower: no icon
    }
    b->props = props;
    return 0;
}

static int on_on_battery_reply(sd_bus_message *m, void *userdata,
                               [[maybe_unused]] sd_bus_error *e) {
    struct battery *b = userdata;
    b->loading = sd_bus_slot_unref(b->loading);
    int on;
    b->on_battery_known =
        !sd_bus_message_is_method_error(m, nullptr) && sd_bus_message_read(m, "v", "b", &on) >= 0;
    b->on_battery = b->on_battery_known && on;
    sd_bus_call_method_async(b->bus, &b->loading, UPOWER_NAME, DISPLAY_DEVICE_PATH,
                             PROPERTIES_IFACE, "GetAll", on_props_reply, b, "s", DEVICE_IFACE);
    return 0;
}

/* Asks for OnBattery, then the battery's properties: with the battery known first, a charger
 * already connected could look like one just plugged in. This also starts UPower if it can be
 * bus-activated. */
static void load(struct battery *b) {
    b->loading = sd_bus_slot_unref(b->loading); // a call under way is dropped
    sd_bus_call_method_async(b->bus, &b->loading, UPOWER_NAME, UPOWER_PATH, PROPERTIES_IFACE, "Get",
                             on_on_battery_reply, b, "ss", UPOWER_IFACE, "OnBattery");
}

static int on_properties_changed(sd_bus_message *m, void *userdata,
                                 [[maybe_unused]] sd_bus_error *e) {
    struct battery *b = userdata;
    const char *iface;
    if (sd_bus_message_read(m, "s", &iface) < 0 || strcmp(iface, DEVICE_IFACE) != 0) {
        return 0;
    }
    if (b->props.type == 0) {
        // The signal has only what changed. Without the rest (a starting UPower may own its name
        // before the device answers), ask for everything again.
        if (b->loading == nullptr) {
            load(b);
        }
        return 0;
    }
    struct battery_props props = b->props;
    if (read_props(m, &props) >= 0) {
        b->props = props;
    }
    return 0;
}

/* The daemon's own properties: only OnBattery matters. */
static int on_daemon_changed(sd_bus_message *m, void *userdata, [[maybe_unused]] sd_bus_error *e) {
    struct battery *b = userdata;
    const char *iface;
    if (sd_bus_message_read(m, "s", &iface) < 0 || strcmp(iface, UPOWER_IFACE) != 0 ||
        sd_bus_message_enter_container(m, 'a', "{sv}") < 0) {
        return 0;
    }
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *name;
        int on;
        if (sd_bus_message_read(m, "s", &name) < 0) {
            return 0;
        }
        if (strcmp(name, "OnBattery") != 0) {
            if (sd_bus_message_skip(m, "v") < 0) {
                return 0;
            }
        } else if (sd_bus_message_read(m, "v", "b", &on) < 0) {
            return 0;
        } else {
            b->on_battery = on;
            b->on_battery_known = true;
        }
        sd_bus_message_exit_container(m);
    }
    return 0;
}

static int on_name_owner_changed(sd_bus_message *m, void *userdata,
                                 [[maybe_unused]] sd_bus_error *e) {
    struct battery *b = userdata;
    const char *name, *old_owner, *new_owner;
    if (sd_bus_message_read(m, "sss", &name, &old_owner, &new_owner) < 0 ||
        strcmp(name, UPOWER_NAME) != 0) {
        return 0;
    }
    if (new_owner[0] != '\0') {
        load(b);
    } else {
        // not asked again: that would start a UPower the user just stopped
        b->loading = sd_bus_slot_unref(b->loading);
        b->props = (struct battery_props){};
        b->on_battery_known = false;
    }
    return 0;
}

bool battery_init(struct battery *b, void (*changed)(void *data), void *data) {
    *b = (struct battery){.changed = changed, .data = data, .capacity = -1};
    int r = sd_bus_open_system(&b->bus);
    if (r < 0) {
        fprintf(stderr, "palkki: battery: no system bus: %s\n", strerror(-r));
        return false;
    }
    sd_bus_match_signal_async(b->bus, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                              "org.freedesktop.DBus", "NameOwnerChanged", on_name_owner_changed,
                              nullptr, b);
    sd_bus_match_signal_async(b->bus, nullptr, UPOWER_NAME, DISPLAY_DEVICE_PATH, PROPERTIES_IFACE,
                              "PropertiesChanged", on_properties_changed, nullptr, b);
    sd_bus_match_signal_async(b->bus, nullptr, UPOWER_NAME, UPOWER_PATH, PROPERTIES_IFACE,
                              "PropertiesChanged", on_daemon_changed, nullptr, b);
    load(b);
    return true;
}

void battery_finish(struct battery *b) {
    if (b->bus == nullptr) {
        return;
    }
    sd_bus_slot_unref(b->loading);
    sd_bus_flush_close_unref(b->bus);
    *b = (struct battery){};
}

/* ---------- poll integration ---------- */

int battery_fd(struct battery *b) { return sd_bus_get_fd(b->bus); }

short battery_events(struct battery *b) {
    int e = sd_bus_get_events(b->bus);
    return e < 0 ? 0 : (short)e;
}

int battery_timeout_ms(struct battery *b) {
    int64_t now = now_ms(), next = INT64_MAX;
    uint64_t until;
    if (sd_bus_get_timeout(b->bus, &until) >= 0 && until != UINT64_MAX) {
        next = (int64_t)(until / 1000) + 1;
    }
    if (battery_present(b) && b->next_read_ms < next) {
        next = b->next_read_ms;
    }
    if (next == INT64_MAX) {
        return -1;
    }
    return next <= now ? 0 : next - now > INT32_MAX ? INT32_MAX : (int)(next - now);
}

bool battery_dispatch(struct battery *b) {
    // The listener is told once, after everything that came: UPower signals the battery's state and
    // OnBattery apart when the charger is plugged in or out.
    struct battery old = *b;
    int r;
    while ((r = sd_bus_process(b->bus, nullptr)) > 0) {
    }
    if (r < 0) {
        fprintf(stderr, "palkki: battery: D-Bus connection lost: %s\n", strerror(-r));
        return false;
    }
    bool news = battery_present(&old) != battery_present(b) || old.props.state != b->props.state ||
                old.on_battery != b->on_battery;
    if (battery_present(b) && (news || now_ms() >= b->next_read_ms)) {
        b->next_read_ms = now_ms() + BATTERY_READ_MS;
        read_kernel(b, POWER_SUPPLY_DIR);
    }
    if (differs(&old, b)) {
        b->changed(b->data);
    }
    return true;
}
