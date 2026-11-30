// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Nathan Bigelow
// -----------------------------------------------------------------------------
//  SSD1619-class E-Paper Display Driver for TG-GR4200C (400x300 BWR) and
//  TG-GR2900C (296x128 BWR, driven as 128 px x 296 rows)
//
//  The init sequence is the one the stock TG-GR4200C and TG-GR2900C firmware
//  send to their SSD panel variant (identical apart from the panel size) (the same firmware also carries a UC8176 driver for a
//  second panel option; this tag has a HINK-E042A11, a Solomon panel):
//
//    HW reset, 0x12 SW reset, wait BUSY
//    74 54 / 7E 3B             analog / digital block control
//    2B 04 63
//    0C 8F 8F 8F 3F            booster soft start
//    01 h-1 00                 driver output: DISPLAY_HEIGHT gates
//    11 01                     data entry: X increment, Y decrement
//    44 00 w/8-1               RAM X (4.2": 0..49, 2.9": 0..15)
//    45 h-1 00 00              RAM Y (4.2": 299..0, 2.9": 295..0)
//    3C 01                     border waveform
//    18 80                     internal temperature sensor
//    22 B1, 20, wait BUSY      load temperature + LUT
//    ... 24 (B/W plane), 26 (red plane) ...
//    22 C7, 20, wait BUSY      full refresh
//    10 01                     deep sleep
//
//  Not reproduced: the stock firmware reads the temperature back (0x1A) and
//  below 10 C sends extra 3D/3E/3F/72 values. Reading the panel needs the
//  DIR line dance; leave it out until a cold refresh shows it is needed.
//
//  RAM polarity: 0x24 bit 1 = white, 0 = black. 0x26 bit 1 = red.
//  BUSY: HIGH = busy (Solomon), the opposite of the UC8159.
//
//  Pins (stock firmware analysis, same as TG-GR6000N/TG-GR7500C):
//    DIO9=MOSI, DIO8=MISO, DIO10=CLK, DIO20=CS, DIO15=DC, DIO13=BUSY, DIO14=RST
// -----------------------------------------------------------------------------

#include "oepl_display_driver_ssd1619.h"
#include "oepl_hw_abstraction_cc2630.h"
#include "rtt.h"
#include <string.h>

#define PIN_DC          15
#define PIN_BUSY        13
#define PIN_RST         14

#define ROW_BYTES       (DISPLAY_WIDTH / 8)   // 50 (4.2"), 16 (2.9")

static bool initialized = false;
static uint16_t pix_row;                      // next image row to write

// -----------------------------------------------------------------------------
//                          Low-level helpers
// -----------------------------------------------------------------------------

static inline bool busy(void)
{
    return oepl_hw_gpio_get(PIN_BUSY);
}

// Wait for BUSY LOW (idle). Returns the time waited, or timeout_ms.
static uint32_t wait_idle(uint32_t timeout_ms, const char *label)
{
    uint32_t t;
    for (t = 0; t < timeout_ms; t += 10) {
        if (!busy()) break;
        oepl_hw_delay_ms(10);
    }
    rtt_puts(label);
    rtt_puts(t < timeout_ms ? " OK@" : " TO@");
    rtt_put_hex32(t);
    rtt_puts("\r\n");
    return t;
}

static void epd_cmd(uint8_t c)
{
    oepl_hw_gpio_set(PIN_DC, false);
    oepl_hw_spi_cs_assert();
    oepl_hw_spi_send_raw(&c, 1);
    oepl_hw_spi_cs_deassert();
}

static void epd_write(uint8_t c, const uint8_t *data, uint16_t len)
{
    oepl_hw_gpio_set(PIN_DC, false);
    oepl_hw_spi_cs_assert();
    oepl_hw_spi_send_raw(&c, 1);
    if (len > 0) {
        oepl_hw_gpio_set(PIN_DC, true);
        oepl_hw_spi_send_raw(data, len);
    }
    oepl_hw_spi_cs_deassert();
}

// Point the RAM address counters at the start of one RAM row
static void set_ram_row(uint16_t ram_y)
{
    { uint8_t d[] = {0x00}; epd_write(0x4E, d, 1); }
    { uint8_t d[] = {(uint8_t)(ram_y & 0xFF), (uint8_t)(ram_y >> 8)}; epd_write(0x4F, d, 2); }
}

// -----------------------------------------------------------------------------
//                          Public Functions
// -----------------------------------------------------------------------------

