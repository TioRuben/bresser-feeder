// Shared weather state: latest sensor reading, indoor data and rain accounting.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "bresser.h"

#define WEATHER_STALE_S 300  // outdoor data older than this is not uploaded

typedef struct {
    // Outdoor sensor
    bool     valid;
    bresser_reading_t r;
    int64_t  rx_time_us;      // esp_timer time of last good packet
    float    rssi_dbm;
    uint32_t seq;             // increments on every accepted reading
    uint32_t packets_ok;
    uint32_t packets_bad;     // digest errors (noise / other protocols)
    uint32_t packets_foreign; // valid frames from other sensor IDs
    uint16_t last_foreign_id;
    float    noise_dbm;

    // Derived
    float    dewpoint_c;
    float    rain_hour_mm;    // past 60 minutes
    float    rain_day_mm;     // since local midnight

    // Indoor (BMP280/BME280)
    bool     indoor_ok;
    bool     indoor_has_humidity;
    const char *indoor_chip;
    float    indoor_temp_c;
    float    indoor_hum;
    float    pressure_hpa;    // station pressure
    float    slp_hpa;         // reduced to sea level
} weather_state_t;

void  weather_init(void);
void  weather_on_reading(const bresser_reading_t *r, float rssi_dbm);
void  weather_on_bad_packet(bool foreign, uint16_t id);
void  weather_on_noise(float dbm);
void  weather_on_indoor(const char *chip, float temp_c, float press_hpa, bool has_hum, float hum);
void  weather_on_indoor_lost(void);
void  weather_get(weather_state_t *out);
// Seconds since the last good packet, or -1 if none yet.
int   weather_age_s(void);
float weather_dewpoint(float t_c, float rh);
