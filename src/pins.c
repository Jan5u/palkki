#define _GNU_SOURCE
#include "pins.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

constexpr char PINS_FILE[] = "pinned";

int pins_find(const struct pins *pins, const char *app_id) {
    return str_index(pins->ids, pins->count, app_id);
}

bool pins_add(struct pins *pins, const char *app_id) {
    if (app_id == nullptr || app_id[0] == '\0' || strchr(app_id, '\n') != nullptr) {
        return false;
    }
    if (pins_find(pins, app_id) >= 0) {
        return true;
    }
    return str_append(&pins->ids, &pins->count, app_id);
}

void pins_remove(struct pins *pins, const char *app_id) {
    int i = pins_find(pins, app_id);
    if (i < 0) {
        return;
    }
    free(pins->ids[i]);
    memmove(&pins->ids[i], &pins->ids[i + 1], (pins->count - (size_t)i - 1) * sizeof(*pins->ids));
    pins->count--;
}

void pins_move(struct pins *pins, size_t from, size_t to) {
    if (from >= pins->count || to >= pins->count || from == to) {
        return;
    }
    char *moved = pins->ids[from];
    if (from < to) {
        memmove(&pins->ids[from], &pins->ids[from + 1], (to - from) * sizeof(*pins->ids));
    } else {
        memmove(&pins->ids[to + 1], &pins->ids[to], (from - to) * sizeof(*pins->ids));
    }
    pins->ids[to] = moved;
}

void pins_free(struct pins *pins) { str_list_free(&pins->ids, &pins->count); }

void pins_load(struct pins *pins) {
    *pins = (struct pins){};
    char path[PATH_MAX];
    if (!state_file(PINS_FILE, path, false)) {
        return;
    }
    char **lines = nullptr;
    size_t count = 0;
    lines_load(path, &lines, &count); // nothing pinned yet: no file
    for (size_t i = 0; i < count; i++) {
        pins_add(pins, lines[i]); // drops duplicates
    }
    str_list_free(&lines, &count);
}

void pins_save(const struct pins *pins) {
    char path[PATH_MAX];
    if (state_file(PINS_FILE, path, true)) {
        lines_save(path, pins->ids, pins->count);
    }
}
