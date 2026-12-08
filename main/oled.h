// SSD1306 128x64 framebuffer driver with a 5x7 text font (21 columns x 8 rows).
#pragma once
#include <stdbool.h>
#include "esp_err.h"

#define OLED_COLS 21
#define OLED_ROWS 8

esp_err_t oled_init(void);
void oled_clear(void);
// Draw text at character row (0..7) and pixel column x. '\x7f' is the degree sign.
void oled_text(int row, int x, const char *s);
void oled_printf(int row, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void oled_invert_row(int row);
void oled_flush(void);
void oled_set_on(bool on);
