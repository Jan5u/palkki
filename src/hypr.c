#include "hypr.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

/* ---------- sockets ---------- */

static int connect_to(const struct hypr *h, const char *name, int flags) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    int n = snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/%s", h->dir, name);
    if (n < 0 || (size_t)n >= sizeof(addr.sun_path)) {
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | flags, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        close(fd);
        fd = -1;
    }
    return fd;
}

/* The answer to a request, NUL-terminated and malloc'd; nullptr if it failed. Blocks, but
 * Hyprland answers from its event loop at once; the timeout is for when it hangs. */
static char *request(const struct hypr *h, const char *text) {
    int fd = connect_to(h, ".socket.sock", 0);
    if (fd < 0) {
        return nullptr;
    }
    struct timeval timeout = {.tv_sec = 1};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    size_t len = strlen(text), size = 0, cap = 0;
    char *answer = nullptr;
    bool ok = send(fd, text, len, MSG_NOSIGNAL) == (ssize_t)len;
    while (ok) {
        if (cap - size < 4096) {
            cap = cap == 0 ? 16384 : cap * 2;
            char *grown = realloc(answer, cap);
            if (grown == nullptr) {
                ok = false;
                break;
            }
            answer = grown;
        }
        ssize_t n = read(fd, answer + size, cap - size - 1);
        if (n == 0) {
            break; // Hyprland closes the connection after its answer
        }
        if (n > 0) {
            size += (size_t)n;
        } else if (errno != EINTR) {
            ok = false;
        }
    }
    close(fd);
    if (!ok) {
        free(answer);
        return nullptr;
    }
    answer[size] = '\0';
    return answer;
}

/* ---------- JSON ---------- */

static const char *skip_space(const char *s) { return s + strspn(s, " \t\r\n"); }

/* Reads the string whose opening quote s is on into out, cut off if it doesn't fit; returns what
 * follows it. Of the escapes only \" \\ and \/ are undone: the names compared have no others. */
static const char *json_string(const char *s, char *out, size_t size) {
    size_t n = 0;
    for (s++; *s != '\0' && *s != '"'; s++) {
        if (*s == '\\' && s[1] != '\0') {
            s++;
        }
        if (n + 1 < size) {
            out[n++] = *s;
        }
    }
    out[n] = '\0';
    return *s == '"' ? s + 1 : s;
}

/*
 * Picks the address, workspace.name and pinned out of `j/clients`: an array (depth 1) of objects
 * (depth 2) whose `workspace` is an object (depth 3). Strings are read as such everywhere, since a
 * window's title can hold any brackets and quotes.
 */
static bool parse_clients(const char *s, struct hypr_client **out, size_t *count) {
    struct hypr_client *clients = nullptr, *c = nullptr;
    size_t n = 0, cap = 0;
    int depth = 0;
    char outer[32] = "", value[sizeof(c->workspace)]; // the last key at depth 2
    s = skip_space(s);
    if (*s != '[') {
        return false; // an error message
    }
    while (*s != '\0') {
        if (*s == '{' || *s == '[') {
            depth++;
            if (*s == '{' && depth == 2) {
                if (n == cap) {
                    cap = cap == 0 ? 16 : cap * 2;
                    struct hypr_client *grown = realloc(clients, cap * sizeof(*clients));
                    if (grown == nullptr) {
                        free(clients);
                        return false;
                    }
                    clients = grown;
                }
                c = &clients[n++];
                *c = (struct hypr_client){};
            }
            s++;
        } else if (*s == '}' || *s == ']') {
            depth--;
            s++;
        } else if (*s == '"') {
            char key[32];
            s = skip_space(json_string(s, key, sizeof(key)));
            if (*s != ':' || c == nullptr) {
                continue; // a string in an array
            }
            s = skip_space(s + 1);
            if (depth == 2) {
                memcpy(outer, key, sizeof(outer));
            }
            if (*s == '"') {
                s = json_string(s, value, sizeof(value));
                if (depth == 2 && strcmp(key, "address") == 0) {
                    c->address = strtoull(value, nullptr, 16);
                } else if (depth == 3 && strcmp(outer, "workspace") == 0 &&
                           strcmp(key, "name") == 0) {
                    memcpy(c->workspace, value, sizeof(value));
                }
            } else if (depth == 2 && strcmp(key, "pinned") == 0) {
                c->pinned = strncmp(s, "true", 4) == 0;
            }
        } else {
            s++;
        }
    }
    *out = clients;
    *count = n;
    return true;
}

/* ---------- interface ---------- */

bool hypr_init(struct hypr *h) {
    *h = (struct hypr){.fd = -1, .stale = true};
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    const char *instance = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (runtime == nullptr || instance == nullptr || instance[0] == '\0') {
        return false;
    }
    int n = snprintf(h->dir, sizeof(h->dir), "%s/hypr/%s", runtime, instance);
    if (n < 0 || (size_t)n >= sizeof(h->dir)) {
        fprintf(stderr, "palkki: the path of Hyprland's sockets is too long\n");
        return false;
    }
    h->fd = connect_to(h, ".socket2.sock", SOCK_NONBLOCK);
    if (h->fd < 0) {
        fprintf(stderr, "palkki: can't reach Hyprland's event socket: every window is listed on "
                        "every workspace\n");
        return false;
    }
    return true;
}

void hypr_finish(struct hypr *h) {
    if (h->fd >= 0) {
        close(h->fd);
    }
    h->fd = -1;
}

bool hypr_clients(struct hypr *h, struct hypr_client **out, size_t *count) {
    h->stale = false; // an event that comes while this asks sets it again
    char *answer = request(h, "j/clients");
    bool ok = answer != nullptr && parse_clients(answer, out, count);
    free(answer);
    return ok;
}

void hypr_dispatch(const struct hypr *h, const char *lua) {
    char text[512];
    int n = snprintf(text, sizeof(text), "dispatch %s", lua);
    if (n < 0 || (size_t)n >= sizeof(text)) {
        return;
    }
    char *answer = request(h, text);
    if (answer == nullptr || strncmp(answer, "ok", 2) != 0) {
        fprintf(stderr, "palkki: %s: %s\n", text, answer != nullptr ? answer : "no answer");
    }
    free(answer);
}

/* Whether an event can change what hypr_clients returns. A closed window needs no asking: its
 * toplevel goes away too. */
static bool event_matters(const char *line) {
    static const char *const events[] = {"openwindow>>", "movewindowv2>>", "pin>>",
                                         "renameworkspace>>"};
    for (size_t i = 0; i < sizeof(events) / sizeof(events[0]); i++) {
        if (strncmp(line, events[i], strlen(events[i])) == 0) {
            return true;
        }
    }
    return false;
}

bool hypr_dispatch_events(struct hypr *h) {
    char buf[4096];
    for (;;) {
        ssize_t n = read(h->fd, buf, sizeof(buf));
        if (n > 0) {
            for (ssize_t i = 0; i < n; i++) {
                if (buf[i] == '\n') {
                    h->line[h->line_len] = '\0';
                    h->stale = h->stale || event_matters(h->line);
                    h->line_len = 0;
                } else if (h->line_len + 1 < sizeof(h->line)) {
                    h->line[h->line_len++] = buf[i];
                }
            }
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return true;
        } else {
            // Hyprland drops a client that falls 64 events behind: connect again, and ask for
            // what was missed
            hypr_finish(h);
            h->line_len = 0;
            h->stale = true;
            h->fd = connect_to(h, ".socket2.sock", SOCK_NONBLOCK);
            return h->fd >= 0;
        }
    }
}
