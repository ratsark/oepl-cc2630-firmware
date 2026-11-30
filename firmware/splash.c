// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Nathan Bigelow
// -----------------------------------------------------------------------------
//  Splash Screen Renderer for CC2630 OEPL Tag
//  Streams 4bpp rows directly to UC8159 — no framebuffer needed.
//
//  Layout (600x448, 4bpp BWR):
//    Black border frame (2px all around)
//    Red banner with dithered L-to-R fade (rows 4-79): "OpenEPaperLink" WHITE 3x
//    Black sub-banner (rows 80-119): "CC2630 6.0\" BWR" WHITE 3x
//    Red accent line (rows 120-121)
//    Info section (white bg): MAC, Bat/Temp, AP status in BLACK/RED, 3x
//    Red divider line (rows 370-371)
//    Footer: "FW v0.1" in BLACK, 2x scale
// -----------------------------------------------------------------------------

#include "splash.h"
#include "font8x8.h"
#include "oepl_hw_abstraction_cc2630.h"
#include "oepl_radio_cc2630.h"          // TAG_FW_VERSION_STR (splash footer)
#include "drivers/oepl_epd.h"
#include "rtt.h"
#include <string.h>

#define DISP_W  DISPLAY_WIDTH
#define DISP_H  DISPLAY_HEIGHT
#define ROW_BYTES (DISP_W / 2)  // 300 bytes per 4bpp row

// 4bpp color nibbles
#define COL_BLACK  0x0
#define COL_WHITE  0x3
#define COL_RED    0x4

// Fill bytes (two pixels packed)
#define FILL_BLACK 0x00
#define FILL_WHITE 0x33
#define FILL_RED   0x44

// --- Layout constants ---
#define BORDER      2
#define INNER_W     (DISP_W - 2 * BORDER)  // 596

// Red banner with dithered fade: rows 4-79 (76px tall)
#define BANNER_Y0   4
#define BANNER_Y1   80

// Black sub-banner: rows 80-119 (40px tall)
#define SUBBAR_Y0   80
#define SUBBAR_Y1   120

// Red accent line: rows 120-121
#define ACCENT_Y0   120
#define ACCENT_Y1   122

// Red divider above footer: rows 370-371, cols 100-499
#if DISP_H >= 448
#define DIVIDER_Y0  370
#define DIVIDER_Y1  372
#define TXT_Y_MAC   166
#define TXT_Y_BAT   234
#define TXT_Y_AP    302
#define TXT_Y_FAULT 340
#define TXT_Y_FW    404
#elif DISP_H >= 384   // 384 rows: same layout, info lines closer together
#define DIVIDER_Y0  328
#define DIVIDER_Y1  330
#define TXT_Y_MAC   148
#define TXT_Y_BAT   200
#define TXT_Y_AP    252
#define TXT_Y_FAULT 290
#define TXT_Y_FW    346
#else   // 300 rows (4.2" 400x300): title 3x, info lines 2x
#define DIVIDER_Y0  262
#define DIVIDER_Y1  264
#define TXT_Y_MAC   136
#define TXT_Y_BAT   166
#define TXT_Y_AP    196
#define TXT_Y_FAULT 228
#define TXT_Y_FW    274
#endif

// Text sizes: the 400 px wide panel needs smaller title and info lines
#if DISP_W >= 600
#define TITLE_SCALE 4
#define TITLE_Y     26
#define INFO_SCALE  3
#else
#define TITLE_SCALE 3
#define TITLE_Y     30
#define INFO_SCALE  2
#endif
#define DIVIDER_X0  (DISP_W / 6)
#define DIVIDER_X1  (DISP_W - DISP_W / 6)

#if DISP_W >= 200
// 4x4 Bayer ordered dither matrix (threshold values 0-15)
static const uint8_t bayer4[4][4] = {
    { 0,  8,  2, 10},
    {12,  4, 14,  6},
    { 3, 11,  1,  9},
    {15,  7, 13,  5}
};
#endif

