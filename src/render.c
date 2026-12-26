#include "render.h"

#include <fontconfig/fontconfig.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr uint32_t ELLIPSIS = 0x2026;
constexpr uint32_t REPLACEMENT_CHAR = 0xfffd;

/* ---------- font loading ---------- */

/* Looks up pattern with fontconfig; the returned path is malloc'd. */
static bool find_font_file(const char *pattern, char **path_out, int *index_out) {
    FcPattern *pat = FcNameParse((const FcChar8 *)pattern);
    if (pat == nullptr) {
        return false;
    }
    FcConfigSubstitute(nullptr, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);

    FcResult result;
    FcPattern *match = FcFontMatch(nullptr, pat, &result);
    FcPatternDestroy(pat);
    if (match == nullptr) {
        return false;
    }

    FcChar8 *file = nullptr;
    int index = 0;
    char *path = nullptr;
    if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) {
        FcPatternGetInteger(match, FC_INDEX, 0, &index);
        path = strdup((const char *)file);
    }
    FcPatternDestroy(match); // owns `file`
    *path_out = path;
    *index_out = index;
    return path != nullptr;
}

/* The fonts to try, in order, for characters the main face lacks; nullptr if none. */
static FcFontSet *find_fallbacks(const char *pattern) {
    FcPattern *pat = FcNameParse((const FcChar8 *)pattern);
    if (pat == nullptr) {
        return nullptr;
    }
    FcConfigSubstitute(nullptr, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult result;
    FcFontSet *set = FcFontSort(nullptr, pat, FcTrue, nullptr, &result);
    FcPatternDestroy(pat);
    return set;
}

bool font_init(struct font *font, const char *pattern, uint32_t pixel_size) {
    *font = (struct font){.pixel_size = pixel_size};
    char *path = nullptr;
    int index = 0;
    bool ok = FcInit() && find_font_file(pattern, &path, &index);
    if (!ok) {
        fprintf(stderr, "palkki: fontconfig found no font for '%s'\n", pattern);
    } else if (FT_Init_FreeType(&font->library) != 0) {
        ok = false;
    } else if (FT_New_Face(font->library, path, index, &font->face) != 0) {
        fprintf(stderr, "palkki: FreeType could not load %s\n", path);
        ok = false;
    }
    free(path);
    if (!ok) {
        font_finish(font);
        return false;
    }

    FT_Set_Pixel_Sizes(font->face, 0, pixel_size);
    font->ascender = (int32_t)(font->face->size->metrics.ascender >> 6);
    font->descender = (int32_t)(font->face->size->metrics.descender >> 6);
    font->fallbacks = find_fallbacks(pattern);
    return true;
}

void font_finish(struct font *font) {
    for (int i = 0; i < font->loaded_count; i++) {
        if (font->loaded[i].face != nullptr) {
            FT_Done_Face(font->loaded[i].face);
        }
    }
    if (font->fallbacks != nullptr) {
        FcFontSetDestroy(font->fallbacks);
    }
    if (font->face != nullptr) {
        FT_Done_Face(font->face);
    }
    if (font->library != nullptr) {
        FT_Done_FreeType(font->library);
    }
    FcFini();
    for (uint32_t i = 0; i < GLYPH_CACHE_SIZE; i++) {
        free(font->cache[i].coverage);
        free(font->cache[i].color);
    }
    *font = (struct font){};
}

/* Opens fallback k of the font set and sizes it like the main face; nullptr if it can't be. */
static struct fallback_face *load_fallback(struct font *font, int k) {
    for (int i = 0; i < font->loaded_count; i++) {
        if (font->loaded[i].set_index == k) {
            return font->loaded[i].face != nullptr ? &font->loaded[i] : nullptr;
        }
    }
    if (font->loaded_count == FONT_MAX_FALLBACKS) {
        return nullptr;
    }
    struct fallback_face *f = &font->loaded[font->loaded_count++];
    *f = (struct fallback_face){.set_index = k, .scale = 1024};
    FcChar8 *file = nullptr;
    int index = 0;
    FcPattern *pat = font->fallbacks->fonts[k];
    FcPatternGetInteger(pat, FC_INDEX, 0, &index);
    if (FcPatternGetString(pat, FC_FILE, 0, &file) != FcResultMatch ||
        FT_New_Face(font->library, (const char *)file, index, &f->face) != 0) {
        f->face = nullptr;
        return nullptr;
    }
    if (FT_IS_SCALABLE(f->face) || f->face->num_fixed_sizes == 0) {
        FT_Set_Pixel_Sizes(f->face, 0, font->pixel_size);
        return f;
    }
    // bitmap strikes only (Noto Color Emoji): the smallest at least as big, scaled down on load
    int best = 0;
    for (int i = 1; i < f->face->num_fixed_sizes; i++) {
        FT_Pos ppem = f->face->available_sizes[i].y_ppem;
        FT_Pos best_ppem = f->face->available_sizes[best].y_ppem;
        bool big_enough = ppem >= (FT_Pos)font->pixel_size * 64;
        if ((big_enough && (ppem < best_ppem || best_ppem < (FT_Pos)font->pixel_size * 64)) ||
            (!big_enough && ppem > best_ppem)) {
            best = i;
        }
    }
    FT_Select_Size(f->face, best);
    FT_Pos ppem = f->face->available_sizes[best].y_ppem; // 26.6
    f->scale = ppem > 0 ? (int32_t)((int64_t)font->pixel_size * 64 * 1024 / ppem) : 1024;
    f->scale = f->scale > 1024 ? 1024 : f->scale;
    return f;
}

/* The first fallback (only color fonts if color_only) that has codepoint, its glyph index in
 * *glyph_index; nullptr if none. */
static struct fallback_face *fallback_for(struct font *font, uint32_t codepoint, bool color_only,
                                          FT_UInt *glyph_index) {
    for (int k = 0; k < font->fallbacks->nfont; k++) {
        FcPattern *pat = font->fallbacks->fonts[k];
        FcCharSet *chars = nullptr;
        FcBool color = FcFalse;
        FcPatternGetBool(pat, FC_COLOR, 0, &color);
        if ((color_only && !color) ||
            FcPatternGetCharSet(pat, FC_CHARSET, 0, &chars) != FcResultMatch ||
            !FcCharSetHasChar(chars, codepoint)) {
            continue;
        }
        struct fallback_face *f = load_fallback(font, k);
        *glyph_index = f != nullptr ? FT_Get_Char_Index(f->face, codepoint) : 0;
        if (*glyph_index != 0) {
            return f;
        }
    }
    return nullptr;
}

/* The face to draw codepoint with, its glyph index in *glyph_index: with emoji (U+FE0F follows
 * it) a color font that has it; else the main face if it has it, else the first fallback that
 * does, else the main face, which draws its missing-glyph box. */
static struct fallback_face face_for(struct font *font, uint32_t codepoint, bool emoji,
                                     FT_UInt *glyph_index) {
    struct fallback_face main_face = {.face = font->face, .scale = 1024};
    FT_UInt gi;
    struct fallback_face *f = nullptr;
    if (emoji && font->fallbacks != nullptr) {
        f = fallback_for(font, codepoint, true, &gi);
    }
    if (f == nullptr) {
        gi = FT_Get_Char_Index(font->face, codepoint);
        if (gi == 0 && font->fallbacks != nullptr) {
            f = fallback_for(font, codepoint, false, &gi);
        }
    }
    *glyph_index = f != nullptr ? gi : FT_Get_Char_Index(font->face, codepoint);
    return f != nullptr ? *f : main_face;
}

/* Characters that only modify the one before (emoji variation selectors, joiners, skin tones):
 * drawn as nothing, since palkki does no shaping. */
static bool zero_width(uint32_t cp) {
    return cp == 0x200b || cp == 0x200c || cp == 0x200d || cp == 0xfe0e || cp == 0xfe0f ||
           (cp >= 0x1f3fb && cp <= 0x1f3ff) || (cp >= 0xe0020 && cp <= 0xe007f);
}

/* Box-filters a BGRA (premultiplied) bitmap into g->color at scale/1024 of its size. */
static void store_color(struct glyph *g, const FT_Bitmap *bm, int32_t scale) {
    int32_t sw = (int32_t)bm->width, sh = (int32_t)bm->rows;
    int32_t w = (int32_t)(((int64_t)sw * scale + 1023) / 1024);
    int32_t h = (int32_t)(((int64_t)sh * scale + 1023) / 1024);
    w = w < 1 ? 1 : w;
    h = h < 1 ? 1 : h;
    g->color = malloc((size_t)w * (size_t)h * 4);
    if (g->color == nullptr) {
        return;
    }
    g->width = w;
    g->height = h;
    for (int32_t y = 0; y < h; y++) {
        int32_t sy0 = (int32_t)((int64_t)y * sh / h), sy1 = (int32_t)((int64_t)(y + 1) * sh / h);
        sy1 = sy1 <= sy0 ? sy0 + 1 : sy1;
        for (int32_t x = 0; x < w; x++) {
            int32_t sx0 = (int32_t)((int64_t)x * sw / w);
            int32_t sx1 = (int32_t)((int64_t)(x + 1) * sw / w);
            sx1 = sx1 <= sx0 ? sx0 + 1 : sx1;
            uint32_t sum[4] = {};
            for (int32_t sy = sy0; sy < sy1; sy++) {
                const uint8_t *row = bm->buffer + (ptrdiff_t)sy * bm->pitch;
                for (int32_t sx = sx0; sx < sx1; sx++) {
                    for (int i = 0; i < 4; i++) {
                        sum[i] += row[sx * 4 + i]; // B, G, R, A
                    }
                }
            }
            uint32_t n = (uint32_t)((sy1 - sy0) * (sx1 - sx0));
            g->color[(size_t)y * (size_t)w + (size_t)x] =
                (sum[3] / n) << 24 | (sum[2] / n) << 16 | (sum[1] / n) << 8 | sum[0] / n;
        }
    }
}

/* ---------- glyph cache ---------- */

constexpr uint32_t EMOJI_PRESENTATION = 1u << 31; // in a glyph's codepoint: U+FE0F followed it

/* The glyph for codepoint; emoji: drawn in color if a font can (U+FE0F follows it). */
static const struct glyph *get_glyph(struct font *font, uint32_t codepoint, bool emoji) {
    uint32_t key = codepoint | (emoji ? EMOJI_PRESENTATION : 0);
    struct glyph *g = &font->cache[(codepoint + emoji) % GLYPH_CACHE_SIZE];
    if (g->valid && g->codepoint == key) {
        return g;
    }
    free(g->coverage); // evict
    free(g->color);
    *g = (struct glyph){.codepoint = key, .valid = true};

    if (zero_width(codepoint)) {
        return g;
    }
    FT_UInt glyph_index;
    struct fallback_face f = face_for(font, codepoint, emoji, &glyph_index);
    FT_Int32 flags = FT_LOAD_RENDER | (FT_HAS_COLOR(f.face) ? FT_LOAD_COLOR : FT_LOAD_TARGET_LIGHT);
    if (FT_Load_Glyph(f.face, glyph_index, flags) != 0) {
        return g; // empty glyph
    }

    FT_GlyphSlot slot = f.face->glyph;
    const FT_Bitmap *bm = &slot->bitmap;
    g->left = (int32_t)((int64_t)slot->bitmap_left * f.scale / 1024);
    g->top = (int32_t)((int64_t)slot->bitmap_top * f.scale / 1024);
    g->advance = (int32_t)(((int64_t)slot->advance.x * f.scale / 1024) >> 6);

    if (bm->width == 0 || bm->rows == 0) {
        return g;
    }
    if (bm->pixel_mode == FT_PIXEL_MODE_BGRA) {
        store_color(g, bm, f.scale);
        // emoji bitmaps sit on the baseline with their bottom a little below it; center them on
        // the text instead, as tall as the font's ascender
        if (g->color != nullptr && f.scale < 1024) {
            g->top = (font->ascender + g->height + font->descender) / 2;
        }
        return g;
    }
    if (bm->pixel_mode != FT_PIXEL_MODE_GRAY) {
        return g;
    }
    g->coverage = malloc((size_t)bm->width * bm->rows);
    if (g->coverage == nullptr) {
        return g; // out of memory: draw nothing
    }
    g->width = (int32_t)bm->width;
    g->height = (int32_t)bm->rows;
    for (uint32_t row = 0; row < bm->rows; row++) {
        const uint8_t *src = bm->buffer + (ptrdiff_t)row * bm->pitch;
        memcpy(g->coverage + (size_t)row * bm->width, src, bm->width);
    }
    return g;
}

/* ---------- UTF-8 ---------- */

static uint32_t utf8_next(const char **s) {
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t cp;
    int extra;
    if (p[0] < 0x80) {
        cp = p[0];
        extra = 0;
    } else if ((p[0] & 0xe0) == 0xc0) {
        cp = p[0] & 0x1f;
        extra = 1;
    } else if ((p[0] & 0xf0) == 0xe0) {
        cp = p[0] & 0x0f;
        extra = 2;
    } else if ((p[0] & 0xf8) == 0xf0) {
        cp = p[0] & 0x07;
        extra = 3;
    } else {
        *s += 1;
        return REPLACEMENT_CHAR;
    }
    for (int i = 1; i <= extra; i++) {
        if ((p[i] & 0xc0) != 0x80) {
            *s += i;
            return REPLACEMENT_CHAR;
        }
        cp = (cp << 6) | (p[i] & 0x3f);
    }
    *s += extra + 1;
    return cp;
}

/* ---------- drawing ---------- */

/* A straight 0xAARRGGBB color as the canvas stores it. */
static uint32_t premultiply(uint32_t color) {
    uint32_t a = color >> 24;
    if (a == 0xff) {
        return color;
    }
    uint32_t r = ((color >> 16) & 0xff) * a / 255;
    uint32_t g = ((color >> 8) & 0xff) * a / 255;
    uint32_t b = (color & 0xff) * a / 255;
    return a << 24 | r << 16 | g << 8 | b;
}

/* Mixes premultiplied dst toward premultiplied src by alpha (0-255), all four channels. */
static inline uint32_t blend(uint32_t dst, uint32_t src, uint32_t alpha) {
    uint32_t inv = 255 - alpha;
    uint32_t a = ((src >> 24) * alpha + (dst >> 24) * inv) / 255;
    uint32_t r = (((src >> 16) & 0xff) * alpha + ((dst >> 16) & 0xff) * inv) / 255;
    uint32_t g = (((src >> 8) & 0xff) * alpha + ((dst >> 8) & 0xff) * inv) / 255;
    uint32_t b = ((src & 0xff) * alpha + (dst & 0xff) * inv) / 255;
    return a << 24 | r << 16 | g << 8 | b;
}

/* The rectangle mixed toward color by alpha (0-255; 255 paints it over), clipped to c. */
static void paint_rect(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h,
                       uint32_t color, uint32_t alpha) {
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = x + w > c->width ? c->width : x + w;
    int32_t y1 = y + h > c->height ? c->height : y + h;
    color = premultiply(color);
    for (int32_t row = y0; row < y1; row++) {
        uint32_t *line = c->pixels + (size_t)row * (size_t)c->width;
        for (int32_t col = x0; col < x1; col++) {
            line[col] = alpha >= 255 ? color : blend(line[col], color, alpha);
        }
    }
}

void fill_rect(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    paint_rect(c, x, y, w, h, color, 255);
}

void blend_rect(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color,
                uint32_t alpha) {
    paint_rect(c, x, y, w, h, color, alpha);
}

/* Premultiplied src over premultiplied dst. */
static inline uint32_t over(uint32_t dst, uint32_t src) {
    uint32_t inv = 255 - (src >> 24);
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        uint32_t v = ((src >> shift) & 0xff) + ((dst >> shift) & 0xff) * inv / 255;
        out |= (v > 255 ? 255 : v) << shift;
    }
    return out;
}

