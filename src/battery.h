#pragma once

#include <stdint.h>
#include <systemd/sd-bus.h>

/*
 * The laptop's battery through UPower, on the system bus (sd-bus): its DisplayDevice, which sums
 * up all batteries and signals every change. A connection of its own: `wifi = off` drops the
 * Wi-Fi one.
 *
 * UPower itself reads the battery only every 30 seconds or so, and the low battery warning should
 * come when the charge gets there (some laptops blink an LED at the same moment). So with a single
 * battery the percentage is read from the kernel instead, every BATTERY_READ_MS. With several it
 * is UPower's, which knows how to add them up.
 */

constexpr int BATTERY_READ_MS = 2000;

/* UPower's Device.State. */
enum battery_state : uint32_t {
    BATTERY_UNKNOWN = 0,
    BATTERY_CHARGING = 1,
    BATTERY_DISCHARGING = 2,
    BATTERY_EMPTY = 3,
    BATTERY_FULL = 4,
    BATTERY_PENDING_CHARGE = 5, // plugged in but not charging, e.g. at a charge limit
    BATTERY_PENDING_DISCHARGE = 6,
};

/* What UPower reports; all zero until it has answered. */
struct battery_props {
    uint32_t type; // UPower's Device.Type, 0 while unknown
    int is_present;
    double percentage;
    uint32_t state;         // enum battery_state
    uint32_t warning_level; // UPower's Device.WarningLevel
    double energy_rate;     // W, charging or discharging
    int64_t time_to_empty;  // seconds, 0 while unknown
    int64_t time_to_full;
};

struct battery {
    sd_bus *bus;
    void (*changed)(void *data); // something battery_* below returns
    void *data;
    struct battery_props props;
    sd_bus_slot *loading; // the property call under way
    // the daemon's OnBattery: whether a charger is connected, which the battery's own state doesn't
    // say (a weak one can leave it discharging)
    bool on_battery;
    bool on_battery_known;
    // from the kernel
    int capacity;         // percent; -1: use UPower's (several batteries, or the read failed)
    bool not_draining;    // its status says charging, full or idle, maybe before UPower's state
    int64_t next_read_ms; // CLOCK_MONOTONIC
};

bool battery_init(struct battery *b, void (*changed)(void *data), void *data);
void battery_finish(struct battery *b);

/* True when UPower runs and there is a battery: the bar shows the icon. */
bool battery_present(const struct battery *b);
int battery_percent(const struct battery *b);   // 0-100
bool battery_plugged(const struct battery *b);  // a charger is connected
bool battery_draining(const struct battery *b); // may be true with a weak charger connected
bool battery_low(const struct battery *b);      // UPower's low warning, or worse
int battery_minutes(const struct battery *b);   // until empty or full, 0 when unknown
int battery_deciwatts(const struct battery *b);

/* Poll integration, as wifi.h's. */
int battery_fd(struct battery *b);
short battery_events(struct battery *b);
int battery_timeout_ms(struct battery *b);
bool battery_dispatch(struct battery *b);
