#define _GNU_SOURCE
#include "portal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr char PORTAL_DEST[] = "org.freedesktop.portal.Desktop";
constexpr char PORTAL_PATH[] = "/org/freedesktop/portal/desktop";

void portal_chooser_cancel(struct portal_chooser *c) {
    c->response = sd_bus_slot_unref(c->response);
    c->call = sd_bus_slot_unref(c->call);
    c->done = nullptr;
    c->data = nullptr;
}

/* "file:///a%20b" -> "/a b" in place; false if it isn't a local file:// URI. */
static bool uri_to_path(char *uri) {
    static const char prefix[] = "file://";
    if (strncmp(uri, prefix, sizeof(prefix) - 1) != 0 || uri[sizeof(prefix) - 1] != '/') {
        return false;
    }
    char *out = uri;
    for (const char *in = uri + sizeof(prefix) - 1; *in != '\0'; in++) {
        if (in[0] == '%' && isxdigit((unsigned char)in[1]) && isxdigit((unsigned char)in[2])) {
            char hex[3] = {in[1], in[2], '\0'};
            *out++ = (char)strtol(hex, nullptr, 16);
            in += 2;
        } else {
            *out++ = *in;
        }
    }
    *out = '\0';
    return true;
}

/* The first of the results' "uris", copied; nullptr if there is none. */
static char *first_uri(sd_bus_message *m) {
    char *found = nullptr;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) {
        return nullptr;
    }
    while (found == nullptr && sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *key;
        if (sd_bus_message_read(m, "s", &key) < 0) {
            break;
        }
        if (strcmp(key, "uris") == 0 && sd_bus_message_enter_container(m, 'v', "as") >= 0) {
            const char *uri;
            if (sd_bus_message_enter_container(m, 'a', "s") >= 0 &&
                sd_bus_message_read(m, "s", &uri) > 0) {
                found = strdup(uri);
            }
            break; // the message is dropped after this: no need to leave the containers
        }
        if (sd_bus_message_skip(m, "v") < 0 || sd_bus_message_exit_container(m) < 0) {
            break;
        }
    }
    return found;
}

static int on_response(sd_bus_message *m, void *userdata, sd_bus_error *) {
    struct portal_chooser *c = userdata;
    void (*done)(void *, const char *) = c->done;
    void *data = c->data;
    uint32_t response;
    char *uri = nullptr;
    if (sd_bus_message_read(m, "u", &response) >= 0 && response == 0) {
        uri = first_uri(m);
    }
    portal_chooser_cancel(c); // before done, which may open another dialog
    if (uri != nullptr && uri_to_path(uri) && done != nullptr) {
        done(data, uri);
    } else if (uri != nullptr) {
        fprintf(stderr, "palkki: file chooser: not a local file: %s\n", uri);
    }
    free(uri); // response 1 (cancelled) or 2 (failed): nothing chosen
    return 0;
}

static int on_reply(sd_bus_message *m, void *userdata, sd_bus_error *) {
    struct portal_chooser *c = userdata;
    c->call = sd_bus_slot_unref(c->call);
    const sd_bus_error *err = sd_bus_message_get_error(m);
    if (err != nullptr) {
        fprintf(stderr, "palkki: file chooser: %s\n", err->message ? err->message : err->name);
        portal_chooser_cancel(c);
    }
    return 0;
}

/* One (sa(us)) filter: a name and a single MIME type. */
static int append_filter(sd_bus_message *m, const char *name, const char *mime) {
    int r = sd_bus_message_open_container(m, 'r', "sa(us)");
    if (r >= 0) {
        r = sd_bus_message_append(m, "sa(us)", name, 1, 1, mime);
    }
    return r < 0 ? r : sd_bus_message_close_container(m);
}

static int append_options(sd_bus_message *m, const char *token) {
    int r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r >= 0) {
        r = sd_bus_message_append(m, "{sv}", "handle_token", "s", token);
    }
    // filters: images first (the default), then everything
    if (r >= 0) {
        r = sd_bus_message_open_container(m, 'e', "sv");
    }
    if (r >= 0) {
        r = sd_bus_message_append(m, "s", "filters");
    }
    if (r >= 0) {
        r = sd_bus_message_open_container(m, 'v', "a(sa(us))");
    }
    if (r >= 0) {
        r = sd_bus_message_open_container(m, 'a', "(sa(us))");
    }
    if (r >= 0) {
        r = append_filter(m, "Images", "image/*");
    }
    if (r >= 0) {
        r = append_filter(m, "All files", "*");
    }
    for (int i = 0; r >= 0 && i < 3; i++) {
        r = sd_bus_message_close_container(m); // array, variant, entry
    }
    // current_folder: a NUL-terminated byte string
    char folder[4096];
    const char *home = getenv("HOME");
    if (r >= 0 && home != nullptr &&
        snprintf(folder, sizeof(folder), "%s/Pictures", home) < (int)sizeof(folder)) {
        r = sd_bus_message_open_container(m, 'e', "sv");
        if (r >= 0) {
            r = sd_bus_message_append(m, "s", "current_folder");
        }
        if (r >= 0) {
            r = sd_bus_message_open_container(m, 'v', "ay");
        }
        if (r >= 0) {
            r = sd_bus_message_append_array(m, 'y', folder, strlen(folder) + 1);
        }
        for (int i = 0; r >= 0 && i < 2; i++) {
            r = sd_bus_message_close_container(m);
        }
    }
    return r < 0 ? r : sd_bus_message_close_container(m);
}

bool portal_choose_image(struct portal_chooser *c, sd_bus *bus,
                         void (*done)(void *data, const char *path), void *data) {
    if (bus == nullptr || c->response != nullptr) {
        return false;
    }
    // The request's object path is known in advance (sender and token), so the Response match
    // is in place before the call: the answer can't slip past it.
    static unsigned counter;
    char token[32], path[256];
    const char *unique;
    if (sd_bus_get_unique_name(bus, &unique) < 0) {
        return false;
    }
    char sender[128];
    snprintf(sender, sizeof(sender), "%s", unique[0] == ':' ? unique + 1 : unique);
    for (char *s = sender; *s != '\0'; s++) {
        if (*s == '.') {
            *s = '_';
        }
    }
    snprintf(token, sizeof(token), "palkki%u", ++counter);
    snprintf(path, sizeof(path), "%s/request/%s/%s", PORTAL_PATH, sender, token);

    int r = sd_bus_match_signal_async(bus, &c->response, nullptr, path,
                                      "org.freedesktop.portal.Request", "Response", on_response,
                                      nullptr, c);
    sd_bus_message *m = nullptr;
    if (r >= 0) {
        r = sd_bus_message_new_method_call(bus, &m, PORTAL_DEST, PORTAL_PATH,
                                           "org.freedesktop.portal.FileChooser", "OpenFile");
    }
    if (r >= 0) {
        r = sd_bus_message_append(m, "ss", "", "Choose wallpaper");
    }
    if (r >= 0) {
        r = append_options(m, token);
    }
    if (r >= 0) {
        // the reply only says the dialog is up; the choice comes as Response, much later
        r = sd_bus_call_async(bus, &c->call, m, on_reply, c, 0);
    }
    sd_bus_message_unref(m);
    if (r < 0) {
        fprintf(stderr, "palkki: file chooser: %s\n", strerror(-r));
        portal_chooser_cancel(c);
        return false;
    }
    c->done = done;
    c->data = data;
    return true;
}
