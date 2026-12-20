#pragma once

#include <stddef.h>

/*
 * Apps pinned to the bar, by app id, leftmost first. Saved in $XDG_STATE_HOME/palkki/pinned
 * (default ~/.local/state/palkki/pinned), one app id per line.
 */
struct pins {
    char **ids;
    size_t count;
};

void pins_load(struct pins *pins);
void pins_free(struct pins *pins);
void pins_save(const struct pins *pins);

/* Index of app_id in pins, or -1. */
int pins_find(const struct pins *pins, const char *app_id);
/* Appends app_id (at the right end of the pinned apps). */
bool pins_add(struct pins *pins, const char *app_id);
void pins_remove(struct pins *pins, const char *app_id);
/* Moves the pin at index from to index to, shifting the ones between. */
void pins_move(struct pins *pins, size_t from, size_t to);
