#define _GNU_SOURCE
#include "apps.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "icons.h"

constexpr size_t MAX_ACTIONS = 32;
constexpr size_t MAX_ARGS = 128;

/* ---------- .desktop parsing ---------- */

/* A localized key's value wins over the plain one by how closely its locale matches. */
struct loc_value {
    char *value;
    int rank; // 0: none yet, 1: plain key, 2: Name[ll], 3: Name[ll_CC]
};

/* The message locale as ll and ll_CC, without .encoding or @modifier ("C"/"POSIX": none). */
static void message_locale(char lang[16], char lang_country[16]) {
    lang[0] = lang_country[0] = '\0';
    const char *vars[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
    const char *loc = nullptr;
    for (size_t i = 0; i < sizeof(vars) / sizeof(vars[0]) && loc == nullptr; i++) {
        const char *v = getenv(vars[i]);
        loc = v != nullptr && v[0] != '\0' ? v : nullptr;
    }
    if (loc == nullptr || strcmp(loc, "C") == 0 || strncmp(loc, "C.", 2) == 0 ||
        strcmp(loc, "POSIX") == 0) {
        return;
    }
    size_t cc = strcspn(loc, ".@");
    size_t ll = strcspn(loc, "_.@");
    if (cc >= 16 || ll >= 16) {
        return;
    }
    snprintf(lang_country, 16, "%.*s", (int)cc, loc);
    snprintf(lang, 16, "%.*s", (int)ll, loc);
}

/* Desktop entry string escapes: \s \n \t \r \\ . */
static char *unescape(const char *s) {
    char *out = malloc(strlen(s) + 1);
    if (out == nullptr) {
        return nullptr;
    }
    char *o = out;
    for (; *s != '\0'; s++) {
        if (*s != '\\' || s[1] == '\0') {
            *o++ = *s;
            continue;
        }
        s++;
        switch (*s) {
        case 's': *o++ = ' '; break;
        case 'n': *o++ = '\n'; break;
        case 't': *o++ = '\t'; break;
        case 'r': *o++ = '\r'; break;
        default: *o++ = *s; break; // "\\", and others kept as the character
        }
    }
    *o = '\0';
    return out;
}

/* Offers key=value for a localizable key: kept if its locale matches better than the last. */
static void offer_localized(struct loc_value *v, const char *key, const char *line,
                            const char *lang, const char *lang_country) {
    size_t klen = strlen(key);
    if (strncmp(line, key, klen) != 0) {
        return;
    }
    const char *rest = line + klen;
    int rank = 0;
    if (*rest == '=') {
        rank = 1;
    } else if (*rest == '[') {
        const char *end = strchr(rest, ']');
        if (end == nullptr || end[1] != '=') {
            return;
        }
        size_t n = (size_t)(end - rest - 1);
        if (lang_country[0] != '\0' && n == strlen(lang_country) &&
            strncmp(rest + 1, lang_country, n) == 0 && strcmp(lang_country, lang) != 0) {
            rank = 3;
        } else if (lang[0] != '\0' && n == strlen(lang) && strncmp(rest + 1, lang, n) == 0) {
            rank = 2;
        } else {
            return;
        }
        rest = end + 1;
    } else {
        return;
    }
    if (rank <= v->rank) {
        return;
    }
    char *value = unescape(rest + 1);
    if (value != nullptr) {
        free(v->value);
        v->value = value;
        v->rank = rank;
    }
}

struct parsed_action {
    char id[256];
    struct loc_value name;
    char *exec;
};

void app_actions_load(const char *app_id, struct app_actions *out) {
    *out = (struct app_actions){};
    char path[PATH_MAX];
    if (!desktop_file_for_app(app_id, path, sizeof(path))) {
        return;
    }
    FILE *f = fopen(path, "r");
    if (f == nullptr) {
        return;
    }
    char lang[16], lang_country[16];
    message_locale(lang, lang_country);

    char *action_ids = nullptr; // the entry's Actions= value
    struct loc_value app_name = {};
    char *icon = nullptr;
    char *entry_exec = nullptr;
    struct parsed_action sections[MAX_ACTIONS] = {};
    size_t section_count = 0;
    struct parsed_action *cur = nullptr; // the [Desktop Action ...] being read
    bool in_entry = false;

    char *line = nullptr;
    size_t cap = 0;
    ssize_t len;
    while ((len = getline(&line, &cap, f)) > 0) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '[') {
            in_entry = strcmp(line, "[Desktop Entry]") == 0;
            cur = nullptr;
            const char prefix[] = "[Desktop Action ";
            size_t n = strlen(line);
            if (strncmp(line, prefix, sizeof(prefix) - 1) == 0 && line[n - 1] == ']' &&
                section_count < MAX_ACTIONS) {
                cur = &sections[section_count++];
                snprintf(cur->id, sizeof(cur->id), "%.*s", (int)(n - sizeof(prefix)),
                         line + sizeof(prefix) - 1);
            }
            continue;
        }
        if (in_entry) {
            if (strncmp(line, "Actions=", 8) == 0) {
                free(action_ids);
                action_ids = strdup(line + 8);
            } else if (strncmp(line, "Icon=", 5) == 0) {
                free(icon);
                icon = unescape(line + 5);
            } else if (strncmp(line, "Exec=", 5) == 0) {
                free(entry_exec);
                entry_exec = unescape(line + 5);
            } else {
                offer_localized(&app_name, "Name", line, lang, lang_country);
            }
        } else if (cur != nullptr) {
            if (strncmp(line, "Exec=", 5) == 0) {
                free(cur->exec);
                cur->exec = unescape(line + 5);
            } else {
                offer_localized(&cur->name, "Name", line, lang, lang_country);
            }
        }
    }
    free(line);
    fclose(f);

    out->desktop_path = strdup(path);
    out->app_name = app_name.value;
    out->icon = icon;
    out->exec = entry_exec;
    if (action_ids != nullptr) {
        out->items = calloc(MAX_ACTIONS, sizeof(*out->items));
    }
    // listed in Actions= order; an action without a Name or Exec is skipped
    char *save = nullptr;
    for (char *id = action_ids != nullptr && out->items != nullptr ? strtok_r(action_ids, ";", &save)
                                                                   : nullptr;
         id != nullptr && out->count < MAX_ACTIONS; id = strtok_r(nullptr, ";", &save)) {
        for (size_t i = 0; i < section_count; i++) {
            struct parsed_action *a = &sections[i];
            if (strcmp(a->id, id) != 0 || a->name.value == nullptr || a->exec == nullptr) {
                continue;
            }
            out->items[out->count++] = (struct app_action){.name = a->name.value, .exec = a->exec};
            a->name.value = nullptr; // moved
            a->exec = nullptr;
            break;
        }
    }
    for (size_t i = 0; i < section_count; i++) {
        free(sections[i].name.value);
        free(sections[i].exec);
    }
    free(action_ids);
}

