#define _GNU_SOURCE
#include "audio.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/raw.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <spa/utils/json.h>

#include "util.h"

constexpr int RETRY_SECONDS = 2;     // between attempts to reach PipeWire
constexpr double SETTLE_SECONDS = 1; // a new default's volume is being restored: not a change
constexpr size_t NAME_MAX_LEN = 512; // node names, and them as JSON

/* The default metadata's keys. WirePlumber owns default.audio.*, the devices in use; what the user
 * picks is written to default.configured.audio.*, and it follows if the device is there. */
static const char *const default_keys[2] = {"default.audio.sink", "default.audio.source"};
static const char *const configured_keys[2] = {"default.configured.audio.sink",
                                               "default.configured.audio.source"};

struct audio_remote {
    struct audio *a;
    struct audio_node *n;
    struct pw_proxy *proxy;
    struct spa_hook listener;
};

struct audio_route {
    uint32_t direction; // enum spa_direction
    int32_t device;     // matches a node's card.profile.device
    int32_t index;
    char *description;
};

/* A sound card. Its nodes' hardware volumes are set through its routes (ports). */
struct audio_card {
    struct audio *a;
    uint32_t id;
    struct pw_proxy *proxy;
    struct spa_hook listener;
    struct audio_route *routes;
    size_t route_count;
};

struct audio_pw {
    struct pw_loop *loop;
    struct pw_context *context;
    struct spa_source *retry_timer;
    bool retry; // the timer fired
    bool lost;  // the connection broke: torn down after the loop's callbacks are done
    struct pw_core *core;
    struct spa_hook core_listener;
    struct pw_registry *registry;
    struct spa_hook registry_listener;
    struct pw_proxy *metadata;
    uint32_t metadata_id;
    struct spa_hook metadata_listener;
    struct audio_card **cards;
    size_t card_count;
};

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Appends item to the pointer array *list; false if out of memory. */
static bool list_append(void ***list, size_t *count, void *item) {
    void **grown = realloc(*list, (*count + 1) * sizeof(**list));
    if (grown == nullptr) {
        return false;
    }
    *list = grown;
    grown[(*count)++] = item;
    return true;
}

static void list_remove(void **list, size_t *count, size_t i) {
    memmove(&list[i], &list[i + 1], (*count - i - 1) * sizeof(*list));
    (*count)--;
}

/* ---------- lookups ---------- */

static struct audio_node *find_node(const struct audio *a, uint32_t id) {
    for (size_t i = 0; i < a->node_count; i++) {
        if (a->nodes[i]->id == id) {
            return a->nodes[i];
        }
    }
    return nullptr;
}

static struct audio_card *find_card(const struct audio *a, uint32_t id) {
    for (size_t i = 0; i < a->pw->card_count; i++) {
        if (a->pw->cards[i]->id == id) {
            return a->pw->cards[i];
        }
    }
    return nullptr;
}

/* The active route a device node plays or records through, and its card; nullptr if it has none
 * (virtual devices, apps). */
static const struct audio_route *node_route(const struct audio *a, const struct audio_node *n,
                                            struct audio_card **card_out) {
    if (n->kind == AUDIO_APP || n->device_id == 0 || n->card_device < 0) {
        return nullptr;
    }
    struct audio_card *card = find_card(a, n->device_id);
    if (card == nullptr) {
        return nullptr;
    }
    uint32_t direction = n->kind == AUDIO_OUTPUT ? SPA_DIRECTION_OUTPUT : SPA_DIRECTION_INPUT;
    for (size_t i = 0; i < card->route_count; i++) {
        const struct audio_route *r = &card->routes[i];
        if (r->direction == direction && r->device == n->card_device) {
            if (card_out != nullptr) {
                *card_out = card;
            }
            return r;
        }
    }
    return nullptr;
}

bool audio_node_visible(const struct audio_node *n) { return n->channel_count > 0 && !n->plumbing; }

const struct audio_node *audio_node(const struct audio *a, uint32_t id) {
    const struct audio_node *n = find_node(a, id);
    return n != nullptr && audio_node_visible(n) ? n : nullptr;
}

