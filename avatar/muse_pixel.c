/*
 * Copyright 2026 the muse-ascii authors. Licensed under the Apache License, Version 2.0.
 *
 * muse-ascii renderer for the Muse Gadget SDK: stands in for the SDK's default avatar
 * (components/muse/avatar/muse_pixel.c, the SDK's custom-avatar hook) and draws the paired
 * Muse's own avatar clips as colour ASCII art in the PASSTHRU ASCII style.
 *
 * The cells are made on a computer by muse-ascii into a pack (muse-ascii's
 * docs/pack-format.md, version 1) that is written to the spare app slot, ota_1, and mapped
 * from flash here; the firmware carries no avatar data. Without a pack the avatar is empty.
 *
 * Idle: the idle clip loops. Thinking (and a call's working pose): the working clip.
 * Listening and speaking: brightness follows the live audio level. Error/off: dimmed.
 * A pack with several cell sizes: each tap on the avatar shows the next one.
 */
#include "muse_pixel.h"

#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_partition.h"
#else   /* the UI simulator: no pack, the avatar stays empty */
#include <stdlib.h>
#define heap_caps_calloc(n, s, caps) calloc((n), (s))
#endif

/* Accents for the UI around the avatar, as the bundled renderer's (mic ring, turn dot). */
static const uint32_t ACCENT[MUSE_MODE_COUNT] = {
    [MUSE_MODE_BOOT] = 0xa9c0ff,      [MUSE_MODE_IDLE] = 0xa77dff,
    [MUSE_MODE_LISTENING] = 0x5cb8ff, [MUSE_MODE_THINKING] = 0xe07bff,
    [MUSE_MODE_SPEAKING] = 0x6ff0bf,  [MUSE_MODE_ERROR] = 0xff5c5c,
    [MUSE_MODE_OFF] = 0x7c72d0,
};

uint32_t muse_pixel_accent(muse_mode_t mode)
{
    return ACCENT[mode < MUSE_MODE_COUNT ? mode : MUSE_MODE_IDLE];
}

uint32_t muse_pixel_working_accent(void)
{
    return 0xffb54d;
}

/* ---- the pack ---------------------------------------------------------------------- */

#define MAX_LEVELS 8
#define MAP_MAX 512

typedef struct {
    uint16_t count, fps;
    bool pingpong;           /* forward then back (fps bit 15 in the pack) */
    const uint32_t *offs;    /* count + 1 frame starts, in u16 units from data */
    const uint16_t *data;
} clip_t;

typedef struct {
    uint16_t cell, cols, rows, nglyphs;
    const uint8_t *glyph;    /* nglyphs x cell x cell alpha */
    clip_t clip[2];          /* idle, working */
} level_t;

static const uint8_t *s_pack;
static size_t s_pack_size;
static int s_nlevels, s_canvas;
static level_t s_levels[MAX_LEVELS];
static bool s_tried;

__attribute__((unused)) static bool in_pack(uint32_t off, size_t len)
{
    return off <= s_pack_size && len <= s_pack_size - off;
}

