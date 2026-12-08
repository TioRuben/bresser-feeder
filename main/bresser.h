// Decoder for the Bresser 7-in-1 weather sensor (868 MHz).
// Ported to C from BresserWeatherSensorReceiver by matthias-bs (MIT License),
// which itself is based on the rtl_433 bresser_7in1 decoder.
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define BRESSER_PAYLOAD_LEN 27  // incl. the trailing sync byte 0xD4 at index 0

typedef enum {
    BRESSER_OK = 0,
    BRESSER_ERR_SYNC,    // first byte is not 0xD4
    BRESSER_ERR_DIGEST,  // LFSR digest mismatch (noise or another protocol)
    BRESSER_ERR_TYPE,    // valid frame but not a weather sensor
} bresser_status_t;

typedef struct {
    uint16_t id;
    uint8_t  type;           // 1 = 7-in-1 weather, 12 = 3-in-1, 13 = 8-in-1
    uint8_t  channel;
    bool     startup;        // sensor recently powered up
    bool     battery_ok;
    float    temp_c;
    uint8_t  humidity;       // %
    float    wind_dir_deg;
    float    wind_gust_ms;
    float    wind_avg_ms;
    float    rain_mm;        // cumulative counter since sensor power-up
    float    light_lux;
    float    uv_index;
    bool     has_wind_light; // false for the 3-in-1 rain gauge
} bresser_reading_t;

// raw: bytes as received from the radio (first byte should be 0xD4).
bresser_status_t bresser_decode(const uint8_t *raw, uint8_t len, bresser_reading_t *out);