const struct audio_node *audio_default(const struct audio *a, enum audio_kind kind) {
    if (kind == AUDIO_APP || a->default_name[kind] == nullptr) {
        return nullptr;
    }
    for (size_t i = 0; i < a->node_count; i++) {
        const struct audio_node *n = a->nodes[i];
        // a filter's sink may well be the default, so plumbing isn't looked at
        if (n->kind == kind && n->channel_count > 0 && n->name != nullptr &&
            strcmp(n->name, a->default_name[kind]) == 0) {
            return n;
        }
    }
    return nullptr;
}

const char *audio_port(const struct audio *a, const struct audio_node *n) {
    const struct audio_route *r = node_route(a, n, nullptr);
    return r != nullptr ? r->description : nullptr;
}

/* ---------- nodes ---------- */

static void on_node_info(void *data, const struct pw_node_info *info) {
    struct audio_remote *r = data;
    struct audio_node *n = r->n;
    if (!(info->change_mask & PW_NODE_CHANGE_MASK_PROPS) || info->props == nullptr) {
        return;
    }
    const struct spa_dict *d = info->props;
    replace_str(&n->name, spa_dict_lookup(d, PW_KEY_NODE_NAME));
    const char *label;
    if (n->kind == AUDIO_APP) {
        label = spa_dict_lookup(d, PW_KEY_APP_NAME);
        replace_str(&n->media, spa_dict_lookup(d, PW_KEY_MEDIA_NAME));
        replace_str(&n->binary, spa_dict_lookup(d, PW_KEY_APP_PROCESS_BINARY));
        // filters and loopbacks play into a device with a stream of their own
        n->plumbing = spa_dict_lookup(d, PW_KEY_NODE_LINK_GROUP) != nullptr;
    } else {
        label = spa_dict_lookup(d, PW_KEY_NODE_DESCRIPTION);
        const char *device = spa_dict_lookup(d, PW_KEY_DEVICE_ID);
        const char *card_device = spa_dict_lookup(d, "card.profile.device");
        n->device_id = device != nullptr ? (uint32_t)strtoul(device, nullptr, 10) : 0;
        n->card_device = card_device != nullptr ? (int32_t)strtol(card_device, nullptr, 10) : -1;
    }
    replace_str(&n->label, label != nullptr ? label : n->name);
    r->a->dirty = true;
}

static void node_update_volume(struct audio_node *n) {
    float max = 0;
    for (uint32_t i = 0; i < n->channel_count; i++) {
        max = fmaxf(max, n->channels[i]);
    }
    n->volume = cbrtf(max);
}

static void on_node_param(void *data, [[maybe_unused]] int seq, uint32_t id,
                          [[maybe_unused]] uint32_t index, [[maybe_unused]] uint32_t next,
                          const struct spa_pod *param) {
    struct audio_remote *r = data;
    struct audio_node *n = r->n;
    if (id != SPA_PARAM_Props || param == nullptr || !spa_pod_is_object(param)) {
        return;
    }
    const struct spa_pod_prop *vol = spa_pod_find_prop(param, nullptr, SPA_PROP_channelVolumes);
    if (vol == nullptr) {
        return; // a node has several Props; only the converter's has the volumes
    }
    float channels[SPA_AUDIO_MAX_CHANNELS];
    uint32_t count =
        spa_pod_copy_array(&vol->value, SPA_TYPE_Float, channels, SPA_AUDIO_MAX_CHANNELS);
    if (count == 0) {
        return;
    }
    float *copy = realloc(n->channels, count * sizeof(*copy));
    if (copy == nullptr) {
        return;
    }
    memcpy(copy, channels, count * sizeof(*copy));
    n->channels = copy;
    n->channel_count = count;
    node_update_volume(n);
    const struct spa_pod_prop *mute = spa_pod_find_prop(param, nullptr, SPA_PROP_mute);
    if (mute != nullptr) {
        spa_pod_get_bool(&mute->value, &n->mute);
    }
    r->a->dirty = true;
}

static const struct pw_node_events node_events = {
    PW_VERSION_NODE_EVENTS,
    .info = on_node_info,
    .param = on_node_param,
};

static void node_free(struct audio_node *n) {
    if (n->r != nullptr) {
        if (n->r->proxy != nullptr) {
            spa_hook_remove(&n->r->listener);
            pw_proxy_destroy(n->r->proxy);
        }
        free(n->r);
    }
    free(n->name);
    free(n->label);
    free(n->media);
    free(n->binary);
    free(n->channels);
    free(n);
}

