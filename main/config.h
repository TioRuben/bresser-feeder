// Persistent configuration (NVS), with defaults taken from .env at build time.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char     wifi_ssid[33];
    char     wifi_pass[65];
    char     hostname[32];
    char     web_user[32];      // HTTP Basic auth, empty = no auth
    char     web_pass[64];

    bool     awekas_enabled;
    char     awekas_url[160];   // full URL incl. path
    char     awekas_id[32];
    char     awekas_key[80];
    uint16_t awekas_interval;   // seconds, 0 = on every sensor packet

    bool     wu_enabled;
    char     wu_id[32];
    char     wu_key[64];
    uint16_t wu_interval;       // seconds

    float    altitude_m;
    char     tz[64];            // POSIX TZ string (for daily rain reset)
    uint16_t sensor_id;         // 0 = accept any 7-in-1 sensor
    float    lux_per_wm2;       // lux -> W/m2 conversion factor
    float    indoor_temp_offset;// added to the BMP280 temperature
    uint8_t  indoor_humidity;   // sent when no humidity sensor is fitted
} app_config_t;

extern app_config_t g_cfg;

void config_load(void);
bool config_save(const app_config_t *c);
bool config_has_wifi(void);
