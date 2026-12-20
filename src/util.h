#pragma once

#include <limits.h>
#include <stddef.h>
#include <wayland-util.h>

/* Small helpers shared by palkki's modules: paths, strings, and the files in its state dir. */

/* snprintf into a PATH_MAX buffer; false if the path didn't fit. */
[[gnu::format(printf, 2, 3)]] bool path_fmt(char out[PATH_MAX], const char *fmt, ...);

bool is_dir(const char *path);

/* Frees *dst and puts a copy of src (nullptr: nothing) in its place. */
void replace_str(char **dst, const char *src);

/* Lowercases s in place. */
void str_lower(char *s);

/* Index of s in list, or -1. A nullptr s is in no list. */
int str_index(char *const *list, size_t count, const char *s);

/* Appends a copy of s to *list. False if out of memory (then *list is unchanged). */
bool str_append(char ***list, size_t *count, const char *s);

void str_list_free(char ***list, size_t *count);

/*
 * $XDG_STATE_HOME/palkki/<name> (default ~/.local/state/palkki/<name>). With create_dir, the
 * directory and its missing parents are made. False if neither XDG_STATE_HOME (absolute) nor
 * HOME is set, or the directory can't be made.
 */
bool state_file(const char *name, char out[PATH_MAX], bool create_dir);

/* The file's non-empty lines, appended to *list. A missing file adds nothing. */
void lines_load(const char *path, char ***list, size_t *count);

/* Writes one line per string, through a temporary file renamed over path. */
bool lines_save(const char *path, char *const *list, size_t count);

/* Moves link next to other in its wl_list: just before it, or just after it if after. */
static inline void list_move_beside(struct wl_list *link, struct wl_list *other, bool after) {
    if (link == other) {
        return;
    }
    wl_list_remove(link);
    wl_list_insert(after ? other : other->prev, link);
}