// --- Text items ---
enum {
    TXT_TITLE = 0,  // "OpenEPaperLink" in red banner
    TXT_MODEL,      // "CC2630 6.0\" BWR" in black sub-banner
    TXT_MAC,        // MAC address (no prefix, fits at 3x)
    TXT_BAT,        // Battery/temperature
    TXT_AP,         // AP status
    TXT_FW,         // Firmware version
    TXT_FAULT,      // Last fault record (empty unless booting after a crash)
    NUM_TEXTS
};

typedef struct {
    uint16_t y_start;
    uint8_t  scale;
    uint8_t  fg;
    const char *text;
    uint16_t x_start;    // pre-computed centering offset
    uint16_t text_len;   // pre-computed string length
} text_item_t;

// --- String formatting helpers ---

static void format_mac(char *buf, const uint8_t *mac_lsb)
{
    static const char hex[] = "0123456789ABCDEF";
    uint8_t p = 0;
    for (int i = 7; i >= 0; i--) {
        buf[p++] = hex[(mac_lsb[i] >> 4) & 0xF];
        buf[p++] = hex[mac_lsb[i] & 0xF];
        if (i > 0) buf[p++] = ':';
    }
    buf[p] = '\0';
}

static char *fmt_u16(char *buf, uint16_t val)
{
    char tmp[6];
    uint8_t n = 0;
    if (val == 0) { *buf++ = '0'; return buf; }
    while (val > 0) { tmp[n++] = '0' + (val % 10); val /= 10; }
    while (n > 0) *buf++ = tmp[--n];
    return buf;
}

static char *fmt_i8(char *buf, int8_t val)
{
    if (val < 0) { *buf++ = '-'; val = -val; }
    return fmt_u16(buf, (uint16_t)val);
}

#if DISP_W >= 200   // wide panels: rows are landscape rows

// --- Text rendering ---

static void precompute_text(text_item_t *t)
{
    t->text_len = 0;
    const char *s = t->text;
    while (*s++) t->text_len++;
    uint16_t text_w = t->text_len * 8 * t->scale;
    t->x_start = (DISP_W > text_w) ? (DISP_W - text_w) / 2 : 0;
}

// Overlay text glyph pixels onto row_buf at row y with given color.
// Only sets pixels where glyph bits are 1 — leaves background untouched.
static void overlay_text(uint16_t y, uint8_t *row_buf,
                         const text_item_t *t, uint8_t color)
{
    uint16_t line_h = 8 * t->scale;
    if (y < t->y_start || y >= t->y_start + line_h) return;

    uint16_t row_in_line = y - t->y_start;
    uint8_t glyph_row = row_in_line / t->scale;
    uint8_t scale = t->scale;

    for (uint16_t ci = 0; ci < t->text_len; ci++) {
        uint8_t ch = (uint8_t)t->text[ci];
        if (ch < 0x20 || ch > 0x7E) ch = 0x20;
        uint8_t row_bits = font8x8[ch - 0x20][glyph_row];
        if (row_bits == 0) continue;

        for (uint8_t bit = 0; bit < 8; bit++) {
            if (!(row_bits & (0x80 >> bit))) continue;
            uint16_t x_base = t->x_start + (uint16_t)ci * 8 * scale
                            + (uint16_t)bit * scale;
            for (uint8_t sx = 0; sx < scale; sx++) {
                uint16_t x = x_base + sx;
                if (x >= DISP_W) break;
                uint16_t bi = x / 2;
                if (x & 1)
                    row_buf[bi] = (row_buf[bi] & 0xF0) | color;
                else
                    row_buf[bi] = (row_buf[bi] & 0x0F) | (color << 4);
            }
        }
    }
}

// Apply 2px black border on left (cols 0-1) and right (cols 598-599) edges
static inline void apply_side_borders(uint8_t *row_buf)
{
    row_buf[0] = FILL_BLACK;
    row_buf[ROW_BYTES - 1] = FILL_BLACK;
}

// Render a banner row with dithered red-to-white gradient.
// Solid red from left edge to FADE_X, then Bayer-dithered fade to white.
// FADE_X set past the title text ("OpenEPaperLink" 4x ends at x=524).
#if DISP_W >= 600
#define FADE_X      530
#else
#define FADE_X      370     // "OpenEPaperLink" 3x ends at x=368
#endif
#define FADE_W      (DISP_W - BORDER - FADE_X)  // 68px fade zone