static void node_add(struct audio *a, uint32_t id, enum audio_kind kind) {
    struct audio_node *n = calloc(1, sizeof(*n));
    struct audio_remote *r = calloc(1, sizeof(*r));
    if (n == nullptr || r == nullptr) {
        free(n);
        free(r);
        return;
    }
    *n = (struct audio_node){.id = id, .kind = kind, .card_device = -1, .r = r};
    *r = (struct audio_remote){.a = a, .n = n};
    r->proxy = pw_registry_bind(a->pw->registry, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0);
    if (r->proxy == nullptr) {
        node_free(n);
        return;
    }
    struct pw_node *node = (struct pw_node *)r->proxy;
    pw_node_add_listener(node, &r->listener, &node_events, r);
    if (!list_append((void ***)&a->nodes, &a->node_count, n)) {
        node_free(n);
        return;
    }
    pw_node_subscribe_params(node, (uint32_t[]){SPA_PARAM_Props}, 1);
}

/* ---------- sound cards ---------- */

static void on_card_param(void *data, [[maybe_unused]] int seq, uint32_t id,
                          [[maybe_unused]] uint32_t index, [[maybe_unused]] uint32_t next,
                          const struct spa_pod *param) {
    struct audio_card *card = data;
    int32_t route_index, device;
    uint32_t direction;
    const char *description = nullptr;
    if (id != SPA_PARAM_Route || param == nullptr ||
        spa_pod_parse_object(param, SPA_TYPE_OBJECT_ParamRoute, nullptr, SPA_PARAM_ROUTE_index,
                             SPA_POD_Int(&route_index), SPA_PARAM_ROUTE_direction,
                             SPA_POD_Id(&direction), SPA_PARAM_ROUTE_device, SPA_POD_Int(&device),
                             SPA_PARAM_ROUTE_description, SPA_POD_OPT_String(&description)) < 0) {
        return;
    }
    // One route is active per direction and device, so a newer one takes the old one's place. One
    // left over from a former profile does no harm: that profile's nodes are gone.
    struct audio_route *r = nullptr;
    for (size_t i = 0; i < card->route_count; i++) {
        if (card->routes[i].direction == direction && card->routes[i].device == device) {
            r = &card->routes[i];
        }
    }
    if (r == nullptr) {
        struct audio_route *grown =
            realloc(card->routes, (card->route_count + 1) * sizeof(*card->routes));
        if (grown == nullptr) {
            return;
        }
        card->routes = grown;
        r = &grown[card->route_count++];
        *r = (struct audio_route){.direction = direction, .device = device};
    }
    r->index = route_index;
    replace_str(&r->description, description);
    card->a->dirty = true;
}

static const struct pw_device_events card_events = {
    PW_VERSION_DEVICE_EVENTS,
    .param = on_card_param,
};

static void card_free(struct audio_card *card) {
    if (card->proxy != nullptr) {
        spa_hook_remove(&card->listener);
        pw_proxy_destroy(card->proxy);
    }
    for (size_t i = 0; i < card->route_count; i++) {
        free(card->routes[i].description);
    }
    free(card->routes);
    free(card);
}

static void card_add(struct audio *a, uint32_t id) {
    struct audio_card *card = calloc(1, sizeof(*card));
    if (card == nullptr) {
        return;
    }
    card->a = a;
    card->id = id;
    card->proxy =
        pw_registry_bind(a->pw->registry, id, PW_TYPE_INTERFACE_Device, PW_VERSION_DEVICE, 0);
    if (card->proxy == nullptr) {
        card_free(card);
        return;
    }
    struct pw_device *device = (struct pw_device *)card->proxy;
    pw_device_add_listener(device, &card->listener, &card_events, card);
    if (!list_append((void ***)&a->pw->cards, &a->pw->card_count, card)) {
        card_free(card);
        return;
    }
    pw_device_subscribe_params(device, (uint32_t[]){SPA_PARAM_Route}, 1);
}

/* ---------- default devices ---------- */

static int on_metadata_property(void *data, uint32_t subject, const char *key,
                                [[maybe_unused]] const char *type, const char *value) {
    struct audio *a = data;
    if (subject != PW_ID_CORE) {
        return 0;
    }
    for (int kind = AUDIO_OUTPUT; kind <= AUDIO_INPUT; kind++) {
        if (key != nullptr && strcmp(key, default_keys[kind]) != 0) {
            continue; // no key: all of them were cleared
        }
        char name[NAME_MAX_LEN];
        bool ok = key != nullptr && value != nullptr &&
                  spa_json_str_object_find(value, strlen(value), "name", name, sizeof(name)) > 0;
        replace_str(&a->default_name[kind], ok ? name : nullptr);
        a->dirty = true;
    }
    return 0;
}

