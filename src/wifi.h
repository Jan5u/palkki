#pragma once

#include <stddef.h>
#include <stdint.h>
#include <systemd/sd-bus.h>

/*
 * Wi-Fi through NetworkManager, on the system bus (sd-bus): the first wifi device's networks,
 * joining, leaving, forgetting, the radio switch and scans. palkki is also NM's secret agent:
 * NM asks it for a network's password (a new network, a wrong or changed password) and palkki
 * asks the user in its panel, so no nm-applet or other agent is needed. Secrets are stored by
 * NM in the connection profile, as nmcli does.
 */

/* One network: the access points sharing an SSID, by the strongest of them. */
struct wifi_network {
    char *ssid;       // as text, invalid UTF-8 replaced; never empty (hidden networks are left out)
    char *ap_path;    // the strongest access point
    uint8_t strength; // 0-100
    bool secured;
    bool enterprise; // 802.1X: palkki can't ask for its credentials, so it can't be joined here
    bool saved;      // NM has a profile for it
    bool active;     // the device is connected to it, or connecting
    bool gone; // out of range, listed only to keep the order (wifi_hold_order); ap_path nullptr
};

/* NM's question for a password, answered with wifi_secrets_reply or _cancel. */
struct wifi_request {
    sd_bus_message *call; // the GetSecrets call, nullptr when nothing is asked
    char *conn_path;
    char *setting; // "802-11-wireless-security"
    char *key;     // the secret it wants: "psk" (WPA/WPA3), or "wep-key0"
    char *ssid;
    bool retry; // NM asked again: the last password didn't work
};

enum wifi_state {
    WIFI_UNAVAILABLE, // radio off, or no device
    WIFI_DISCONNECTED,
    WIFI_CONNECTING,
    WIFI_CONNECTED,
};

struct wifi_listener {
    void (*changed)(void *data); // networks, the device's state or the radio switch
    void (*request)(void *data); // a password request came, or the pending one went away
};

struct wifi_ap; // an access point as NM reports it (wifi.c)
struct wifi_saved;

struct wifi {
    sd_bus *bus;
    const struct wifi_listener *listener;
    void *data;
    bool nm_running;
    char *nm_owner; // NM's unique bus name: the only sender the agent answers
    bool agent_registered;
    char *device; // the wifi device's path, nullptr if there is none
    bool enabled; // NM's WirelessEnabled
    uint32_t device_state;
    char *active_ap; // the device's ActiveAccessPoint, nullptr for none
    bool scanning;   // RequestScan sent, LastScan not changed yet
    int64_t last_scan;
    char *pending_ssid; // being joined from the panel: shown as connecting until NM says more

    struct wifi_ap *aps;
    size_t ap_count;
    struct wifi_saved *saved;
    size_t saved_count;
    struct wifi_network *networks; // sorted: the active one, saved ones, then by strength
    size_t network_count;
    char **order; // while held: the SSIDs in the order shown, which networks keep
    size_t order_count;
    bool order_held;

    struct wifi_request request;
    char *added_conn; // a profile wifi_connect made for a new network; deleted if it fails
};

bool wifi_init(struct wifi *w, const struct wifi_listener *listener, void *data);
void wifi_finish(struct wifi *w); // cancels a pending request

/* True when NM runs and there is a wifi device: the bar shows the icon. */
static inline bool wifi_present(const struct wifi *w) {
    return w->nm_running && w->device != nullptr;
}

enum wifi_state wifi_state(const struct wifi *w);
/* The network the device is connected or connecting to, or nullptr. */
const struct wifi_network *wifi_active(const struct wifi *w);

/* Poll integration, as tray.h's. */
int wifi_fd(struct wifi *w);
short wifi_events(struct wifi *w);
int wifi_timeout_ms(struct wifi *w);
bool wifi_dispatch(struct wifi *w);

/*
 * While held (the panel is open) networks keep their places: new ones are added at the end, and
 * one going out of range stays as a `gone` placeholder. Rows then never move under the pointer.
 * Releasing it sorts the list again.
 */
void wifi_hold_order(struct wifi *w, bool hold);

void wifi_scan(struct wifi *w);
void wifi_set_enabled(struct wifi *w, bool on);
void wifi_connect(struct wifi *w, const char *ssid);
void wifi_disconnect(struct wifi *w);
void wifi_forget(struct wifi *w, const char *ssid);

/* Answers the pending request with secret, which is then wiped. */
void wifi_secrets_reply(struct wifi *w, char *secret);
void wifi_secrets_cancel(struct wifi *w);