static void render_dithered_banner_row(uint16_t y, uint8_t *row_buf)
{
    row_buf[0] = FILL_BLACK;  // left border

    for (uint16_t x = BORDER; x < DISP_W - BORDER; x += 2) {
        uint8_t c0, c1;

        if (x < FADE_X) {
            c0 = COL_RED;
        } else {
            uint16_t g = (uint16_t)((x - FADE_X) * 17) / FADE_W;
            c0 = (g > bayer4[y & 3][x & 3]) ? COL_WHITE : COL_RED;
        }

        uint16_t x1 = x + 1;
        if (x1 < FADE_X) {
            c1 = COL_RED;
        } else {
            uint16_t g = (uint16_t)((x1 - FADE_X) * 17) / FADE_W;
            c1 = (g > bayer4[y & 3][x1 & 3]) ? COL_WHITE : COL_RED;
        }

        row_buf[x / 2] = (c0 << 4) | c1;
    }

    row_buf[ROW_BYTES - 1] = FILL_BLACK;  // right border
}

// --- Main splash renderer ---

void splash_display(const uint8_t *mac, uint16_t battery_mv, int8_t temp_c,
                    bool ap_found, uint8_t channel, const char *fault_str)
{
    rtt_puts("Splash...\r\n");

    // Pre-format text strings
    // MAC without label prefix — fits at 3x (23 chars × 24px = 552px)
    char mac_str[24];
    format_mac(mac_str, mac);

    char bat_temp_str[32];
    {
        char *p = bat_temp_str;
        memcpy(p, "Bat: ", 5); p += 5;
        p = fmt_u16(p, battery_mv / 1000);
        *p++ = '.';
        uint16_t frac = battery_mv % 1000;
        *p++ = '0' + (frac / 100);
        *p++ = '0' + ((frac / 10) % 10);
        *p++ = 'V';
        memcpy(p, "  Temp: ", 8); p += 8;
        p = fmt_i8(p, temp_c);
        *p++ = 'C';
        *p = '\0';
    }

    char ap_str[32];
    {
        char *p = ap_str;
        if (ap_found) {
            memcpy(p, "AP: Found (ch ", 14); p += 14;
            p = fmt_u16(p, channel);
            *p++ = ')';
        } else {
            memcpy(p, "AP: Not found", 13); p += 13;
        }
        *p = '\0';
    }

    // Text layout — banner/sub-banner text centered in bars,
    // info text at 3x for legibility, evenly spaced in white area
    text_item_t texts[NUM_TEXTS] = {
        [TXT_TITLE] = {TITLE_Y, TITLE_SCALE, COL_WHITE, "OpenEPaperLink", 0, 0},
        [TXT_MODEL] = { 88,  3, COL_WHITE, OEPL_MODEL_STR,       0, 0},
        [TXT_MAC]   = {TXT_Y_MAC,   INFO_SCALE, COL_BLACK, mac_str,      0, 0},
        [TXT_BAT]   = {TXT_Y_BAT,   INFO_SCALE, COL_BLACK, bat_temp_str, 0, 0},
        [TXT_AP]    = {TXT_Y_AP,    INFO_SCALE, ap_found ? COL_BLACK : COL_RED, ap_str, 0, 0},
        [TXT_FW]    = {TXT_Y_FW,    2, COL_BLACK, "FW " TAG_FW_VERSION_STR, 0, 0},
        [TXT_FAULT] = {TXT_Y_FAULT, 2, COL_RED,   fault_str ? fault_str : "", 0, 0},
    };
    for (uint8_t i = 0; i < NUM_TEXTS; i++)
        precompute_text(&texts[i]);

    // Wake display (full re-init)
    epd_wake();

    // Open the panel for pixel data
    epd_pixels_begin();

    // Stream DISP_H rows
    uint8_t row_buf[ROW_BYTES];

    for (uint16_t y = 0; y < DISP_H; y++) {

        if (y < BORDER || y >= DISP_H - BORDER) {
            // Top/bottom border: solid black
            memset(row_buf, FILL_BLACK, ROW_BYTES);

        } else if (y >= BANNER_Y0 && y < BANNER_Y1) {
            // Red banner with dithered fade + white title text
            render_dithered_banner_row(y, row_buf);
            overlay_text(y, row_buf, &texts[TXT_TITLE], COL_WHITE);

        } else if (y >= SUBBAR_Y0 && y < SUBBAR_Y1) {
            // Black sub-banner with white model text
            memset(row_buf, FILL_BLACK, ROW_BYTES);
            overlay_text(y, row_buf, &texts[TXT_MODEL], COL_WHITE);
            apply_side_borders(row_buf);

        } else if (y >= ACCENT_Y0 && y < ACCENT_Y1) {
            // Red accent line
            memset(row_buf, FILL_RED, ROW_BYTES);
            apply_side_borders(row_buf);

        } else if (y >= DIVIDER_Y0 && y < DIVIDER_Y1) {
            // Red divider (partial width, centered)
            memset(row_buf, FILL_WHITE, ROW_BYTES);
            memset(&row_buf[DIVIDER_X0 / 2], FILL_RED,
                   (DIVIDER_X1 - DIVIDER_X0) / 2);
            apply_side_borders(row_buf);

        } else {
            // White background with info/footer text
            memset(row_buf, FILL_WHITE, ROW_BYTES);
            for (uint8_t i = TXT_MAC; i < NUM_TEXTS; i++)
                overlay_text(y, row_buf, &texts[i], texts[i].fg);
            apply_side_borders(row_buf);
        }

        epd_pixels_row(row_buf, ROW_BYTES);
    }

    epd_pixels_end();

    rtt_puts("Splash ");
    epd_refresh_and_sleep();
}