static const struct pw_metadata_events metadata_events = {
    PW_VERSION_METADATA_EVENTS,
    .property = on_metadata_property,
};

static void metadata_drop(struct audio *a) {
    struct audio_pw *pw = a->pw;
    if (pw->metadata != nullptr) {
        spa_hook_remove(&pw->metadata_listener);
        pw_proxy_destroy(pw->metadata);
        pw->metadata = nullptr;
    }
    replace_str(&a->default_name[AUDIO_OUTPUT], nullptr);
    replace_str(&a->default_name[AUDIO_INPUT], nullptr);
    a->dirty = true;
}

/* ---------- the connection ---------- */

static void on_global(void *data, uint32_t id, [[maybe_unused]] uint32_t permissions,
                      const char *type, [[maybe_unused]] uint32_t version,
                      const struct spa_dict *props) {
    struct audio *a = data;
    struct audio_pw *pw = a->pw;
    if (props == nullptr) {
        return;
    }
    const char *class = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
    if (strcmp(type, PW_TYPE_INTERFACE_Node) == 0 && class != nullptr) {
        if (strcmp(class, "Audio/Sink") == 0 || strcmp(class, "Audio/Sink/Virtual") == 0 ||
            strcmp(class, "Audio/Duplex") == 0) {
            node_add(a, id, AUDIO_OUTPUT);
        } else if (strcmp(class, "Audio/Source") == 0 ||
                   strcmp(class, "Audio/Source/Virtual") == 0) {
            node_add(a, id, AUDIO_INPUT);
        } else if (strcmp(class, "Stream/Output/Audio") == 0) {
            node_add(a, id, AUDIO_APP);
        }
    } else if (strcmp(type, PW_TYPE_INTERFACE_Device) == 0 && class != nullptr &&
               strcmp(class, "Audio/Device") == 0) {
        card_add(a, id);
    } else if (strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0 && pw->metadata == nullptr) {
        const char *name = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
        if (name == nullptr || strcmp(name, "default") != 0) {
            return;
        }
        pw->metadata = pw_registry_bind(pw->registry, id, type, PW_VERSION_METADATA, 0);
        if (pw->metadata != nullptr) {
            pw->metadata_id = id;
            pw_metadata_add_listener((struct pw_metadata *)pw->metadata, &pw->metadata_listener,
                                     &metadata_events, a);
        }
    }
}

static void on_global_remove(void *data, uint32_t id) {
    struct audio *a = data;
    struct audio_pw *pw = a->pw;
    if (pw->metadata != nullptr && pw->metadata_id == id) {
        metadata_drop(a); // WirePlumber stopped
        return;
    }
    for (size_t i = 0; i < a->node_count; i++) {
        if (a->nodes[i]->id == id) {
            node_free(a->nodes[i]);
            list_remove((void **)a->nodes, &a->node_count, i);
            a->dirty = true;
            return;
        }
    }
    for (size_t i = 0; i < pw->card_count; i++) {
        if (pw->cards[i]->id == id) {
            card_free(pw->cards[i]);
            list_remove((void **)pw->cards, &pw->card_count, i);
            a->dirty = true;
            return;
        }
    }
}

static const struct pw_registry_events registry_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_global,
    .global_remove = on_global_remove,
};

static void on_core_error(void *data, uint32_t id, [[maybe_unused]] int seq, int res,
                          [[maybe_unused]] const char *message) {
    struct audio *a = data;
    // errors about other objects are requests that came too late for something just gone
    if (id == PW_ID_CORE && res == -EPIPE) {
        a->pw->lost = true;
    }
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .error = on_core_error,
};

static void on_retry_timer(void *data, [[maybe_unused]] uint64_t expirations) {
    struct audio *a = data;
    a->pw->retry = true;
}

