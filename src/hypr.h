#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Hyprland's own IPC, for what no Wayland protocol tells: which workspace each window is on, and
 * opening a workspace that doesn't exist yet (ext-workspace can only activate existing ones).
 *
 * Two unix sockets in $XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE: `.socket.sock` answers
 * one request per connection, and `.socket2.sock` sends a line per event. The events only say
 * that the windows' workspaces changed; they are then asked for anew, so there is one source of
 * truth and nothing to keep in step with it.
 */

/* A window as `clients` lists it. */
struct hypr_client {
    uint64_t address;    // the one hyprland-toplevel-mapping gives for a toplevel
    char workspace[128]; // its name, as ext-workspace's; "special:minimized" and the like too
    bool pinned;         // shown on every workspace
};

struct hypr {
    int fd;        // the event socket
    bool stale;    // hypr_clients may return something else than last time
    char line[64]; // the start of the event being read: its name is all that matters
    size_t line_len;
    char dir[96]; // of the sockets; sun_path is 108 bytes
};

/* False when this isn't Hyprland (silently) or its event socket can't be reached. */
bool hypr_init(struct hypr *h);
void hypr_finish(struct hypr *h);

/* Every window, in a malloc'd array the caller frees; clears stale. False if asking failed. */
bool hypr_clients(struct hypr *h, struct hypr_client **out, size_t *count);

/* Runs a dispatcher, in Hyprland's Lua: `hl.dsp.focus({ workspace = 3 })`. */
void hypr_dispatch(const struct hypr *h, const char *lua);

/* Reads the events that have arrived, setting stale. Poll fd for POLLIN. False when the connection
 * is gone for good. */
bool hypr_dispatch_events(struct hypr *h);