static bool load_pack(void)
{
    s_tried = true;
#ifndef ESP_PLATFORM
    return false;
#else
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    if (!p) {
        printf("ascii avatar: no ota_1 partition\n");
        return false;
    }
    const void *ptr = NULL;
    esp_partition_mmap_handle_t h;
    if (esp_partition_mmap(p, 0, p->size, ESP_PARTITION_MMAP_DATA, &ptr, &h) != ESP_OK) {
        printf("ascii avatar: can't map ota_1\n");
        return false;
    }
    const uint8_t *b = ptr;
    s_pack = b;
    s_pack_size = p->size;
    if (memcmp(b, "ASCP", 4) || *(const uint16_t *)(b + 4) != 1) {
        printf("ascii avatar: no pack in ota_1 (run .tools\\flash-pack.ps1)\n");
        s_pack = NULL;
        return false;
    }
    s_canvas = *(const uint16_t *)(b + 6);
    int n = *(const uint16_t *)(b + 8);
    s_nlevels = 0;
    for (int i = 0; i < n && i < MAX_LEVELS; i++) {
        const uint8_t *t = b + 12 + 36 * i;
        level_t *L = &s_levels[s_nlevels];
        L->cell = *(const uint16_t *)(t + 0);
        L->cols = *(const uint16_t *)(t + 2);
        L->rows = *(const uint16_t *)(t + 4);
        L->nglyphs = *(const uint16_t *)(t + 6);
        uint32_t goff = *(const uint32_t *)(t + 8);
        if (!L->cell || !in_pack(goff, (size_t)L->nglyphs * L->cell * L->cell)) continue;
        L->glyph = b + goff;
        bool ok = true;
        for (int c = 0; c < 2; c++) {
            const uint8_t *e = t + 12 + 12 * c;
            clip_t *C = &L->clip[c];
            C->count = *(const uint16_t *)(e + 0);
            C->fps = *(const uint16_t *)(e + 2);
            C->pingpong = C->fps & 0x8000;
            C->fps &= 0x7fff;
            uint32_t oo = *(const uint32_t *)(e + 4), dd = *(const uint32_t *)(e + 8);
            if (!C->count || !C->fps || !in_pack(oo, 4u * (C->count + 1u))) { ok = false; break; }
            C->offs = (const uint32_t *)(b + oo);
            if (!in_pack(dd, 2u * C->offs[C->count])) { ok = false; break; }
            C->data = (const uint16_t *)(b + dd);
        }
        if (ok) s_nlevels++;
    }
    printf("ascii avatar: pack with %d levels, canvas %d px\n", s_nlevels, s_canvas);
    return s_nlevels > 0;
#endif
}

/* ---- state -------------------------------------------------------------------------- */

static uint16_t *s_code;          /* this frame's cells as the pack codes them (PSRAM) */
static int s_ncells;
static uint16_t s_lut[4096];      /* RGB444 -> RGB565 at the current brightness */
static int s_lut_k = -1;
static uint16_t s_bg;             /* empty cells */
static int s_size;
static int s_level = -1;
static const level_t *L;
static uint32_t s_seq;
static int s_shown_clip = -1, s_shown_frame = -1;
/* Screen pixel -> ascii column/row and the pixel inside the cell; -1 outside the cells. */
static int16_t s_cidx[MAP_MAX];
static uint8_t s_csub[MAP_MAX];
/* Change counters on the UI's MUSE_PX_W x MUSE_PX_H grid (muse_pixel_cell_rgb565). */
static uint16_t s_gen[MUSE_PX_W * MUSE_PX_H];
static uint8_t s_g0[MAP_MAX], s_g1[MAP_MAX];   /* per ascii col/row: first and last grid cell */
static bool s_down;   /* shown smaller than the pack's canvas (build_map) */

static inline uint16_t rgb888_565(uint32_t rgb)
{
    return (uint16_t)(((rgb >> 19) & 0x1f) << 11 | ((rgb >> 10) & 0x3f) << 5 | ((rgb >> 3) & 0x1f));
}

void muse_pixel_set_background(uint32_t rgb)
{
    s_bg = rgb888_565(rgb & 0xffffff);
    for (int i = 0; i < MUSE_PX_W * MUSE_PX_H; i++) s_gen[i]++;
}

static void bump_all(void)
{
    for (int i = 0; i < MUSE_PX_W * MUSE_PX_H; i++) s_gen[i]++;
}

