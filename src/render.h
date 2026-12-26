#pragma once

#include <stdint.h>

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H

struct canvas {
    uint32_t *pixels; // ARGB8888, premultiplied alpha
    int32_t width;
    int32_t height;
};

constexpr uint32_t GLYPH_CACHE_SIZE = 512;

struct glyph {
    uint32_t codepoint;
    bool valid;
    int32_t left;    // bearing x
    int32_t top;     // bearing y (distance from baseline up to the bitmap top)
    int32_t advance; // in pixels
    int32_t width;
    int32_t height;
    uint8_t *coverage; // width * height alpha values, malloc'd; freed on eviction
    uint32_t *color;   // or, for color emoji, width * height premultiplied ARGB pixels
};

constexpr int FONT_MAX_FALLBACKS = 16;

/* A font fontconfig offers for characters the main face lacks, loaded on first use. */
struct fallback_face {
    int set_index; // in font.fallbacks
    FT_Face face;  // nullptr if it failed to load
    int32_t scale; // bitmap-only faces (color emoji): pixel size in 1/1024 of the strike's
};

struct font {
    FT_Library library;
    FT_Face face;
    uint32_t pixel_size;
    int32_t ascender;
    int32_t descender; // negative
    FcFontSet *fallbacks; // fonts for the pattern, best first, each adding characters; or nullptr
    struct fallback_face loaded[FONT_MAX_FALLBACKS];
    int loaded_count;
    struct glyph cache[GLYPH_CACHE_SIZE];
};

bool font_init(struct font *font, const char *pattern, uint32_t pixel_size);
void font_finish(struct font *font);

/* Colors passed in are straight (non-premultiplied) 0xAARRGGBB. */

void fill_rect(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);

/* Mixes the rectangle toward color, by alpha (0-255). */
void blend_rect(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color,
                uint32_t alpha);

/* Like fill_rect, with corners rounded by radius r (antialiased: the edge pixels are mixed). */
void fill_rounded_rect(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r,
                       uint32_t color);

/*
 * The Wi-Fi symbol in a size x size box at (x, y): a quarter-circle wedge opening upward, all of
 * it in unlit and, from its point, as much as `level` (0-4) says in lit; each color's alpha is
 * its opacity. slash draws a line across it in lit, with a gap cut around it (Wi-Fi off).
 */
void draw_wifi_signal(struct canvas *c, int32_t x, int32_t y, int32_t size, int level, bool slash,
                      uint32_t lit, uint32_t unlit);

/*
 * A speaker in a size x size box at (x, y), its body in lit, with three sound waves: the first
 * `level` (0-3) in lit, the rest in unlit. muted draws a cross in place of the waves.
 */
void draw_speaker(struct canvas *c, int32_t x, int32_t y, int32_t size, int level, bool muted,
                  uint32_t lit, uint32_t unlit);

/* A microphone, likewise; muted draws a line across it, with a gap cut around it. */
void draw_mic(struct canvas *c, int32_t x, int32_t y, int32_t size, bool muted, uint32_t color);

/* A sun in a size x size box at (x, y): its disc in lit, and its eight rays, clockwise from the
 * top, the first `level` (0-8) in lit and the rest in unlit. */
void draw_sun(struct canvas *c, int32_t x, int32_t y, int32_t size, int level, uint32_t lit,
              uint32_t unlit);

/* A refresh symbol (a circular arrow running clockwise) in a size x size box at (x, y), turned
 * clockwise by `turn` (0-1 is a whole turn) about the box's center. */
void draw_refresh(struct canvas *c, int32_t x, int32_t y, int32_t size, float turn,
                  uint32_t color);

/* What the nub of a battery h high adds right of its body, with the gap between them. */
int32_t battery_nub_w(int32_t h);

/* A solid battery lying on its side: a w x h body at (x, y) with the nub to its right, in lit from
 * the left up to percent and in unlit past it. Each color's alpha is its opacity. */
void draw_battery(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h, int percent,
                  uint32_t lit, uint32_t unlit);

/* What a battery notification is about, as the symbol in its battery. */
enum battery_mark {
    BATTERY_MARK_PLUG,      // the charger was plugged in
    BATTERY_MARK_UNPLUGGED, // and out: the plug with a cross beside it
    BATTERY_MARK_HEART,     // charged enough for the battery's health
    BATTERY_MARK_CHECK,     // full
    BATTERY_MARK_ALERT,     // low: an exclamation mark
};

/* The symbol, about size high, centered on (cx, cy). */
void draw_battery_mark(struct canvas *c, float cx, float cy, float size, enum battery_mark mark,
                       uint32_t color);

/* Makes the canvas's corners transparent outside a radius r rounding, antialiased. */
void round_corners(struct canvas *c, int32_t r);

/* For row y (< r) of a corner rounded with radius r: how many pixels from the side are fully
 * outside it. */
int32_t corner_inset(int32_t y, int32_t r);

int32_t text_width(struct font *font, const char *utf8);

/* Draws utf8 vertically centered in [y, y + h), clipped to max_width with an ellipsis. */
void draw_text(struct canvas *c, struct font *font, int32_t x, int32_t y, int32_t h,
               int32_t max_width, const char *utf8, uint32_t color);

enum pixel_order {
    PIXEL_ORDER_XRGB, // wl_shm ARGB8888 / XRGB8888: 0xAARRGGBB in a native-endian uint32_t
    PIXEL_ORDER_XBGR, // wl_shm ABGR8888 / XBGR8888: 0xAABBGGRR
};

struct image {
    const uint32_t *pixels;
    int32_t width;
    int32_t height;
    int32_t stride_px; // row length in pixels
    enum pixel_order order;
    bool has_alpha; // premultiplied alpha; composited over `background` (straight, may be
                    // translucent)
    bool y_invert;
};

/* Box-filter downscale of src into the rectangle (x, y, w, h) of c. */
void draw_image_scaled(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h,
                       const struct image *src, uint32_t background);