static void pw_drop(struct audio *a) {
    struct audio_pw *pw = a->pw;
    pw->lost = false;
    for (size_t i = 0; i < a->node_count; i++) {
        node_free(a->nodes[i]);
    }
    free(a->nodes);
    a->nodes = nullptr;
    a->node_count = 0;
    for (size_t i = 0; i < pw->card_count; i++) {
        card_free(pw->cards[i]);
    }
    free(pw->cards);
    pw->cards = nullptr;
    pw->card_count = 0;
    metadata_drop(a);
    if (pw->registry != nullptr) {
        spa_hook_remove(&pw->registry_listener);
        pw_proxy_destroy((struct pw_proxy *)pw->registry);
        pw->registry = nullptr;
    }
    if (pw->core != nullptr) {
        spa_hook_remove(&pw->core_listener);
        pw_core_disconnect(pw->core);
        pw->core = nullptr;
    }
}

/* Connects to PipeWire, or arms the timer to try again. */
static void pw_connect(struct audio *a) {
    struct audio_pw *pw = a->pw;
    pw->retry = false;
    pw->core = pw_context_connect(pw->context,
                                  pw_properties_new(PW_KEY_MEDIA_CATEGORY, "Manager", nullptr), 0);
    if (pw->core != nullptr) {
        pw_core_add_listener(pw->core, &pw->core_listener, &core_events, a);
        pw->registry = pw_core_get_registry(pw->core, PW_VERSION_REGISTRY, 0);
        if (pw->registry != nullptr) {
            pw_registry_add_listener(pw->registry, &pw->registry_listener, &registry_events, a);
            return;
        }
        pw_drop(a);
    }
    pw_loop_update_timer(pw->loop, pw->retry_timer, &(struct timespec){.tv_sec = RETRY_SECONDS},
                         nullptr, false);
}

bool audio_init(struct audio *a, const struct audio_listener *listener, void *data) {
    *a = (struct audio){.listener = listener, .data = data};
    struct audio_pw *pw = calloc(1, sizeof(*pw));
    if (pw == nullptr) {
        return false;
    }
    a->pw = pw;
    pw_init(nullptr, nullptr);
    pw->loop = pw_loop_new(nullptr);
    if (pw->loop != nullptr) {
        pw_loop_enter(pw->loop);
        // palkki only controls: no realtime thread setup (which asks rtkit over D-Bus), and none
        // of the modules for streams and nodes of its own
        pw->context = pw_context_new(
            pw->loop,
            pw_properties_new(PW_KEY_APP_NAME, "palkki", "module.rt", "false", "module.adapter",
                              "false", "module.client-node", "false", "module.client-device",
                              "false", "module.session-manager", "false", nullptr),
            0);
        pw->retry_timer = pw_loop_add_timer(pw->loop, on_retry_timer, a);
    }
    if (pw->context == nullptr || pw->retry_timer == nullptr) {
        fprintf(stderr, "palkki: can't set up libpipewire, audio disabled\n");
        audio_finish(a);
        return false;
    }
    pw_connect(a);
    if (pw->core == nullptr) {
        fprintf(stderr, "palkki: PipeWire isn't running; waiting for it\n");
    }
    return true;
}

void audio_finish(struct audio *a) {
    struct audio_pw *pw = a->pw;
    pw_drop(a);
    if (pw->loop != nullptr) {
        if (pw->retry_timer != nullptr) {
            pw_loop_destroy_source(pw->loop, pw->retry_timer);
        }
        if (pw->context != nullptr) {
            pw_context_destroy(pw->context);
        }
        pw_loop_leave(pw->loop);
        pw_loop_destroy(pw->loop);
    }
    free(pw);
    pw_deinit();
    *a = (struct audio){};
}

int audio_fd(struct audio *a) { return pw_loop_get_fd(a->pw->loop); }

/* Tells the listener if the default device of this kind changed its level since last time. */
static void check_level(struct audio *a, enum audio_kind kind) {
    const struct audio_node *n = audio_default(a, kind);
    typeof(a->shown[0]) *last = &a->shown[kind];
    if (n == nullptr) {
        last->id = 0;
        return;
    }
    int percent = audio_percent(n);
    double now = now_seconds();
    bool changed = n->mute != last->mute || (kind == AUDIO_OUTPUT && percent != last->percent);
    if (n->id != last->id) {
        last->id = n->id;
        last->since = now;
        changed = false;
    }
    last->percent = percent;
    last->mute = n->mute;
    if (changed && now - last->since > SETTLE_SECONDS) {
        a->listener->level(a->data, kind);
    }
}

