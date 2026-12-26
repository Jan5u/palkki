#define _GNU_SOURCE
#include "brightness.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

constexpr char BACKLIGHT_DIR[] = "/sys/class/backlight";
constexpr char LOGIN_NAME[] = "org.freedesktop.login1";
constexpr char SESSION_PATH[] = "/org/freedesktop/login1/session/auto"; // the caller's
constexpr char SESSION_IFACE[] = "org.freedesktop.login1.Session";

/* ---------- sysfs ---------- */

/* The first line of a device's attribute into out; false if it can't be read. */
static bool read_attr(const char *name, const char *attr, char *out, int size) {
    char file[PATH_MAX];
    snprintf(file, sizeof(file), "%s/%s/%s", BACKLIGHT_DIR, name, attr);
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

/* A numeric attribute, or -1. */
static int64_t read_number(const char *name, const char *attr) {
    char text[32];
    long long n;
    return read_attr(name, attr, text, sizeof(text)) && sscanf(text, "%lld", &n) == 1 ? n : -1;
}

/* How much to prefer a device of this type, as the kernel's ABI document advises: several can
 * drive the same panel. */
static int type_rank(const char *type) {
    return strcmp(type, "firmware") == 0 ? 3 : strcmp(type, "platform") == 0 ? 2 : 1;
}

static bool find_device(struct brightness *b) {
    DIR *d = opendir(BACKLIGHT_DIR);
    if (d == nullptr) {
        return false;
    }
    int best = 0;
    struct dirent *e;
    while ((e = readdir(d)) != nullptr) {
        char type[32];
        if (e->d_name[0] == '.' || !read_attr(e->d_name, "type", type, sizeof(type))) {
            continue;
        }
        int64_t max = read_number(e->d_name, "max_brightness");
        if (max > 0 && type_rank(type) > best) {
            best = type_rank(type);
            b->max = max;
            snprintf(b->name, sizeof(b->name), "%s", e->d_name);
        }
    }
    closedir(d);
    return best > 0;
}

/* Reads the level. From `brightness`, what was last set: `actual_brightness` is what the hardware
 * made of it, a little off or still fading there. */
static bool read_level(struct brightness *b) {
    int64_t level = read_number(b->name, "brightness");
    if (level < 0) {
        return false;
    }
    b->level = level > b->max ? b->max : level;
    return true;
}

/* Whether the kernel notified of a change. Reading the file arms the next notification, so this
 * comes before read_level: a change in between is then notified of again. */
static bool take_notification(struct brightness *b) {
    struct pollfd pfd = {.fd = b->watch_fd, .events = POLLPRI};
    if (poll(&pfd, 1, 0) <= 0) {
        return false;
    }
    char text[32];
    [[maybe_unused]] ssize_t n = pread(b->watch_fd, text, sizeof(text), 0);
    return true;
}

/* ---------- setting it ---------- */

static int to_percent(const struct brightness *b, int64_t level) {
    return (int)((level * 100 + b->max / 2) / b->max);
}

int brightness_percent(const struct brightness *b) { return to_percent(b, b->level); }

static void send_wanted(struct brightness *b);

static int on_set_reply(sd_bus_message *m, void *userdata, [[maybe_unused]] sd_bus_error *e) {
    struct brightness *b = userdata;
    b->setting = sd_bus_slot_unref(b->setting);
    read_level(b); // the next step counts from it
    const sd_bus_error *error = sd_bus_message_get_error(m);
    if (error != nullptr) {
        if (!b->failed) {
            fprintf(stderr, "palkki: brightness: can't set it: %s\n",
                    error->message != nullptr ? error->message : error->name);
        }
        b->failed = true;
        return 0;
    }
    b->failed = false;
    if (b->wanted != b->sent) {
        send_wanted(b);
    }
    return 0;
}

/* One call at a time: dragging the slider asks for more changes than logind should be sent, and
 * only the last matters. */
static void send_wanted(struct brightness *b) {
    b->sent = b->wanted;
    int r = sd_bus_call_method_async(b->bus, &b->setting, LOGIN_NAME, SESSION_PATH, SESSION_IFACE,
                                     "SetBrightness", on_set_reply, b, "ssu", "backlight", b->name,
                                     (uint32_t)b->wanted);
    if (r < 0) {
        fprintf(stderr, "palkki: brightness: can't set it: %s\n", strerror(-r));
    }
}

static int64_t clamp_level(const struct brightness *b, int64_t level) {
    int64_t min = (b->max + 99) / 100;
    return level < min ? min : level > b->max ? b->max : level;
}

static void set_level(struct brightness *b, int64_t level) {
    b->wanted = clamp_level(b, level);
    if (b->setting == nullptr && b->wanted != b->level) {
        send_wanted(b);
    }
}

void brightness_set(struct brightness *b, int percent) {
    set_level(b, (b->max * percent + 50) / 100);
}

void brightness_step(struct brightness *b, int percent) {
    // from where a call under way will leave it, or fast scrolling loses steps
    int64_t from = b->setting != nullptr ? b->wanted : b->level;
    int64_t to = clamp_level(b, (b->max * (to_percent(b, from) + percent) + 50) / 100);
    if (percent > 0 && to <= from) {
        to = from + 1; // a panel with few levels: the step is less than one of them
    } else if (percent < 0 && to >= from) {
        // likewise; but something else may have set it under our minimum: not up, then
        to = from <= clamp_level(b, 0) ? from : from - 1;
    }
    if (to != from) {
        set_level(b, to);
    }
}

/* ---------- lifetime ---------- */

bool brightness_init(struct brightness *b, void (*changed)(void *data), void *data) {
    *b = (struct brightness){.changed = changed, .data = data, .watch_fd = -1};
    if (!find_device(b)) {
        return false;
    }
    char file[PATH_MAX];
    snprintf(file, sizeof(file), "%s/%s/actual_brightness", BACKLIGHT_DIR, b->name);
    b->watch_fd = open(file, O_RDONLY | O_CLOEXEC);
    if (b->watch_fd < 0) {
        return false;
    }
    char text[32];
    // sysfs notifies only of what happens after a read
    [[maybe_unused]] ssize_t n = pread(b->watch_fd, text, sizeof(text), 0);
    int r = read_level(b) ? sd_bus_open_system(&b->bus) : 0;
    if (r < 0) {
        fprintf(stderr, "palkki: brightness: no system bus: %s\n", strerror(-r));
    }
    if (b->bus == nullptr) {
        close(b->watch_fd);
        return false;
    }
    return true;
}

void brightness_finish(struct brightness *b) {
    if (b->bus == nullptr) {
        return;
    }
    sd_bus_slot_unref(b->setting);
    sd_bus_flush_close_unref(b->bus);
    close(b->watch_fd);
    *b = (struct brightness){.watch_fd = -1};
}

/* ---------- poll integration ---------- */

int brightness_fd(struct brightness *b) { return sd_bus_get_fd(b->bus); }

short brightness_events(struct brightness *b) {
    int e = sd_bus_get_events(b->bus);
    return e < 0 ? 0 : (short)e;
}

int brightness_watch_fd(const struct brightness *b) { return b->watch_fd; }

int brightness_timeout_ms(struct brightness *b) {
    uint64_t until;
    if (sd_bus_get_timeout(b->bus, &until) < 0 || until == UINT64_MAX) {
        return -1;
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t ms = (int64_t)(until / 1000) + 1 - ((int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
    return ms <= 0 ? 0 : ms > INT32_MAX ? INT32_MAX : (int)ms;
}

bool brightness_dispatch(struct brightness *b) {
    int old = brightness_percent(b);
    int r;
    while ((r = sd_bus_process(b->bus, nullptr)) > 0) {
    }
    if (r < 0) {
        fprintf(stderr, "palkki: brightness: D-Bus connection lost: %s\n", strerror(-r));
        return false;
    }
    if (take_notification(b) && !read_level(b)) {
        return false; // the device is gone, with its graphics card say
    }
    if (brightness_percent(b) != old) {
        b->changed(b->data);
    }
    return true;
}