void ssd1619_init(void)
{
    if (initialized) return;

    rtt_puts("\r\n=== EPD SSD1619 ===\r\n");

    oepl_hw_gpio_init();
    oepl_hw_spi_init();
    oepl_hw_epd_power(true);
    oepl_hw_delay_ms(10);

    // Reset like the stock firmware: RST pulse, SW reset, retry while BUSY
    for (uint8_t tries = 0; tries < 5; tries++) {
        oepl_hw_gpio_set(PIN_RST, false);
        oepl_hw_delay_ms(10);
        oepl_hw_gpio_set(PIN_RST, true);
        oepl_hw_delay_ms(10);
        epd_cmd(0x12);                       // SW reset
        oepl_hw_delay_ms(10);
        if (wait_idle(1000, "SWRST") < 1000) break;
    }

    { uint8_t d[] = {0x54}; epd_write(0x74, d, 1); }
    { uint8_t d[] = {0x3B}; epd_write(0x7E, d, 1); }
    { uint8_t d[] = {0x04, 0x63}; epd_write(0x2B, d, 2); }
    { uint8_t d[] = {0x8F, 0x8F, 0x8F, 0x3F}; epd_write(0x0C, d, 4); }
    { uint8_t d[] = {(DISPLAY_HEIGHT - 1) & 0xFF, (DISPLAY_HEIGHT - 1) >> 8, 0x00};
      epd_write(0x01, d, 3); }
    { uint8_t d[] = {0x01}; epd_write(0x11, d, 1); }
    { uint8_t d[] = {0x00, ROW_BYTES - 1}; epd_write(0x44, d, 2); }
    { uint8_t d[] = {(DISPLAY_HEIGHT - 1) & 0xFF, (DISPLAY_HEIGHT - 1) >> 8, 0x00, 0x00};
      epd_write(0x45, d, 4); }
    { uint8_t d[] = {0x01}; epd_write(0x3C, d, 1); }
    { uint8_t d[] = {0x80}; epd_write(0x18, d, 1); }
    { uint8_t d[] = {0xB1}; epd_write(0x22, d, 1); }
    epd_cmd(0x20);
    wait_idle(2000, "LUT");

    initialized = true;
    rtt_puts("SSD1619 init OK\r\n");
}

void ssd1619_wake(void)
{
    initialized = false;
    ssd1619_init();
}

void ssd1619_pixels_begin(void)
{
    pix_row = 0;
}

// One image row as 4bpp nibbles (0x0 black, 0x3 white, 0x4 red), written to
// the same RAM row of both planes.
void ssd1619_pixels_row(const uint8_t *row_4bpp, size_t len)
{
    if (pix_row >= DISPLAY_HEIGHT) return;
    uint8_t bw[ROW_BYTES];
    uint8_t red[ROW_BYTES];
    memset(bw, 0xFF, sizeof(bw));
    memset(red, 0x00, sizeof(red));

    size_t px = len * 2;
    if (px > DISPLAY_WIDTH) px = DISPLAY_WIDTH;
    for (size_t x = 0; x < px; x++) {
        uint8_t nib = (x & 1) ? (row_4bpp[x / 2] & 0x0F) : (row_4bpp[x / 2] >> 4);
        size_t dx = SSD1619_MIRROR_X ? (DISPLAY_WIDTH - 1 - x) : x;
        uint8_t mask = (uint8_t)(0x80 >> (dx & 7));
        if (nib == 0x4) {
            red[dx / 8] |= mask;              // red, B/W stays white
        } else if (nib != 0x3) {
            bw[dx / 8] &= (uint8_t)~mask;     // black
        }
    }

    uint16_t ram_y = SSD1619_ROW0_AT_TOP ? pix_row : (uint16_t)(DISPLAY_HEIGHT - 1 - pix_row);
    set_ram_row(ram_y);
    epd_write(0x24, bw, ROW_BYTES);
    set_ram_row(ram_y);
    epd_write(0x26, red, ROW_BYTES);
    pix_row++;
}

void ssd1619_sleep(void)
{
    { uint8_t d[] = {0x01}; epd_write(0x10, d, 1); }   // deep sleep mode 1
    oepl_hw_delay_ms(10);
    oepl_hw_epd_power(false);
    oepl_hw_epd_pins_off();
    initialized = false;
}

// A BWR refresh takes ~15-20 s. BUSY goes HIGH for the whole refresh. If it
// never rises (line not working), wait a fixed time instead of returning at
// once: XferComplete must not go out during the refresh's current peak.
#define REFRESH_FALLBACK_MS 25000
#define REFRESH_MAX_MS      40000
void ssd1619_refresh_and_sleep(void)
{
    { uint8_t d[] = {0xC7}; epd_write(0x22, d, 1); }
    epd_cmd(0x20);
    rtt_puts("REF...");

    bool seen_busy = false;
    uint32_t t;
    for (t = 0; t < REFRESH_MAX_MS; t += 10) {
        bool b = busy();
        if (b) seen_busy = true;
        if (seen_busy && !b) break;
        if (!seen_busy && t >= 200) break;  // never went busy
        oepl_hw_delay_ms(10);
    }
    if (!seen_busy) {
        rtt_puts(" BUSY never high, fixed wait");
        oepl_hw_delay_ms(REFRESH_FALLBACK_MS);
    }
    rtt_puts(" REF done @");
    rtt_put_hex32(t);
    rtt_puts("ms\r\n");
    ssd1619_sleep();
}