static void draw_glyph(struct canvas *c, const struct glyph *g, int32_t pen_x, int32_t baseline,
                       int32_t clip_x1, uint32_t color) {
    color = premultiply(color);
    int32_t gx = pen_x + g->left;
    int32_t gy = baseline - g->top;
    if (g->color != nullptr) { // its own colors, over what is there
        for (int32_t row = 0; row < g->height; row++) {
            int32_t y = gy + row;
            if (y < 0 || y >= c->height) {
                continue;
            }
            uint32_t *line = c->pixels + (size_t)y * (size_t)c->width;
            const uint32_t *src = g->color + (size_t)row * (size_t)g->width;
            for (int32_t col = 0; col < g->width; col++) {
                int32_t x = gx + col;
                if (x < 0 || x >= c->width || x >= clip_x1 || src[col] >> 24 == 0) {
                    continue;
                }
                line[x] = over(line[x], src[col]);
            }
        }
        return;
    }
    for (int32_t row = 0; row < g->height; row++) {
        int32_t y = gy + row;
        if (y < 0 || y >= c->height) {
            continue;
        }
        uint32_t *line = c->pixels + (size_t)y * (size_t)c->width;
        const uint8_t *cov = g->coverage + (size_t)row * (size_t)g->width;
        for (int32_t col = 0; col < g->width; col++) {
            int32_t x = gx + col;
            if (x < 0 || x >= c->width || x >= clip_x1 || cov[col] == 0) {
                continue;
            }
            line[x] = blend(line[x], color, cov[col]);
        }
    }
}

