#pragma once

#include <stddef.h>
#include <time.h>

/*
 * Month grid for the clock's calendar popup. Pure date math over the C library: names come from
 * strftime under LC_TIME (main sets it), the first weekday from glibc's locale data.
 */

constexpr int CALENDAR_ROWS = 6; // always six weeks, so the popup keeps its size
constexpr int CALENDAR_CELLS = CALENDAR_ROWS * 7;

struct calendar_month {
    int year;  // e.g. 2026
    int month; // 0-11
};

struct calendar_cell {
    int day;       // 1-31
    bool in_month; // false for the previous and next month's days that fill the grid
    bool is_today;
};

/*
 * The current time from CLOCK_REALTIME. Not time(): glibc's time() is the coarse clock, up to a
 * kernel tick behind, so read right as the minute timer fires it can still give second 59 of
 * the minute before, and the clock would show the old minute for a whole minute.
 */
time_t calendar_now(void);

/* The locale's first day of the week: 0 Sunday .. 6 Saturday (Monday if the locale won't say). */
int calendar_first_weekday(void);

/* The month containing today. */
struct calendar_month calendar_today(void);

/* Moves m by delta months. */
void calendar_step(struct calendar_month *m, int delta);

/* The month's six weeks, starting on first_wday, and each row's ISO week number. */
void calendar_grid(struct calendar_month m, int first_wday,
                   struct calendar_cell cells[CALENDAR_CELLS], int weeks[CALENDAR_ROWS]);

/* "December 2026": the standalone month name (%OB) and the year. */
void calendar_title(struct calendar_month m, char *buf, size_t n);

/* Abbreviated weekday names (%a), names[0] being first_wday's. */
void calendar_weekday_names(int first_wday, char names[7][32]);
