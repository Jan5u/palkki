#define _GNU_SOURCE
#include "calendar.h"

#include <langinfo.h>
#include <stdint.h>
#include <time.h>

int calendar_first_weekday(void) {
    // glibc: _NL_TIME_WEEK_1STDAY is a date naming the day "1" counts from (19971130, a Sunday,
    // or 19971201, a Monday), _NL_TIME_FIRST_WEEKDAY the 1-based first weekday counted from it
    union {
        const char *s;
        uintptr_t word;
    } week_1stday = {.s = nl_langinfo(_NL_TIME_WEEK_1STDAY)};
    int first = *nl_langinfo(_NL_TIME_FIRST_WEEKDAY);
    int base;
    if ((uint32_t)week_1stday.word == 19971130) {
        base = 0;
    } else if ((uint32_t)week_1stday.word == 19971201) {
        base = 1;
    } else {
        return 1;
    }
    if (first < 1 || first > 7) {
        return 1;
    }
    return (base + first - 1) % 7;
}

time_t calendar_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec;
}

/* Noon of a day, normalized: mktime fixes up out-of-range days and fills in tm_wday. */
static struct tm day_at(int year, int month, int day) {
    struct tm tm = {
        .tm_year = year - 1900, .tm_mon = month, .tm_mday = day, .tm_hour = 12, .tm_isdst = -1};
    mktime(&tm);
    return tm;
}

struct calendar_month calendar_today(void) {
    time_t now = calendar_now();
    struct tm tm;
    if (localtime_r(&now, &tm) == nullptr) {
        return (struct calendar_month){.year = 1970, .month = 0};
    }
    return (struct calendar_month){.year = tm.tm_year + 1900, .month = tm.tm_mon};
}

void calendar_step(struct calendar_month *m, int delta) {
    int months = m->year * 12 + m->month + delta;
    m->year = months / 12;
    m->month = months % 12;
}

void calendar_grid(struct calendar_month m, int first_wday,
                   struct calendar_cell cells[CALENDAR_CELLS], int weeks[CALENDAR_ROWS]) {
    time_t now = calendar_now();
    struct tm today = {};
    localtime_r(&now, &today);

    struct tm first = day_at(m.year, m.month, 1);
    int lead = (first.tm_wday - first_wday + 7) % 7; // previous month's days in the first row
    for (int i = 0; i < CALENDAR_CELLS; i++) {
        struct tm d = day_at(m.year, m.month, 1 - lead + i);
        cells[i] = (struct calendar_cell){
            .day = d.tm_mday,
            .in_month = d.tm_mon == m.month,
            .is_today = d.tm_year == today.tm_year && d.tm_mon == today.tm_mon &&
                        d.tm_mday == today.tm_mday,
        };
    }
    for (int r = 0; r < CALENDAR_ROWS; r++) {
        // the ISO week of the row's Thursday: exact for Monday-first rows, and for other starts
        // the Monday-Sunday week holding most of the row
        int start = 1 - lead + r * 7;
        int to_thursday = (4 - first_wday + 7) % 7;
        struct tm thu = day_at(m.year, m.month, start + to_thursday);
        char buf[8];
        weeks[r] = strftime(buf, sizeof(buf), "%V", &thu) > 0 ? (buf[0] - '0') * 10 + (buf[1] - '0')
                                                              : 0;
    }
}

void calendar_title(struct calendar_month m, char *buf, size_t n) {
    struct tm tm = day_at(m.year, m.month, 1);
    if (strftime(buf, n, "%OB %Y", &tm) == 0 && n > 0) {
        buf[0] = '\0';
    }
}

void calendar_weekday_names(int first_wday, char names[7][32]) {
    for (int i = 0; i < 7; i++) {
        // 2026-12-06 is a Sunday
        struct tm tm = day_at(2026, 11, 6 + (first_wday + i) % 7);
        if (strftime(names[i], sizeof(names[i]), "%a", &tm) == 0) {
            names[i][0] = '\0';
        }
    }
}
