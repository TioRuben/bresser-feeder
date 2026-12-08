// Bosch BMP280 / BME280 driver (I2C, normal mode).
#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    float temp_c;
    float press_hpa;
    float humidity;  // only valid when bmp280_has_humidity()
} bmp280_data_t;

esp_err_t   bmp280_init(int sda, int scl);
esp_err_t   bmp280_read(bmp280_data_t *out);
bool        bmp280_has_humidity(void);
const char *bmp280_chip_name(void);
