#pragma once

#include <stddef.h>

/*
 * An app's .desktop file: its Desktop Actions (the "New Window", "New Private Window" shown in a
 * window button's right-click menu) and its own Exec (a pinned app's button), and launching them.
 */

struct app_action {
    char *name; // localized for LC_MESSAGES / LANG when the file has it
    char *exec; // the Exec line, unescaped but with field codes still in it
};

struct app_actions {
    struct app_action *items; // in the order of the entry's Actions= key
    size_t count;
    char *exec;         // the entry's own Exec (starts the app); nullptr if none
    char *desktop_path; // for %k; nullptr if the app has no .desktop file
    char *app_name;     // the entry's Name, for %c
    char *icon;         // the entry's Icon, for %i
};

/* The actions of the app with this app id; an app without a .desktop file or actions has none. */
void app_actions_load(const char *app_id, struct app_actions *out);
void app_actions_free(struct app_actions *actions);

/* Starts the app itself, by its entry's Exec. False if it has none or it can't start. */
bool app_launch(const struct app_actions *actions);

/* Runs an action's Exec in its own session, detached from palkki. False if it can't start. */
bool app_action_launch(const struct app_actions *actions, size_t index);

/* Runs argv (argv[0] looked up in PATH) in its own session, detached from palkki. */
bool spawn_detached(char *const argv[]);
