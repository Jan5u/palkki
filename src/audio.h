#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Sound through PipeWire (libpipewire): the output and input devices, the apps playing sound,
 * their volumes and mutes, and the default devices. WirePlumber, the session manager, picks the
 * defaults and remembers volumes, so palkki asks for changes the way WirePlumber expects them.
 *
 * Volumes here are 0-1 on the cubic scale wpctl and pavucontrol show, and may be above 1 when
 * something else amplified them. palkki itself never sets more than 1.
 */

enum audio_kind {
    AUDIO_OUTPUT, // a sink
    AUDIO_INPUT,  // a source
    AUDIO_APP,    // a playback stream
};

struct audio_remote; // a node's libpipewire proxy (audio.c)

/* A device or an app's stream. Its id is PipeWire's: never 0, but reused once it is gone. */
struct audio_node {
    uint32_t id;
    enum audio_kind kind;
    char *name;   // node.name, what the default devices are known by
    char *label;  // the device's description, or the app's name; may be nullptr
    char *media;  // an app's: what it plays (a tab's title); may be nullptr
    char *binary; // an app's: its executable, as good an app id as there is; may be nullptr
    bool mute;
    float volume; // the loudest channel's

    float *channels; // linear, as PipeWire has them; nullptr until they are known
    uint32_t channel_count;
    uint32_t device_id;     // the sound card's device object, 0 for none
    int32_t card_device;    // which of the card's devices it is; -1 for none
    bool plumbing;          // one end of a filter or loopback, not an app: not to be listed
    struct audio_remote *r; // libpipewire's side of it
};

struct audio_listener {
    void (*changed)(void *data); // devices, apps, volumes, or PipeWire came or went
    /* The default output's volume or mute changed, or the default input's mute. Not called for
     * another device becoming the default, nor for its volume being restored right after. */
    void (*level)(void *data, enum audio_kind kind);
};

struct audio_pw; // the connection (audio.c)

struct audio {
    const struct audio_listener *listener;
    void *data;
    struct audio_pw *pw;
    struct audio_node **nodes; // in the order they appeared
    size_t node_count;
    char *default_name[2]; // node.name of the default output and input, or nullptr
    bool dirty;            // something changed since `changed` was last called
    struct {
        uint32_t id; // the default device at the last `changed`, 0 for none
        int percent;
        bool mute;
        double since; // when it became the default (CLOCK_MONOTONIC seconds)
    } shown[2];
};

/* False if libpipewire can't be set up. PipeWire not running is fine: it is waited for. */
bool audio_init(struct audio *a, const struct audio_listener *listener, void *data);
void audio_finish(struct audio *a);

/* Poll integration: readable when audio_dispatch has work, timers and pending writes included.
 * audio_dispatch must also run once after other calls here and before poll. */
int audio_fd(struct audio *a);
void audio_dispatch(struct audio *a);

/* The default output or input, or nullptr if there is none (or its volume isn't known yet). */
const struct audio_node *audio_default(const struct audio *a, enum audio_kind kind);
/* The node with this id if it can be shown, else nullptr. */
const struct audio_node *audio_node(const struct audio *a, uint32_t id);
/* Whether the node is one to list: its volume is known and it isn't a filter's plumbing. */
bool audio_node_visible(const struct audio_node *n);
/* The active port of the node's card ("Headphones"), or nullptr. */
const char *audio_port(const struct audio *a, const struct audio_node *n);

static inline int audio_percent(const struct audio_node *n) {
    return (int)(n->volume * 100 + 0.5f);
}

/* Sets the volume, at most 1, keeping the channels' balance. Raising it also unmutes. */
void audio_set_volume(struct audio *a, uint32_t id, float volume);
/* Changes it by percent points. A volume already above 100% isn't pulled down by raising it. */
void audio_step(struct audio *a, uint32_t id, int percent);
void audio_set_mute(struct audio *a, uint32_t id, bool mute);
/* Makes a device the default output or input; WirePlumber moves the apps over and remembers it. */
void audio_set_default(struct audio *a, uint32_t id);
