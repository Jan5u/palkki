#define _GNU_SOURCE
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool path_fmt(char out[PATH_MAX], const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, PATH_MAX, fmt, ap);
    va_end(ap);
    return n >= 0 && n < PATH_MAX;
}

bool is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

void replace_str(char **dst, const char *src) {
    free(*dst);
    *dst = src != nullptr ? strdup(src) : nullptr;
}

void str_lower(char *s) {
    for (; *s != '\0'; s++) {
        *s = (char)tolower((unsigned char)*s);
    }
}

int str_index(char *const *list, size_t count, const char *s) {
    for (size_t i = 0; s != nullptr && i < count; i++) {
        if (strcmp(list[i], s) == 0) {
            return (int)i;
        }
    }
    return -1;
}

bool str_append(char ***list, size_t *count, const char *s) {
    char *dup = strdup(s);
    if (dup == nullptr) {
        return false;
    }
    char **grown = realloc(*list, (*count + 1) * sizeof(**list));
    if (grown == nullptr) {
        free(dup);
        return false;
    }
    *list = grown;
    grown[(*count)++] = dup;
    return true;
}

void str_list_free(char ***list, size_t *count) {
    for (size_t i = 0; i < *count; i++) {
        free((*list)[i]);
    }
    free(*list);
    *list = nullptr;
    *count = 0;
}

bool state_file(const char *name, char out[PATH_MAX], bool create_dir) {
    const char *state = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    char dir[PATH_MAX];
    if (state != nullptr && state[0] == '/') {
        if (!path_fmt(dir, "%s/palkki", state)) {
            return false;
        }
    } else if (home != nullptr && home[0] != '\0') {
        if (!path_fmt(dir, "%s/.local/state/palkki", home)) {
            return false;
        }
    } else {
        return false;
    }
    if (create_dir && !is_dir(dir)) {
        // every missing parent: ~/.local/state may not exist yet
        for (char *s = dir + 1; *s != '\0'; s++) {
            if (*s == '/') {
                *s = '\0';
                mkdir(dir, 0755);
                *s = '/';
            }
        }
        if (mkdir(dir, 0755) < 0 && errno != EEXIST) {
            fprintf(stderr, "palkki: mkdir %s: %s\n", dir, strerror(errno));
            return false;
        }
    }
    return path_fmt(out, "%s/%s", dir, name);
}

void lines_load(const char *path, char ***list, size_t *count) {
    FILE *f = fopen(path, "r");
    if (f == nullptr) {
        return;
    }
    char *line = nullptr;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] != '\0') {
            str_append(list, count, line);
        }
    }
    free(line);
    fclose(f);
}

bool lines_save(const char *path, char *const *list, size_t count) {
    char tmp[PATH_MAX];
    if (!path_fmt(tmp, "%s.tmp", path)) {
        return false;
    }
    FILE *f = fopen(tmp, "w");
    if (f == nullptr) {
        fprintf(stderr, "palkki: %s: %s\n", tmp, strerror(errno));
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        fprintf(f, "%s\n", list[i]);
    }
    if (fclose(f) != 0 || rename(tmp, path) < 0) {
        fprintf(stderr, "palkki: saving %s: %s\n", path, strerror(errno));
        unlink(tmp);
        return false;
    }
    return true;
}