#else   // DISP_W < 200: narrow panel driven sideways (2.9" 128x296)

// The 2.9" panel is 296 x 128 landscape, but its RAM rows are the 128 px
// short side, so the image is streamed as 296 rows of 128 px (the same
// rotated buffer the AP sends for this tag type). The splash is laid out on
// a 296 x 128 landscape canvas and each streamed row is one column of it.
// SPLASH_FLIP turns the canvas by 180 degrees if it comes out upside down.
#ifndef SPLASH_FLIP
#define SPLASH_FLIP 0
#endif
#define LAND_W  DISP_H          // 296
#define LAND_H  DISP_W          // 128

// scale: width factor. tall: rows doubled (8x16 glyphs). bold: every stroke
// one pixel wider. 1-pixel strokes of the plain 8x8 font look faint on the
// panel, so the info lines use tall + bold at width 1 (the MAC still fits).
typedef struct {
    uint8_t y, scale, tall, bold, fg;
    const char *text;
    uint16_t x, len;
} land_text_t;

static void land_text_init(land_text_t *t)
{
    t->len = 0;
    for (const char *s = t->text; *s; s++) t->len++;
    uint16_t w = t->len * 8 * t->scale;
    t->x = (LAND_W > w) ? (LAND_W - w) / 2 : 0;
}

static bool land_glyph_bit(const land_text_t *t, int16_t x, uint16_t y)
{
    if (x < (int16_t)t->x) return false;
    uint16_t dx = (uint16_t)(x - t->x) / t->scale;
    uint16_t ci = dx / 8;
    if (ci >= t->len) return false;
    uint8_t ch = (uint8_t)t->text[ci];
    if (ch < 0x20 || ch > 0x7E) ch = 0x20;
    uint8_t row = (y - t->y) / (t->scale * (t->tall ? 2 : 1));
    return (font8x8[ch - 0x20][row] & (0x80 >> (dx & 7))) != 0;
}

// Glyph pixel of t at canvas (x, y)?
static bool land_text_hit(const land_text_t *t, uint16_t x, uint16_t y)
{
    uint16_t h = 8 * t->scale * (t->tall ? 2 : 1);
    if (y < t->y || y >= t->y + h) return false;
    if (land_glyph_bit(t, (int16_t)x, y)) return true;
    return t->bold && land_glyph_bit(t, (int16_t)x - 1, y);
}