static void build_map(void)
{
    if (!L || s_size <= 0) return;
    const int span = L->cols * L->cell;
    const int off = (s_canvas - span) / 2;   /* cells centred in the pack's canvas */
    if (s_down) {
        /* Smaller than the pack (the UI shrinks it for a reply's text): drawn again at this
         * size with whole glyphs of the same pixel size, each screen cell taking the pack cell
         * under its centre, so the ASCII stays crisp instead of sampling glyphs apart. */
        const int cell = L->cell;
        for (int i = 0; i < s_size; i++) {
            int centre = (i / cell) * cell + cell / 2;
            int p = centre * s_canvas / s_size - off;
            if (p >= 0 && p < span && (i / cell + 1) * cell <= s_size) {
                s_cidx[i] = (int16_t)(p / cell);
                s_csub[i] = (uint8_t)(i % cell);
            } else {
                s_cidx[i] = -1;
            }
        }
    } else {
        for (int i = 0; i < s_size; i++) {
            int p = i * s_canvas / s_size - off;
            if (p >= 0 && p < span) {
                s_cidx[i] = (int16_t)(p / L->cell);
                s_csub[i] = (uint8_t)(p % L->cell);
            } else {
                s_cidx[i] = -1;
            }
        }
    }
    /* Each ascii column's (row's) screen pixels -> grid cells. */
    int n = L->cols > L->rows ? L->cols : L->rows;
    for (int c = 0; c < n && c < MAP_MAX; c++) { s_g0[c] = 255; s_g1[c] = 0; }
    for (int i = 0; i < s_size; i++) {
        int c = s_cidx[i];
        if (c < 0 || c >= MAP_MAX) continue;
        int g = i * MUSE_PX_W / s_size;
        if (g < s_g0[c]) s_g0[c] = (uint8_t)g;
        if (g > s_g1[c]) s_g1[c] = (uint8_t)g;
    }
    s_shown_frame = -1;
    bump_all();
}

void muse_pixel_set_size(int px)
{
    s_size = px < MAP_MAX ? px : MAP_MAX;
    s_down = s_canvas > 0 && s_size < s_canvas;
    build_map();
}

static void set_level(int level)
{
    s_level = level % s_nlevels;
    L = &s_levels[s_level];
    s_ncells = L->cols * L->rows;
    memset(s_code, 0, sizeof(uint16_t) * (size_t)s_ncells);
    s_down = s_canvas > 0 && s_size < s_canvas;
    build_map();
    printf("ascii avatar: cell %d px (%dx%d cells)\n", L->cell, L->cols, L->rows);
}

static void mark(int i)
{
    int r = i / L->cols, c = i % L->cols;
    if (s_g0[r] > s_g1[r] || s_g0[c] > s_g1[c]) return;
    for (int gy = s_g0[r]; gy <= s_g1[r]; gy++)
        for (int gx = s_g0[c]; gx <= s_g1[c]; gx++) s_gen[gy * MUSE_PX_W + gx]++;
}

static void decode(const clip_t *C, int frame)
{
    const uint16_t *p = C->data + C->offs[frame], *end = C->data + C->offs[frame + 1];
    int i = 0;
    while (p < end && i < s_ncells) {
        uint16_t v = *p++;
        if (!(v >> 12)) {
            int run = v & 0xfff;
            if (run > s_ncells - i) run = s_ncells - i;
            for (int j = 0; j < run; j++, i++) {
                if (s_code[i]) { s_code[i] = 0; mark(i); }
            }
            continue;
        }
        if (s_code[i] != v) { s_code[i] = v; mark(i); }
        i++;
    }
    for (; i < s_ncells; i++) {
        if (s_code[i]) { s_code[i] = 0; mark(i); }
    }
}