void audio_dispatch(struct audio *a) {
    struct audio_pw *pw = a->pw;
    pw_loop_iterate(pw->loop, 0);
    // proxies can't be destroyed from their own callbacks, so reconnecting waits until here
    if (pw->lost) {
        pw_drop(a);
        pw_connect(a);
    } else if (pw->retry) {
        pw_connect(a);
    }
    if (a->dirty) {
        a->dirty = false;
        a->listener->changed(a->data);
        check_level(a, AUDIO_OUTPUT);
        check_level(a, AUDIO_INPUT);
    }
}

/* ---------- changing things ---------- */

/*
 * Sends n's channel volumes and mute. A sound card's device takes them through the card's route:
 * that sets the hardware mixer, and `save` has WirePlumber remember them for the port. Set on the
 * node itself they would be a software volume on top, forgotten by the next session.
 */
static void node_send(struct audio *a, struct audio_node *n) {
    uint8_t buffer[2048];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    struct audio_card *card = nullptr;
    const struct audio_route *route = node_route(a, n, &card);
    struct spa_pod_frame f;
    if (route != nullptr) {
        spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route);
        spa_pod_builder_add(&b, SPA_PARAM_ROUTE_index, SPA_POD_Int(route->index),
                            SPA_PARAM_ROUTE_device, SPA_POD_Int(route->device), 0);
        spa_pod_builder_prop(&b, SPA_PARAM_ROUTE_props, 0);
    }
    const struct spa_pod *pod = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_Props, route != nullptr ? SPA_PARAM_Route : SPA_PARAM_Props,
        SPA_PROP_mute, SPA_POD_Bool(n->mute), SPA_PROP_channelVolumes,
        SPA_POD_Array(sizeof(float), SPA_TYPE_Float, n->channel_count, n->channels));
    if (route != nullptr) {
        spa_pod_builder_add(&b, SPA_PARAM_ROUTE_save, SPA_POD_Bool(true), 0);
        pod = spa_pod_builder_pop(&b, &f);
    }
    if (pod == nullptr) {
        return;
    }
    if (route != nullptr) {
        pw_device_set_param((struct pw_device *)card->proxy, SPA_PARAM_Route, 0, pod);
    } else {
        pw_node_set_param((struct pw_node *)n->r->proxy, SPA_PARAM_Props, 0, pod);
    }
    a->dirty = true; // shown right away; PipeWire's own report follows
}

void audio_set_volume(struct audio *a, uint32_t id, float volume) {
    struct audio_node *n = find_node(a, id);
    if (n == nullptr || n->channel_count == 0) {
        return;
    }
    volume = volume < 0 ? 0 : volume > 1 ? 1 : volume;
    float target = volume * volume * volume;
    float old = n->volume * n->volume * n->volume;
    if (volume > n->volume) {
        n->mute = false;
    }
    for (uint32_t i = 0; i < n->channel_count; i++) {
        n->channels[i] = old > 0 ? n->channels[i] * (target / old) : target;
    }
    node_update_volume(n);
    node_send(a, n);
}

void audio_step(struct audio *a, uint32_t id, int percent) {
    struct audio_node *n = find_node(a, id);
    if (n == nullptr || n->channel_count == 0) {
        return;
    }
    int now = audio_percent(n);
    if (percent > 0 && now >= 100) {
        audio_set_mute(a, id, false);
        return;
    }
    audio_set_volume(a, id, (float)(now + percent) / 100);
}

void audio_set_mute(struct audio *a, uint32_t id, bool mute) {
    struct audio_node *n = find_node(a, id);
    if (n == nullptr || n->channel_count == 0 || n->mute == mute) {
        return;
    }
    n->mute = mute;
    node_send(a, n);
}

void audio_set_default(struct audio *a, uint32_t id) {
    const struct audio_node *n = find_node(a, id);
    if (n == nullptr || n->kind == AUDIO_APP || n->name == nullptr || a->pw->metadata == nullptr) {
        return;
    }
    char name[NAME_MAX_LEN], json[NAME_MAX_LEN + 16];
    if (spa_json_encode_string(name, sizeof(name), n->name) >= (int)sizeof(name)) {
        return;
    }
    snprintf(json, sizeof(json), "{\"name\":%s}", name);
    pw_metadata_set_property((struct pw_metadata *)a->pw->metadata, PW_ID_CORE,
                             configured_keys[n->kind], "Spa:String:JSON", json);
}
