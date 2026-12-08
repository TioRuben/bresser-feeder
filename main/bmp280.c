// BMP280 / BME280 driver. Compensation formulas from the Bosch datasheets
// (BMP280 rev 1.19 section 8.2, BME280 rev 1.6 section 4.2.3).
#include "bmp280.h"
#include <string.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "bmp280";

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static uint8_t s_chip_id;

static struct {
    uint16_t T1; int16_t T2, T3;
    uint16_t P1; int16_t P2, P3, P4, P5, P6, P7, P8, P9;
    uint8_t H1, H3; int16_t H2, H4, H5; int8_t H6;
} cal;
static int32_t t_fine;

static esp_err_t rd(uint8_t reg, uint8_t *buf, size_t n)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, n, 100);
}

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_dev, b, 2, 100);
}

bool bmp280_has_humidity(void) { return s_chip_id == 0x60; }

const char *bmp280_chip_name(void)
{
    switch (s_chip_id) {
    case 0x60: return "BME280";
    case 0x56: case 0x57: case 0x58: return "BMP280";
    default: return "none";
    }
}

esp_err_t bmp280_init(int sda, int scl)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_1, .sda_io_num = sda, .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (!s_bus) ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &s_bus));  // init may be retried
    if (s_dev) {
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
    }

    uint8_t addr = 0;
    if (i2c_master_probe(s_bus, 0x76, 50) == ESP_OK) addr = 0x76;
    else if (i2c_master_probe(s_bus, 0x77, 50) == ESP_OK) addr = 0x77;
    if (!addr) {
        ESP_LOGW(TAG, "no sensor found at 0x76/0x77");
        return ESP_ERR_NOT_FOUND;
    }
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr,
                               .scl_speed_hz = 100000 };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_bus, &dc, &s_dev));

    if (rd(0xD0, &s_chip_id, 1) != ESP_OK) return ESP_FAIL;
    if (strcmp(bmp280_chip_name(), "none") == 0) {
        ESP_LOGW(TAG, "unknown chip id 0x%02x", s_chip_id);
        return ESP_ERR_NOT_SUPPORTED;
    }
    wr(0xE0, 0xB6);  // soft reset
    vTaskDelay(pdMS_TO_TICKS(10));

    uint8_t c[26];
    if (rd(0x88, c, 26) != ESP_OK) return ESP_FAIL;
    cal.T1 = c[0] | c[1] << 8;   cal.T2 = c[2] | c[3] << 8;   cal.T3 = c[4] | c[5] << 8;
    cal.P1 = c[6] | c[7] << 8;   cal.P2 = c[8] | c[9] << 8;   cal.P3 = c[10] | c[11] << 8;
    cal.P4 = c[12] | c[13] << 8; cal.P5 = c[14] | c[15] << 8; cal.P6 = c[16] | c[17] << 8;
    cal.P7 = c[18] | c[19] << 8; cal.P8 = c[20] | c[21] << 8; cal.P9 = c[22] | c[23] << 8;
    if (bmp280_has_humidity()) {
        uint8_t h[7];
        cal.H1 = c[25];
        rd(0xE1, h, 7);
        cal.H2 = h[0] | h[1] << 8;
        cal.H3 = h[2];
        cal.H4 = (int16_t)((int8_t)h[3] * 16) | (h[4] & 0x0F);
        cal.H5 = (int16_t)((int8_t)h[5] * 16) | (h[4] >> 4);
        cal.H6 = (int8_t)h[6];
        wr(0xF2, 0x01);  // humidity oversampling x1 (must precede ctrl_meas)
    }
    wr(0xF5, (5 << 5) | (4 << 2));        // standby 1000 ms, IIR filter x16
    wr(0xF4, (2 << 5) | (5 << 2) | 0x03); // osrs_t x2, osrs_p x16, normal mode
    ESP_LOGI(TAG, "%s (id 0x%02x) at 0x%02x", bmp280_chip_name(), s_chip_id, addr);
    return ESP_OK;
}

esp_err_t bmp280_read(bmp280_data_t *out)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    uint8_t d[8] = { 0 };
    esp_err_t err = rd(0xF7, d, bmp280_has_humidity() ? 8 : 6);
    if (err != ESP_OK) return err;
    int32_t adc_P = (d[0] << 12) | (d[1] << 4) | (d[2] >> 4);
    int32_t adc_T = (d[3] << 12) | (d[4] << 4) | (d[5] >> 4);
    if (adc_T == 0x80000) return ESP_ERR_INVALID_RESPONSE;  // measurement skipped / not ready

    int32_t v1 = ((((adc_T >> 3) - ((int32_t)cal.T1 << 1))) * cal.T2) >> 11;
    int32_t v2 = (((((adc_T >> 4) - (int32_t)cal.T1) * ((adc_T >> 4) - (int32_t)cal.T1)) >> 12) * cal.T3) >> 14;
    t_fine = v1 + v2;
    out->temp_c = ((t_fine * 5 + 128) >> 8) / 100.0f;

    int64_t p1 = (int64_t)t_fine - 128000;
    int64_t p2 = p1 * p1 * cal.P6;
    p2 = p2 + ((p1 * cal.P5) << 17);
    p2 = p2 + ((int64_t)cal.P4 << 35);
    p1 = ((p1 * p1 * cal.P3) >> 8) + ((p1 * cal.P2) << 12);
    p1 = ((((int64_t)1) << 47) + p1) * cal.P1 >> 33;
    if (p1 == 0) return ESP_ERR_INVALID_RESPONSE;
    int64_t p = 1048576 - adc_P;
    p = (((p << 31) - p2) * 3125) / p1;
    p1 = ((int64_t)cal.P9 * (p >> 13) * (p >> 13)) >> 25;
    p2 = ((int64_t)cal.P8 * p) >> 19;
    p = ((p + p1 + p2) >> 8) + ((int64_t)cal.P7 << 4);
    out->press_hpa = (uint32_t)p / 25600.0f;

    out->humidity = 0;
    if (bmp280_has_humidity()) {
        int32_t adc_H = (d[6] << 8) | d[7];
        int32_t x = t_fine - 76800;
        x = (((((adc_H << 14) - ((int32_t)cal.H4 << 20) - ((int32_t)cal.H5 * x)) + 16384) >> 15) *
             (((((((x * cal.H6) >> 10) * (((x * cal.H3) >> 11) + 32768)) >> 10) + 2097152) * cal.H2 + 8192) >> 14));
        x = x - (((((x >> 15) * (x >> 15)) >> 7) * cal.H1) >> 4);
        x = x < 0 ? 0 : x;
        x = x > 419430400 ? 419430400 : x;
        out->humidity = (x >> 12) / 1024.0f;
    }
    return ESP_OK;
}