void app_actions_free(struct app_actions *actions) {
    for (size_t i = 0; i < actions->count; i++) {
        free(actions->items[i].name);
        free(actions->items[i].exec);
    }
    free(actions->items);
    free(actions->desktop_path);
    free(actions->app_name);
    free(actions->icon);
    free(actions->exec);
    *actions = (struct app_actions){};
}

/* ---------- Exec ---------- */

struct argv_builder {
    char *args[MAX_ARGS + 1];
    size_t count;
    bool overflow;
};

static void argv_push(struct argv_builder *b, char *arg) {
    if (arg == nullptr || b->count >= MAX_ARGS) {
        b->overflow = true;
        free(arg);
        return;
    }
    b->args[b->count++] = arg;
}

static void argv_free(struct argv_builder *b) {
    for (size_t i = 0; i < b->count; i++) {
        free(b->args[i]);
    }
}

/* Appends s to the growing buffer. */
static bool append(char **buf, size_t *len, size_t *cap, const char *s, size_t n) {
    if (*len + n + 1 > *cap) {
        size_t c = (*cap == 0 ? 64 : *cap * 2) + n;
        char *nb = realloc(*buf, c);
        if (nb == nullptr) {
            return false;
        }
        *buf = nb;
        *cap = c;
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = '\0';
    return true;
}

/*
 * Splits an Exec line into arguments as the Desktop Entry spec says: whitespace separates
 * them, "..." quotes (with \" \` \$ \\ escapes inside). Field codes: %i becomes `--icon <Icon>`,
 * %c the app's name, %k the .desktop file, %% a %; the file and URL ones (%f %F %u %U and the
 * deprecated ones) become nothing, since the menu opens no files, and an unquoted argument left
 * empty by them is dropped.
 */
static bool exec_split(const struct app_actions *a, const char *exec, struct argv_builder *b) {
    const char *s = exec;
    while (*s != '\0') {
        while (*s == ' ' || *s == '\t') {
            s++;
        }
        if (*s == '\0') {
            break;
        }
        char *arg = nullptr;
        size_t len = 0, cap = 0;
        bool quoted = false, ok = true;
        if (strncmp(s, "%i", 2) == 0 && (s[2] == '\0' || s[2] == ' ' || s[2] == '\t')) {
            if (a->icon != nullptr && a->icon[0] != '\0') {
                argv_push(b, strdup("--icon"));
                argv_push(b, strdup(a->icon));
            }
            s += 2;
            continue;
        }
        while (ok && *s != '\0' && (quoted || (*s != ' ' && *s != '\t'))) {
            if (*s == '"') {
                quoted = !quoted;
                ok = append(&arg, &len, &cap, "", 0); // a "" argument still counts
                s++;
                continue;
            }
            if (quoted && *s == '\\' && s[1] != '\0' && strchr("\"`$\\", s[1]) != nullptr) {
                ok = append(&arg, &len, &cap, s + 1, 1);
                s += 2;
                continue;
            }
            if (!quoted && *s == '%' && s[1] != '\0') {
                const char *v = nullptr;
                switch (s[1]) {
                case '%': v = "%"; break;
                case 'c': v = a->app_name; break;
                case 'k': v = a->desktop_path; break;
                default: break; // %f %F %u %U ...: nothing
                }
                if (v != nullptr) {
                    ok = append(&arg, &len, &cap, v, strlen(v));
                }
                s += 2;
                continue;
            }
            ok = append(&arg, &len, &cap, s, 1);
            s++;
        }
        if (!ok || quoted) {
            free(arg);
            return false; // out of memory, or an unclosed quote
        }
        if (arg == nullptr) {
            continue; // nothing but field codes that expand to nothing
        }
        argv_push(b, arg);
    }
    return b->count > 0 && !b->overflow;
}

static bool launch_exec(const struct app_actions *actions, const char *exec) {
    struct argv_builder b = {};
    if (!exec_split(actions, exec, &b)) {
        fprintf(stderr, "palkki: can't run \"%s\"\n", exec);
        argv_free(&b);
        return false;
    }
    b.args[b.count] = nullptr;
    bool ok = spawn_detached(b.args);
    argv_free(&b);
    return ok;
}

bool spawn_detached(char *const argv[]) {
    // Fork twice so the app is not palkki's child (no zombie to reap, and it outlives palkki),
    // in its own session.
    pid_t pid = fork();
    if (pid < 0) {
        perror("palkki: fork");
        return false;
    }
    if (pid == 0) {
        setsid();
        if (fork() == 0) {
            sigset_t none;
            sigemptyset(&none);
            sigprocmask(SIG_SETMASK, &none, nullptr);
            signal(SIGPIPE, SIG_DFL);
            closefrom(3);
            const char *home = getenv("HOME");
            if (home == nullptr || chdir(home) != 0) {
                (void)chdir("/");
            }
            execvp(argv[0], argv);
            fprintf(stderr, "palkki: can't run %s: ", argv[0]);
            perror(nullptr);
            _exit(127);
        }
        _exit(0);
    }
    while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
    }
    return true;
}

bool app_launch(const struct app_actions *actions) {
    return actions->exec != nullptr && launch_exec(actions, actions->exec);
}

bool app_action_launch(const struct app_actions *actions, size_t index) {
    return index < actions->count && launch_exec(actions, actions->items[index].exec);
}