/* The glyph for the character at *s, which moves past it. */
static const struct glyph *next_glyph(struct font *font, const char **s) {
    uint32_t cp = utf8_next(s);
    const char *peek = *s;
    bool emoji = *peek != '\0' && utf8_next(&peek) == 0xfe0f;
    return get_glyph(font, cp, emoji);
}

int32_t text_width(struct font *font, const char *utf8) {
    int32_t w = 0;
    while (*utf8 != '\0') {
        w += next_glyph(font, &utf8)->advance;
    }
    return w;
}

void draw_text(struct canvas *c, struct font *font, int32_t x, int32_t y, int32_t h,
               int32_t max_width, const char *utf8, uint32_t color) {
    if (max_width <= 0) {
        return;
    }
    int32_t baseline = y + (h - (font->ascender - font->descender)) / 2 + font->ascender;
    int32_t clip_x1 = x + max_width;
    bool truncate = text_width(font, utf8) > max_width;
    const struct glyph *ellipsis = get_glyph(font, ELLIPSIS, false);
    int32_t limit = truncate ? clip_x1 - ellipsis->advance : clip_x1;

    int32_t pen = x;
    while (*utf8 != '\0') {
        const struct glyph *g = next_glyph(font, &utf8);
        if (pen + g->advance > limit) {
            break;
        }
        draw_glyph(c, g, pen, baseline, clip_x1, color);
        pen += g->advance;
    }
    if (truncate) {
        // get_glyph may have evicted the ellipsis slot; fetch again
        draw_glyph(c, get_glyph(font, ELLIPSIS, false), pen, baseline, clip_x1, color);
    }
}

