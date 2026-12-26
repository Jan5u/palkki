#pragma once

#include <limits.h>
#include <stdint.h>
#include <systemd/sd-bus.h>

/*
 * The built-in screen's brightness: read from the kernel's backlight device in sysfs, which only
 * root can write, and set through logind, which lets the session's user do it. External monitors
 * have no backlight device (they are set over DDC/CI) and aren't covered.
 *
 * The kernel notifies pollers of `actual_brightness` whenever the brightness is set, by anyone, and
 * when the firmware changes it itself, so there are two fds to poll: that file and the system bus.
 */

struct brightness {
    sd_bus *bus;
    void (*changed)(void *data); // brightness_percent returns something else
    void *data;
    char name[NAME_MAX + 1]; // the device's, in /sys/class/backlight
    int watch_fd;            // its `actual_brightness`
    int64_t max;
    int64_t level;        // the kernel's, 0 to max
    sd_bus_slot *setting; // the SetBrightness call under way
    int64_t sent;         // what it sets
    int64_t wanted;       // what to set in the end: sent once that call returns, if it differs
    bool failed;          // a call failed, and that was reported
};

/* False when there is no backlight (silently) or no system bus. */
bool brightness_init(struct brightness *b, void (*changed)(void *data), void *data);
void brightness_finish(struct brightness *b);

int brightness_percent(const struct brightness *b); // 0-100
/* Neither goes below 1%: at 0 some panels turn off. */
void brightness_set(struct brightness *b, int percent);
void brightness_step(struct brightness *b, int percent); // percent points, up or down

/* Poll integration, as wifi.h's. The watch fd is polled for POLLPRI, and the kernel sets POLLERR
 * along with it: that isn't an error. Dispatch returns false when the connection or the device is
 * gone. */
int brightness_fd(struct brightness *b);
short brightness_events(struct brightness *b);
int brightness_watch_fd(const struct brightness *b);
int brightness_timeout_ms(struct brightness *b);
bool brightness_dispatch(struct brightness *b);