enum { LT_TITLE, LT_MODEL, LT_MAC, LT_BAT, LT_AP, LT_FAULT, LT_FW, LT_N };

static uint8_t land_pixel(const land_text_t *tx, uint16_t x, uint16_t y)
{
    if (x == 0 || y == 0 || x == LAND_W - 1 || y == LAND_H - 1) return COL_BLACK;
    if (y < 24) {                                  // red title bar
        return land_text_hit(&tx[LT_TITLE], x, y) ? COL_WHITE : COL_RED;
    }
    if (y < 40) {                                  // black model bar
        return land_text_hit(&tx[LT_MODEL], x, y) ? COL_WHITE : COL_BLACK;
    }
    for (uint8_t i = LT_MAC; i < LT_N; i++)
        if (land_text_hit(&tx[i], x, y)) return tx[i].fg;
    return COL_WHITE;
}

void splash_display(const uint8_t *mac, uint16_t battery_mv, int8_t temp_c,
                    bool ap_found, uint8_t channel, const char *fault_str)
{
    rtt_puts("Splash (2.9)...\r\n");

    char mac_str[24];
    format_mac(mac_str, mac);

    char bat_temp_str[32];
    {
        char *p = bat_temp_str;
        memcpy(p, "Bat: ", 5); p += 5;
        p = fmt_u16(p, battery_mv / 1000);
        *p++ = '.';
        uint16_t frac = battery_mv % 1000;
        *p++ = '0' + (frac / 100);
        *p++ = '0' + ((frac / 10) % 10);
        *p++ = 'V';
        memcpy(p, "  Temp: ", 8); p += 8;
        p = fmt_i8(p, temp_c);
        *p++ = 'C';
        *p = '\0';
    }

    char ap_str[32];
    {
        char *p = ap_str;
        if (ap_found) {
            memcpy(p, "AP: Found (ch ", 14); p += 14;
            p = fmt_u16(p, channel);
            *p++ = ')';
        } else {
            memcpy(p, "AP: Not found", 13); p += 13;
        }
        *p = '\0';
    }

    land_text_t tx[LT_N] = {
        //            y  scale tall bold
        [LT_TITLE] = {  4, 2, 0, 0, COL_WHITE, "OpenEPaperLink", 0, 0},
        [LT_MODEL] = { 28, 1, 0, 1, COL_WHITE, OEPL_MODEL_STR,   0, 0},
        [LT_MAC]   = { 42, 1, 1, 1, COL_BLACK, mac_str,          0, 0},
        [LT_BAT]   = { 59, 1, 1, 1, COL_BLACK, bat_temp_str,     0, 0},
        [LT_AP]    = { 76, 1, 1, 1, ap_found ? COL_BLACK : COL_RED, ap_str, 0, 0},
        [LT_FAULT] = { 93, 1, 1, 1, COL_RED,   fault_str ? fault_str : "", 0, 0},
        [LT_FW]    = {110, 1, 1, 1, COL_BLACK, "FW " TAG_FW_VERSION_STR, 0, 0},
    };
    for (uint8_t i = 0; i < LT_N; i++) land_text_init(&tx[i]);

    epd_wake();
    epd_pixels_begin();

    uint8_t row_buf[ROW_BYTES];
    for (uint16_t r = 0; r < DISP_H; r++) {
        for (uint16_t c = 0; c < DISP_W; c += 2) {
            uint8_t px[2];
            for (uint8_t k = 0; k < 2; k++) {
                uint16_t cc = c + k;
                uint16_t x = SPLASH_FLIP ? (LAND_W - 1 - r) : r;
                uint16_t y = SPLASH_FLIP ? cc : (LAND_H - 1 - cc);
                px[k] = land_pixel(tx, x, y);
            }
            row_buf[c / 2] = (uint8_t)((px[0] << 4) | px[1]);
        }
        epd_pixels_row(row_buf, ROW_BYTES);
    }

    epd_pixels_end();
    rtt_puts("Splash ");
    epd_refresh_and_sleep();
}

#endif
