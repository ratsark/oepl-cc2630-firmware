// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Nathan Bigelow
#ifndef OEPL_DISPLAY_DRIVER_SSD1619_H
#define OEPL_DISPLAY_DRIVER_SSD1619_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Solum CC2630 tags with a Holitech HINK panel and an SSD1619-class controller
// (Solomon command set: 0x12 reset, 0x24/0x26 RAM planes, 0x22/0x20 update).
// Same board pins as the TG-GR6000N/TG-GR7500C. DISPLAY_WIDTH is the RAM row
// (source) length, DISPLAY_HEIGHT the number of gates.
//
//   TG-GR4200C  4.2" 400x300 BWR, HINK-E042A11. hwType 0x34 (SOLUM_M3_BWR_42,
//               400x300 BWR, zlib capable).
//   TG-GR2900C  2.9" 296x128 BWR, HINK-E029A14. The RAM rows are the short
//               side, so the panel takes 296 rows of 128 px: exactly the
//               rotated buffer the AP sends for hwType 0x01 (SOLUM_29_SSD1619,
//               296x128 BWR, rotatebuffer 1, no zlib).
#if defined(OEPL_DISPLAY_SSD1619_128X296)
#define DISPLAY_WIDTH           128
#define DISPLAY_HEIGHT          296
#define OEPL_HW_TYPE            0x01
#define OEPL_MODEL_STR          "CC2630 2.9\" BWR"
#else
#define DISPLAY_WIDTH           400
#define DISPLAY_HEIGHT          300
#define OEPL_HW_TYPE            0x34
#define OEPL_MODEL_STR          "CC2630 4.2\" BWR"
#endif
// Old names, kept so existing code reads the same
#define DISPLAY_WIDTH_600X448   DISPLAY_WIDTH
#define DISPLAY_HEIGHT_600X448  DISPLAY_HEIGHT
#define DISPLAY_BPP             4    // callers still hand over 4bpp rows

// Orientation knobs, for when the first picture comes out mirrored.
// The stock firmware fills the RAM from the last gate down to 0 (data entry
// mode 0x01). On the TG-GR4200C image row 0 belongs in RAM row 0; the 2.9"
// uses the same setting until a test shows otherwise.
#ifndef SSD1619_ROW0_AT_TOP
#define SSD1619_ROW0_AT_TOP     1    // 1: image row 0 -> RAM row 0 (right way up on the TG-GR4200C)
#endif
#ifndef SSD1619_MIRROR_X
#define SSD1619_MIRROR_X        0    // 1: reverse the pixel order in each row
#endif

void ssd1619_init(void);
void ssd1619_wake(void);               // reset + init
void ssd1619_sleep(void);              // deep sleep, panel unpowered
void ssd1619_refresh_and_sleep(void);  // full refresh, wait, sleep
void ssd1619_pixels_begin(void);
void ssd1619_pixels_row(const uint8_t *row_4bpp, size_t len);

#endif // OEPL_DISPLAY_DRIVER_SSD1619_H