void muse_pixel_render(const muse_pose_t *pose)
{
    if (!s_tried) {
        if (load_pack()) {
            int most = 0;
            for (int i = 0; i < s_nlevels; i++) {
                int n = s_levels[i].cols * s_levels[i].rows;
                if (n > most) most = n;
            }
            s_code = heap_caps_calloc((size_t)most, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
            if (!s_code) s_nlevels = 0;
        }
    }
    if (!s_nlevels) return;
    uint32_t seq = muse_state_happy_seq();
    if (s_level < 0) {
        s_seq = seq;
        set_level(0);
    } else if (seq != s_seq) {   /* a tap: the next cell size */
        s_seq = seq;
        set_level(s_level + 1);
    }

    /* OFF (powering down, or the console's ">face=off"): nothing drawn. muse-ascii uses it to
     * take a screenshot of the UI around the avatar alone (the HUD its previews show). */
    if (pose->mode == MUSE_MODE_OFF) {
        bool any = false;
        for (int i = 0; i < s_ncells && !any; i++) any = s_code[i] != 0;
        if (any) {
            memset(s_code, 0, sizeof(uint16_t) * (size_t)s_ncells);
            bump_all();
        }
        s_shown_frame = -1;
        return;
    }

    /* Brightness in 1/32 steps: the voice lifts it, error and off dim it. */
    float level = pose->level < 0 ? 0 : (pose->level > 1 ? 1 : pose->level);
    float k = 1.0f;
    switch (pose->mode) {
    case MUSE_MODE_LISTENING: k = 0.80f + 0.35f * level; break;
    case MUSE_MODE_SPEAKING:  k = 0.85f + 0.40f * level; break;
    case MUSE_MODE_ERROR:
    case MUSE_MODE_OFF:       k = 0.45f; break;
    default: break;
    }
    int kk = (int)(k * 32 + 0.5f);
    if (kk != s_lut_k) {
        s_lut_k = kk;
        for (int v = 0; v < 4096; v++) {
            int r = ((v >> 8) & 15) * 17 * kk >> 5, g = ((v >> 4) & 15) * 17 * kk >> 5, b = (v & 15) * 17 * kk >> 5;
            r = r > 255 ? 255 : r; g = g > 255 ? 255 : g; b = b > 255 ? 255 : b;
            s_lut[v] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
        }
        bump_all();
    }

    int clip = pose->mode == MUSE_MODE_THINKING ? 1 : 0;
    const clip_t *C = &L->clip[clip];
    float t = pose->t > 0 ? pose->t : 0;
    int frame = (int)(t * C->fps);
    if (C->pingpong && C->count > 1) {
        int period = 2 * C->count - 2;
        frame %= period;
        if (frame >= C->count) frame = period - frame;
    } else {
        frame %= C->count;
    }
#ifdef MUSE_ASCII_FPS_LOG
    /* Frames actually shown per second, on the console every 5 s. */
    static int s_shows;
    static float s_since;
    if (t - s_since >= 5) {
        printf("ascii avatar: %.1f frames/s shown (cell %d px, clip at %d fps)\n", s_shows / (t - s_since), L->cell, C->fps);
        s_shows = 0;
        s_since = t;
    }
    if (clip != s_shown_clip || frame != s_shown_frame) s_shows++;
#endif
    if (clip != s_shown_clip || frame != s_shown_frame) {
        s_shown_clip = clip;
        s_shown_frame = frame;
        decode(C, frame);
    }
}

static inline uint16_t blend(uint16_t c, uint8_t a)
{
    if (a >= 250) return c;
    if (a <= 4) return s_bg;
    uint32_t r = (c >> 11) * a >> 8, g = ((c >> 5) & 0x3f) * a >> 8, b = (c & 0x1f) * a >> 8;
    return (uint16_t)(r << 11 | g << 5 | b);
}

void muse_pixel_scale(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    if (!L || !s_code) {
        for (int y = y0; y <= y1; y++, dst += stride_px)
            for (int x = 0; x <= x1 - x0; x++) dst[x] = s_bg;
        return;
    }
    const int cell = L->cell, cols = L->cols, area = cell * cell;
    const uint8_t *glyph = L->glyph;
    for (int y = y0; y <= y1; y++, dst += stride_px) {
        int row = (y >= 0 && y < s_size) ? s_cidx[y] : -1;
        uint16_t *d = dst;
        if (row < 0) {
            for (int x = x0; x <= x1; x++) *d++ = s_bg;
            continue;
        }
        const uint16_t *codes = s_code + row * cols;
        const uint8_t *gy = glyph + s_csub[y] * cell;
        for (int x = x0; x <= x1; x++) {
            int col = (x >= 0 && x < s_size) ? s_cidx[x] : -1;
            uint16_t v = col >= 0 ? codes[col] : 0;
            if (!v) { *d++ = s_bg; continue; }
            *d++ = blend(s_lut[v & 0xfff], gy[((v >> 12) - 1) * area + s_csub[x]]);
        }
    }
}

/* The UI redraws only the grid cells whose value changed: a counter per grid cell, bumped
 * whenever an ascii cell under it changes (or everything does). */
uint16_t muse_pixel_cell_rgb565(int x, int y)
{
    if (x < 0 || y < 0 || x >= MUSE_PX_W || y >= MUSE_PX_H) return 0;
    return s_gen[y * MUSE_PX_W + x];
}
