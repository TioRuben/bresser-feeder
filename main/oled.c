#include "oled.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

extern const uint8_t font5x7[96][5];

static const char *TAG = "oled";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static uint8_t s_fb[8][128];
static bool s_ok;

static esp_err_t cmds(const uint8_t *c, size_t n)
{
    uint8_t buf[32];
    buf[0] = 0x00;  // control byte: command stream
    memcpy(&buf[1], c, n);
    return i2c_master_transmit(s_dev, buf, n + 1, 100);
}

esp_err_t oled_init(void)
{
    // Vext (active low) powers the display
    gpio_config_t o = { .pin_bit_mask = (1ULL << PIN_VEXT) | (1ULL << PIN_OLED_RST), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&o);
    gpio_set_level(PIN_VEXT, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(PIN_OLED_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_OLED_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));

    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0, .sda_io_num = PIN_OLED_SDA, .scl_io_num = PIN_OLED_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &s_bus));
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = OLED_I2C_ADDR,
                               .scl_speed_hz = 400000 };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_bus, &dc, &s_dev));

    static const uint8_t init[] = {
        0xAE,             // display off
        0xD5, 0x80,       // clock divide
        0xA8, 0x3F,       // multiplex 64
        0xD3, 0x00,       // display offset
        0x40,             // start line 0
        0x8D, 0x14,       // charge pump on
        0x20, 0x00,       // horizontal addressing
        0xA1,             // segment remap
        0xC8,             // COM scan descending
        0xDA, 0x12,       // COM pins
        0x81, 0xCF,       // contrast
        0xD9, 0xF1,       // precharge
        0xDB, 0x40,       // VCOMH
        0xA4, 0xA6,       // resume RAM, normal (not inverted)
    };
    esp_err_t err = cmds(init, sizeof(init));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "display not responding: %s", esp_err_to_name(err));
        return err;
    }
    s_ok = true;
    oled_clear();
    oled_flush();
    return ESP_OK;
}

void oled_clear(void) { memset(s_fb, 0, sizeof(s_fb)); }

void oled_text(int row, int x, const char *s)
{
    if (row < 0 || row >= OLED_ROWS) return;
    for (; *s && x <= 128 - 5; s++, x += 6) {
        uint8_t c = (uint8_t)*s;
        if (c < 0x20 || c > 0x7F) c = '?';
        memcpy(&s_fb[row][x], font5x7[c - 0x20], 5);
        if (x + 5 < 128) s_fb[row][x + 5] = 0;
    }
}

void oled_printf(int row, const char *fmt, ...)
{
    char buf[OLED_COLS + 8];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[OLED_COLS] = 0;
    oled_text(row, 0, buf);
}

void oled_invert_row(int row)
{
    if (row < 0 || row >= OLED_ROWS) return;
    for (int x = 0; x < 128; x++) s_fb[row][x] ^= 0xFF;
}

void oled_flush(void)
{
    if (!s_ok) return;
    static const uint8_t win[] = { 0x21, 0, 127, 0x22, 0, 7 };
    cmds(win, sizeof(win));
    uint8_t buf[129];
    buf[0] = 0x40;  // control byte: data stream
    for (int p = 0; p < 8; p++) {
        memcpy(&buf[1], s_fb[p], 128);
        i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
    }
}

void oled_set_on(bool on)
{
    if (!s_ok) return;
    uint8_t c = on ? 0xAF : 0xAE;
    cmds(&c, 1);
}
