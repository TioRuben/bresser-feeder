// Bresser 7-in-1 decoder. Ported from BresserWeatherSensorReceiver
// (https://github.com/matthias-bs/BresserWeatherSensorReceiver, MIT License,
// Copyright (c) 2022 matthias-bs), derived from rtl_433 (bresser_7in1.c).
#include "bresser.h"
#include <string.h>

#define TYPE_WEATHER1 1
#define TYPE_WEATHER3 12
#define TYPE_WEATHER8 13

static uint16_t lfsr_digest16(const uint8_t *msg, unsigned bytes, uint16_t gen, uint16_t key)
{
    uint16_t sum = 0;
    for (unsigned k = 0; k < bytes; ++k) {
        uint8_t data = msg[k];
        for (int i = 7; i >= 0; --i) {
            if ((data >> i) & 1) sum ^= key;
            if (key & 1)
                key = (key >> 1) ^ gen;
            else
                key = (key >> 1);
        }
    }
    return sum;
}

#define HI(b) ((b) >> 4)
#define LO(b) ((b) & 0x0F)

bresser_status_t bresser_decode(const uint8_t *raw, uint8_t len, bresser_reading_t *out)
{
    if (len < BRESSER_PAYLOAD_LEN || raw[0] != 0xD4) return BRESSER_ERR_SYNC;
    const uint8_t *msg = &raw[1];
    const unsigned n = BRESSER_PAYLOAD_LEN - 1;

    uint8_t w[BRESSER_PAYLOAD_LEN];
    for (unsigned i = 0; i < n; i++) w[i] = msg[i] ^ 0xAA;  // de-whitening

    uint16_t chk = (w[0] << 8) | w[1];
    uint16_t dig = lfsr_digest16(&w[2], 23, 0x8810, 0xBA95);
    if ((chk ^ dig) != 0x6DF1) return BRESSER_ERR_DIGEST;

    memset(out, 0, sizeof(*out));
    out->id = (w[2] << 8) | w[3];
    out->type = msg[6] >> 4;               // raw (whitened) nibble, as in rtl_433
    out->startup = (msg[6] & 0x08) == 0;
    out->channel = msg[6] & 0x07;
    out->battery_ok = !((w[15] & 0x06) == 0x06);

    if (out->type != TYPE_WEATHER1 && out->type != TYPE_WEATHER3 && out->type != TYPE_WEATHER8)
        return BRESSER_ERR_TYPE;

    out->has_wind_light = out->type != TYPE_WEATHER3;
    int wdir = HI(w[4]) * 100 + LO(w[4]) * 10 + HI(w[5]);
    int wgst = HI(w[7]) * 100 + LO(w[7]) * 10 + HI(w[8]);
    int wavg = LO(w[8]) * 100 + HI(w[9]) * 10 + LO(w[9]);
    int rain = HI(w[10]) * 100000 + LO(w[10]) * 10000 + HI(w[11]) * 1000 + LO(w[11]) * 100 +
               HI(w[12]) * 10 + LO(w[12]);
    int temp = HI(w[14]) * 100 + LO(w[14]) * 10 + HI(w[15]);
    int hum = HI(w[16]) * 10 + LO(w[16]);
    int lux = HI(w[17]) * 100000 + LO(w[17]) * 10000 + HI(w[18]) * 1000 + LO(w[18]) * 100 +
              HI(w[19]) * 10 + LO(w[19]);
    int uv = HI(w[20]) * 100 + LO(w[20]) * 10 + HI(w[21]);

    out->temp_c = (temp > 600 ? temp - 1000 : temp) * 0.1f;
    out->humidity = hum;
    out->wind_dir_deg = wdir;
    out->wind_gust_ms = wgst * 0.1f;
    out->wind_avg_ms = wavg * 0.1f;
    out->rain_mm = rain * 0.1f;
    out->light_lux = lux;
    out->uv_index = uv * 0.1f;
    return BRESSER_OK;
}