void draw_image_scaled(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h,
                       const struct image *src, uint32_t background) {
    if (w <= 0 || h <= 0 || src->width <= 0 || src->height <= 0) {
        return;
    }
    background = premultiply(background);
    uint32_t bg_a = background >> 24;
    uint32_t bg_r = (background >> 16) & 0xff;
    uint32_t bg_g = (background >> 8) & 0xff;
    uint32_t bg_b = background & 0xff;
    int32_t r_shift = src->order == PIXEL_ORDER_XRGB ? 16 : 0;
    int32_t b_shift = src->order == PIXEL_ORDER_XRGB ? 0 : 16;

    for (int32_t dy = 0; dy < h; dy++) {
        int32_t out_y = y + dy;
        if (out_y < 0 || out_y >= c->height) {
            continue;
        }
        // source rows covered by this destination row: [sy0, sy1)
        int32_t sy0 = (int32_t)((int64_t)dy * src->height / h);
        int32_t sy1 = (int32_t)((int64_t)(dy + 1) * src->height / h);
        if (sy1 <= sy0) {
            sy1 = sy0 + 1;
        }
        uint32_t *out = c->pixels + (size_t)out_y * (size_t)c->width;

        for (int32_t dx = 0; dx < w; dx++) {
            int32_t out_x = x + dx;
            if (out_x < 0 || out_x >= c->width) {
                continue;
            }
            int32_t sx0 = (int32_t)((int64_t)dx * src->width / w);
            int32_t sx1 = (int32_t)((int64_t)(dx + 1) * src->width / w);
            if (sx1 <= sx0) {
                sx1 = sx0 + 1;
            }

            uint64_t sum_a = 0, sum_r = 0, sum_g = 0, sum_b = 0;
            for (int32_t sy = sy0; sy < sy1; sy++) {
                int32_t row = src->y_invert ? src->height - 1 - sy : sy;
                const uint32_t *line = src->pixels + (size_t)row * (size_t)src->stride_px;
                for (int32_t sx = sx0; sx < sx1; sx++) {
                    uint32_t px = line[sx];
                    sum_a += src->has_alpha ? px >> 24 : 0xff;
                    sum_r += (px >> r_shift) & 0xff;
                    sum_g += (px >> 8) & 0xff;
                    sum_b += (px >> b_shift) & 0xff;
                }
            }
            uint64_t n = (uint64_t)(sy1 - sy0) * (uint64_t)(sx1 - sx0);
            uint32_t a = (uint32_t)(sum_a / n);
            uint32_t r = (uint32_t)(sum_r / n);
            uint32_t g = (uint32_t)(sum_g / n);
            uint32_t b = (uint32_t)(sum_b / n);
            // premultiplied "over" the background
            uint32_t inv = 255 - a;
            uint32_t out_a = a + bg_a * inv / 255;
            r = r + bg_r * inv / 255;
            g = g + bg_g * inv / 255;
            b = b + bg_b * inv / 255;
            out[out_x] = (out_a > 255 ? 255 : out_a) << 24 | (r > 255 ? 255 : r) << 16 |
                         (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
        }
    }
}

/* Fraction (0-255) of pixel (x, y) inside the quarter circle of radius r centered on (r, r), for
 * pixels in the r x r corner square at the origin; 4x4 samples, so no libm. */
static uint32_t corner_coverage(int32_t x, int32_t y, int32_t r) {
    int32_t inside = 0;
    int64_t r2 = (int64_t)r * r * 64; // in units of 1/8 pixel, squared
    for (int32_t sy = 0; sy < 4; sy++) {
        for (int32_t sx = 0; sx < 4; sx++) {
            int64_t dx = (int64_t)r * 8 - (x * 8 + sx * 2 + 1);
            int64_t dy = (int64_t)r * 8 - (y * 8 + sy * 2 + 1);
            inside += dx * dx + dy * dy <= r2;
        }
    }
    return (uint32_t)(inside * 255 / 16);
}

static void scale_pixel(uint32_t *px, uint32_t k) {
    uint32_t v = *px;
    uint32_t a = ((v >> 24) & 0xff) * k / 255;
    uint32_t r = ((v >> 16) & 0xff) * k / 255;
    uint32_t g = ((v >> 8) & 0xff) * k / 255;
    uint32_t b = (v & 0xff) * k / 255;
    *px = a << 24 | r << 16 | g << 8 | b;
}

void round_corners(struct canvas *c, int32_t r) {
    if (r > c->width / 2) {
        r = c->width / 2;
    }
    if (r > c->height / 2) {
        r = c->height / 2;
    }
    for (int32_t y = 0; y < r; y++) {
        for (int32_t x = 0; x < r; x++) {
            uint32_t k = corner_coverage(x, y, r);
            if (k == 255) {
                continue;
            }
            int32_t xs[2] = {x, c->width - 1 - x};
            int32_t ys[2] = {y, c->height - 1 - y};
            for (int i = 0; i < 2; i++) {
                for (int j = 0; j < 2; j++) {
                    scale_pixel(c->pixels + (size_t)ys[i] * (size_t)c->width + xs[j], k);
                }
            }
        }
    }
}

int32_t corner_inset(int32_t y, int32_t r) {
    int32_t x = 0;
    while (x < r && corner_coverage(x, y, r) == 0) {
        x++;
    }
    return x;
}

void fill_rounded_rect(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r,
                       uint32_t color) {
    r = r > w / 2 ? w / 2 : r;
    r = r > h / 2 ? h / 2 : r;
    r = r < 0 ? 0 : r;
    color = premultiply(color);
    for (int32_t row = 0; row < h; row++) {
        int32_t py = y + row;
        if (py < 0 || py >= c->height) {
            continue;
        }
        // distance into the corner square from the nearer edge, or -1 between the corners
        int32_t cy = row < r ? row : row >= h - r ? h - 1 - row : -1;
        uint32_t *line = c->pixels + (size_t)py * (size_t)c->width;
        for (int32_t col = 0; col < w; col++) {
            int32_t px = x + col;
            if (px < 0 || px >= c->width) {
                continue;
            }
            int32_t cx = col < r ? col : col >= w - r ? w - 1 - col : -1;
            uint32_t k = cx >= 0 && cy >= 0 ? corner_coverage(cx, cy, r) : 255;
            line[px] = k >= 255 ? color : blend(line[px], color, k);
        }
    }
}

/* Signed distance from p (relative to the apex, y up) to a pie slice of radius r opening upward,
 * sin_a and cos_a being its half angle's: negative inside. (Inigo Quilez's sdPie.) */
static float sd_pie(float px, float py, float sin_a, float cos_a, float r) {
    px = px < 0 ? -px : px;
    float l = sqrtf(px * px + py * py) - r;
    float t = px * sin_a + py * cos_a;
    t = t < 0 ? 0 : t > r ? r : t;
    float mx = px - sin_a * t, my = py - cos_a * t;
    float m = sqrtf(mx * mx + my * my);
    return fmaxf(l, cos_a * px - sin_a * py > 0 ? m : -m);
}

/* Distance from p to the segment a-b. */
static float sd_segment(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay;
    float t = ((px - ax) * vx + (py - ay) * vy) / (vx * vx + vy * vy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float ex = ax + t * vx - px, ey = ay + t * vy - py;
    return sqrtf(ex * ex + ey * ey);
}

/* Mixes color into *px by coverage d (a signed distance in pixels: half a pixel of antialiasing
 * on each side of the edge) times the color's own alpha. */
static void cover(uint32_t *px, float d, uint32_t color) {
    float k = 0.5f - d;
    if (k <= 0) {
        return;
    }
    uint32_t alpha = (uint32_t)((k > 1 ? 1 : k) * (float)(color >> 24));
    *px = blend(*px, premultiply(color | 0xff000000), alpha);
}

void draw_wifi_signal(struct canvas *c, int32_t x, int32_t y, int32_t size, int level, bool slash,
                      uint32_t lit, uint32_t unlit) {
    static const float lit_part[5] = {0, 0.42f, 0.62f, 0.82f, 1.05f}; // of the radius, by level
    float s = (float)size;
    // about 7/8 of the box wide, like the padding themed tray icons have around their glyph
    float r = 0.62f * s;
    float round = 0.09f * s;
    float sin_a = 0.70710678f, cos_a = 0.70710678f; // 45 degrees each side
    // centered on its outline, then raised a little: the bright part sits at the point and the
    // dim top barely shows on a dark bar, so a truly centered wedge looks low
    float ax = (float)x + s / 2, ay = (float)y + (s + r) / 2 - 0.05f * s;
    float lit_r = lit_part[level < 0 ? 0 : level > 4 ? 4 : level] * r;
    // the slash, corner to corner of the wedge's box, with a gap cut around it
    float s0x = ax - 0.46f * r, s0y = ay - 0.92f * r, s1x = ax + 0.46f * r, s1y = ay - 0.02f * r;
    float slash_w = 0.045f * s, gap = 0.06f * s;
    for (int32_t row = y; row < y + size; row++) {
        if (row < 0 || row >= c->height) {
            continue;
        }
        uint32_t *line = c->pixels + (size_t)row * (size_t)c->width;
        for (int32_t col = x; col < x + size; col++) {
            if (col < 0 || col >= c->width) {
                continue;
            }
            float px = (float)col + 0.5f - ax, py = ay - ((float)row + 0.5f);
            float wedge = sd_pie(px, py, sin_a, cos_a, r - round) - round;
            float bar = slash ? sd_segment((float)col + 0.5f, (float)row + 0.5f, s0x, s0y, s1x,
                                           s1y) -
                                    slash_w
                              : 1e9f;
            if (slash) {
                wedge = fmaxf(wedge, -(bar - gap));
            }
            cover(&line[col], wedge, unlit);
            if (lit_r > 0) {
                cover(&line[col], fmaxf(wedge, sqrtf(px * px + py * py) - lit_r), lit);
            }
            if (slash) {
                cover(&line[col], bar, lit);
            }
        }
    }
}

/* Signed distance from p to the polygon v: negative inside. (Inigo Quilez's sdPolygon.) */
static float sd_polygon(float px, float py, const float v[][2], int n) {
    float d = 1e9f;
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        d = fminf(d, sd_segment(px, py, v[i][0], v[i][1], v[j][0], v[j][1]));
        if ((v[i][1] > py) != (v[j][1] > py) &&
            px < (v[j][0] - v[i][0]) * (py - v[i][1]) / (v[j][1] - v[i][1]) + v[i][0]) {
            inside = !inside;
        }
    }
    return inside ? -d : d;
}

void draw_speaker(struct canvas *c, int32_t x, int32_t y, int32_t size, int level, bool muted,
                  uint32_t lit, uint32_t unlit) {
    // in a unit box, y down
    static const float body[6][2] = {{0.11f, 0.40f}, {0.22f, 0.40f}, {0.40f, 0.24f},
                                     {0.40f, 0.76f}, {0.22f, 0.60f}, {0.11f, 0.60f}};
    static const float radius[3] = {0.17f, 0.31f, 0.45f}; // the waves', about (wave_x, 0.5)
    const float wave_x = 0.42f, half = 0.036f, round = 0.03f, cos45 = 0.70710678f;
    float s = (float)size;
    for (int32_t row = y < 0 ? 0 : y; row < y + size && row < c->height; row++) {
        uint32_t *line = c->pixels + (size_t)row * (size_t)c->width;
        for (int32_t col = x < 0 ? 0 : x; col < x + size && col < c->width; col++) {
            float px = ((float)(col - x) + 0.5f) / s, py = ((float)(row - y) + 0.5f) / s;
            cover(&line[col], (sd_polygon(px, py, body, 6) - round) * s, lit);
            if (muted) {
                // a cross where the waves were: a slash over the body is lost at the bar's size
                float d = fminf(sd_segment(px, py, 0.58f, 0.36f, 0.86f, 0.64f),
                                sd_segment(px, py, 0.58f, 0.64f, 0.86f, 0.36f));
                cover(&line[col], (d - half * 1.2f) * s, lit);
                continue;
            }
            float wx = px - wave_x, wy = fabsf(py - 0.5f);
            float len = sqrtf(wx * wx + wy * wy);
            for (int i = 0; i < 3; i++) {
                float r = radius[i], d;
                if (wx > wy) { // within 45 degrees of straight right
                    d = fabsf(len - r);
                } else { // past the arc's end: its round cap
                    float ex = wx - r * cos45, ey = wy - r * cos45;
                    d = sqrtf(ex * ex + ey * ey);
                }
                cover(&line[col], (d - half) * s, i < level ? lit : unlit);
            }
        }
    }
}

void draw_sun(struct canvas *c, int32_t x, int32_t y, int32_t size, int level, uint32_t lit,
              uint32_t unlit) {
    // in a unit box, about its center, y down
    static const float dir[8][2] = {{0, -1}, {0.7071f, -0.7071f}, {1, 0},  {0.7071f, 0.7071f},
                                    {0, 1},  {-0.7071f, 0.7071f}, {-1, 0}, {-0.7071f, -0.7071f}};
    const float disc = 0.19f, from = 0.32f, to = 0.42f, half = 0.042f;
    float s = (float)size;
    for (int32_t row = y < 0 ? 0 : y; row < y + size && row < c->height; row++) {
        uint32_t *line = c->pixels + (size_t)row * (size_t)c->width;
        for (int32_t col = x < 0 ? 0 : x; col < x + size && col < c->width; col++) {
            float px = ((float)(col - x) + 0.5f) / s - 0.5f;
            float py = ((float)(row - y) + 0.5f) / s - 0.5f;
            cover(&line[col], (sqrtf(px * px + py * py) - disc) * s, lit);
            for (int i = 0; i < 8; i++) {
                float d = sd_segment(px, py, dir[i][0] * from, dir[i][1] * from, dir[i][0] * to,
                                     dir[i][1] * to);
                cover(&line[col], (d - half) * s, i < level ? lit : unlit);
            }
        }
    }
}

void draw_mic(struct canvas *c, int32_t x, int32_t y, int32_t size, bool muted, uint32_t color) {
    float s = (float)size;
    for (int32_t row = y < 0 ? 0 : y; row < y + size && row < c->height; row++) {
        uint32_t *line = c->pixels + (size_t)row * (size_t)c->width;
        for (int32_t col = x < 0 ? 0 : x; col < x + size && col < c->width; col++) {
            float px = ((float)(col - x) + 0.5f) / s, py = ((float)(row - y) + 0.5f) / s;
            // the capsule, the cradle under it, the stand
            float d = sd_segment(px, py, 0.5f, 0.27f, 0.5f, 0.45f) - 0.125f;
            float cx = px - 0.5f, cy = py - 0.45f;
            float cradle =
                cy > 0 ? fabsf(sqrtf(cx * cx + cy * cy) - 0.24f) : hypotf(fabsf(cx) - 0.24f, cy);
            d = fminf(d, cradle - 0.036f);
            d = fminf(d, sd_segment(px, py, 0.5f, 0.69f, 0.5f, 0.84f) - 0.036f);
            d = fminf(d, sd_segment(px, py, 0.37f, 0.85f, 0.63f, 0.85f) - 0.036f);
            if (muted) {
                float slash = sd_segment(px, py, 0.2f, 0.16f, 0.8f, 0.84f) - 0.045f;
                d = fminf(fmaxf(d, 0.06f - slash), slash);
            }
            cover(&line[col], d * s, color);
        }
    }
}

void draw_refresh(struct canvas *c, int32_t x, int32_t y, int32_t size, float turn,
                  uint32_t color) {
    const float pi = 3.14159265f;
    // turned clockwise by `turn`: each pixel is looked up turned back the other way
    float rot_s = sinf(turn * 2 * pi), rot_c = cosf(turn * 2 * pi);
    float s = (float)size;
    float cx = (float)x + s / 2, cy = (float)y + s / 2;
    float r = 0.3f * s, half = 0.055f * s; // the ring's radius, half its thickness
    // the gap on the right, from -10 to 75 degrees; the arrow sits at its upper end and points
    // clockwise, the way the ring runs into it
    float g0 = -10 * pi / 180, g1 = 75 * pi / 180;
    float e0x = r * cosf(g0), e0y = r * sinf(g0), e1x = r * cosf(g1), e1y = r * sinf(g1);
    float tx = sinf(g1), ty = -cosf(g1); // clockwise tangent at the arrow
    float nx = cosf(g1), ny = sinf(g1);  // outward
    float head_w = 0.17f * s, head_l = 0.24f * s; // r + head_w stays inside the box
    float vx[3] = {e1x + tx * head_l, e1x + nx * head_w - tx * 0.04f * s,
                   e1x - nx * head_w - tx * 0.04f * s};
    float vy[3] = {e1y + ty * head_l, e1y + ny * head_w - ty * 0.04f * s,
                   e1y - ny * head_w - ty * 0.04f * s};
    for (int32_t row = y; row < y + size; row++) {
        if (row < 0 || row >= c->height) {
            continue;
        }
        uint32_t *line = c->pixels + (size_t)row * (size_t)c->width;
        for (int32_t col = x; col < x + size; col++) {
            if (col < 0 || col >= c->width) {
                continue;
            }
            float ux = (float)col + 0.5f - cx, uy = cy - ((float)row + 0.5f); // y up
            float px = ux * rot_c - uy * rot_s, py = ux * rot_s + uy * rot_c;
            float a = atan2f(py, px);
            float ring;
            if (a > g0 && a < g1) {
                // in the gap: the round caps of the ring's two ends
                float d0 = sqrtf((px - e0x) * (px - e0x) + (py - e0y) * (py - e0y));
                float d1 = sqrtf((px - e1x) * (px - e1x) + (py - e1y) * (py - e1y));
                ring = fminf(d0, d1) - half;
            } else {
                ring = fabsf(sqrtf(px * px + py * py) - r) - half;
            }
            // the arrowhead: inside all three edges (outward edge distances, maximum)
            float head = -1e9f;
            for (int i = 0; i < 3; i++) {
                int j = (i + 1) % 3, k = (i + 2) % 3;
                float ex = vx[j] - vx[i], ey = vy[j] - vy[i];
                float len = sqrtf(ex * ex + ey * ey);
                float ox = ey / len, oy = -ex / len; // a normal of the edge
                if ((vx[k] - vx[i]) * ox + (vy[k] - vy[i]) * oy > 0) {
                    ox = -ox, oy = -oy; // pointing away from the third corner: outward
                }
                head = fmaxf(head, (px - vx[i]) * ox + (py - vy[i]) * oy);
            }
            cover(&line[col], fminf(ring, head), color);
        }
    }
}

/* Signed distance from p to a box of half size (hx, hy) centered on the origin, its corners
 * rounded by r: negative inside. */
static float sd_round_box(float px, float py, float hx, float hy, float r) {
    float qx = fabsf(px) - hx + r, qy = fabsf(py) - hy + r;
    float ox = fmaxf(qx, 0), oy = fmaxf(qy, 0);
    return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - r;
}

int32_t battery_nub_w(int32_t h) { return (h + 2) / 4; }

void draw_battery(struct canvas *c, int32_t x, int32_t y, int32_t w, int32_t h, int percent,
                  uint32_t lit, uint32_t unlit) {
    float hx = (float)w / 2, hy = (float)h / 2;
    float cx = (float)x + hx, cy = (float)y + hy;
    float r = 0.3f * (float)h;
    int32_t nub_w = battery_nub_w(h);
    float gap = (float)nub_w / 3;
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    int32_t fill_end = x + (percent * w + 50) / 100;
    for (int32_t row = y < 0 ? 0 : y; row < y + h && row < c->height; row++) {
        uint32_t *line = c->pixels + (size_t)row * (size_t)c->width;
        for (int32_t col = x < 0 ? 0 : x; col < x + w + nub_w && col < c->width; col++) {
            float px = (float)col + 0.5f, py = (float)row + 0.5f;
            cover(&line[col], sd_round_box(px - cx, py - cy, hx, hy, r),
                  col < fill_end ? lit : unlit);
            // the nub: the right half of a rounded box, a little off the body
            float nub = sd_round_box(px - (cx + hx + gap), py - cy, (float)nub_w - gap,
                                     0.2f * (float)h, gap);
            cover(&line[col], fmaxf(nub, cx + hx + gap - px), percent == 100 ? lit : unlit);
        }
    }
}

/* Distance from (x, y) to a line from a to b, r thick on each side, with round ends. */
static float sd_line(float x, float y, float ax, float ay, float bx, float by, float r) {
    float dx = bx - ax, dy = by - ay;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? ((x - ax) * dx + (y - ay) * dy) / len2 : 0;
    t = fminf(fmaxf(t, 0), 1);
    return hypotf(x - ax - t * dx, y - ay - t * dy) - r;
}

/* A plug lying on its side, its prongs to the right. */
static float sd_plug(float x, float y) {
    float d = fminf(hypotf(x + 0.1f, y) - 0.6f, sd_round_box(x - 0.18f, y, 0.28f, 0.6f, 0.08f));
    d = fminf(d, sd_line(x, fabsf(y), 0.4f, 0.3f, 0.9f, 0.3f, 0.12f));
    return fminf(d, sd_line(x, y, -0.6f, 0, -1.15f, 0, 0.12f));
}

/* Distance to a mark, in coordinates where it is about 2 high around (0, 0). */
static float sd_mark(float x, float y, enum battery_mark mark) {
    switch (mark) {
    case BATTERY_MARK_PLUG:
        return sd_plug(x, y);
    case BATTERY_MARK_UNPLUGGED: {
        // not a line across the plug: that blurs into it at the size notifications show
        float cx = fabsf(x - 1.05f), cy = fabsf(y); // both strokes of the cross are one, mirrored
        return fminf(sd_plug(x + 0.55f, y), sd_line(cx, cy, 0, 0, 0.32f, 0.32f, 0.13f));
    }
    case BATTERY_MARK_HEART: {
        // a square standing on its corner, with a circle on each of its upper sides
        float u = (x + y - 0.05f) * 0.7071f, v = (y - 0.05f - x) * 0.7071f;
        return fminf(sd_round_box(u, v, 0.5f, 0.5f, 0.06f),
                     hypotf(fabsf(x) - 0.3535f, y + 0.3035f) - 0.5f);
    }
    case BATTERY_MARK_CHECK:
        return fminf(sd_line(x, y, -0.75f, 0.05f, -0.2f, 0.6f, 0.16f),
                     sd_line(x, y, -0.2f, 0.6f, 0.8f, -0.55f, 0.16f));
    case BATTERY_MARK_ALERT:
        return fminf(sd_line(x, y, 0, -0.75f, 0, 0.15f, 0.17f), hypotf(x, y - 0.72f) - 0.2f);
    }
    return 1;
}

void draw_battery_mark(struct canvas *c, float cx, float cy, float size, enum battery_mark mark,
                       uint32_t color) {
    float s = size / 2;
    for (int32_t row = 0; row < c->height; row++) {
        uint32_t *line = c->pixels + (size_t)row * (size_t)c->width;
        for (int32_t col = 0; col < c->width; col++) {
            float x = ((float)col + 0.5f - cx) / s, y = ((float)row + 0.5f - cy) / s;
            cover(&line[col], sd_mark(x, y, mark) * s, color);
        }
    }
}
