// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Nathan Bigelow
#ifndef OEPL_EPD_H
#define OEPL_EPD_H

// One place that picks the panel driver for the build target, and a small
// set of calls the image paths (splash, raw download, zlib) use to feed it.
//
// The callers produce 4bpp rows (0x0 black, 0x3 white, 0x4 red per nibble),
// which is the UC8159's native pixel format. For the UC8159 the calls below
// are the same SPI traffic the callers used to send themselves. The SSD16xx
// driver (4.2", 2.9") turns each row into its two 1bpp RAM planes as it arrives.
//
//   epd_wake();                       // reset + init the panel
//   epd_pixels_begin();
//   for each of DISPLAY_HEIGHT rows: epd_pixels_row(row, DISPLAY_WIDTH / 2);
//   epd_pixels_end();
//   epd_refresh_and_sleep();          // or epd_sleep() to drop the frame

#include <stdint.h>
#include <stddef.h>

#if defined(OEPL_DISPLAY_SSD1619_400X300) || defined(OEPL_DISPLAY_SSD1619_128X296)

#include "drivers/oepl_display_driver_ssd1619.h"

static inline void epd_wake(void)                 { ssd1619_wake(); }
static inline void epd_sleep(void)                { ssd1619_sleep(); }
static inline void epd_refresh_and_sleep(void)    { ssd1619_refresh_and_sleep(); }
static inline void epd_pixels_begin(void)         { ssd1619_pixels_begin(); }
static inline void epd_pixels_row(const uint8_t *row, size_t len) { ssd1619_pixels_row(row, len); }
static inline void epd_pixels_end(void)           { }

#else

#include "drivers/oepl_display_driver_uc8159_600x448.h"
#include "oepl_hw_abstraction_cc2630.h"

static inline void epd_wake(void)                 { uc8159_wake(); }
static inline void epd_sleep(void)                { uc8159_sleep(); }
static inline void epd_refresh_and_sleep(void)    { uc8159_refresh_and_sleep(); }

// DTM1 (cmd 0x10), then hold CS for the rows
static inline void epd_pixels_begin(void)
{
    oepl_hw_gpio_set(15, false);  // DC = command
    oepl_hw_spi_cs_assert();
    { uint8_t c = 0x10; oepl_hw_spi_send_raw(&c, 1); }
    oepl_hw_gpio_set(15, true);   // DC = data
}
static inline void epd_pixels_row(const uint8_t *row, size_t len) { oepl_hw_spi_send_raw(row, len); }
static inline void epd_pixels_end(void)           { oepl_hw_spi_cs_deassert(); }

#endif

#endif // OEPL_EPD_H
