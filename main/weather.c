#include "weather.h"
#include <math.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "config.h"

static const char *TAG = "weather";

static SemaphoreHandle_t s_mtx;
static weather_state_t s;

// Rain accounting
static bool     s_have_last;
static float    s_last_counter;   // last cumulative value from the sensor (mm)
static float    s_day_acc;        // mm since local midnight
static uint32_t s_day_key;        // local date as YYYYMMDD, 0 = unknown
static float    s_hour_bucket[60];
static int64_t  s_hour_stamp[60]; // uptime minute each bucket belongs to
static int64_t  s_last_persist_us;
static bool     s_dirty;

static void persist(bool force)
{
    int64_t now = esp_timer_get_time();
    if (!s_dirty) return;
    if (!force && now - s_last_persist_us < 60LL * 1000000) return;
    nvs_handle_t h;
    if (nvs_open("rain", NVS_READWRITE, &h) != ESP_OK) return;
    uint32_t v;
    nvs_set_u32(h, "day", s_day_key);
    memcpy(&v, &s_day_acc, 4);
    nvs_set_u32(h, "acc", v);
    memcpy(&v, &s_last_counter, 4);
    nvs_set_u32(h, "last", v);
    nvs_set_u8(h, "hl", s_have_last);
    nvs_commit(h);
    nvs_close(h);
    s_last_persist_us = now;
    s_dirty = false;
}

static void restore(void)
{
    nvs_handle_t h;
    if (nvs_open("rain", NVS_READONLY, &h) != ESP_OK) return;
    uint32_t v;
    uint8_t hl = 0;
    if (nvs_get_u32(h, "day", &v) == ESP_OK) s_day_key = v;
    if (nvs_get_u32(h, "acc", &v) == ESP_OK) memcpy(&s_day_acc, &v, 4);
    if (nvs_get_u32(h, "last", &v) == ESP_OK) memcpy(&s_last_counter, &v, 4);
    if (nvs_get_u8(h, "hl", &hl) == ESP_OK) s_have_last = hl;
    nvs_close(h);
    ESP_LOGI(TAG, "rain restored: day=%lu acc=%.1f last=%.1f", (unsigned long)s_day_key, s_day_acc,
             s_last_counter);
}

static uint32_t today_key(void)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (tm.tm_year + 1900 < 2024) return 0;  // clock not set yet
    return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}

// Must be called with the mutex held.
static void check_day_rollover(void)
{
    uint32_t k = today_key();
    if (!k) return;
    if (s_day_key == 0) {
        s_day_key = k;  // first time we know the date: keep what was accumulated
        s_dirty = true;
    } else if (k != s_day_key) {
        ESP_LOGI(TAG, "new day %lu: daily rain reset (was %.1f mm)", (unsigned long)k, s_day_acc);
        s_day_key = k;
        s_day_acc = 0;
        s_dirty = true;
        persist(true);
    }
}

static float hour_sum(int64_t minute)
{
    float sum = 0;
    for (int i = 0; i < 60; i++)
        if (s_hour_stamp[i] > minute - 60 && s_hour_stamp[i] <= minute) sum += s_hour_bucket[i];
    return sum;
}

void weather_init(void)
{
    s_mtx = xSemaphoreCreateMutex();
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < 60; i++) s_hour_stamp[i] = -1000;
    restore();
}

float weather_dewpoint(float t, float rh)
{
    if (rh <= 0) rh = 0.1f;
    const float a = 17.62f, b = 243.12f;
    float g = logf(rh / 100.0f) + a * t / (b + t);
    return b * g / (a - g);
}

void weather_on_reading(const bresser_reading_t *r, float rssi)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    check_day_rollover();

    // Rain: the sensor sends a cumulative counter that restarts at 0 on power-up
    // (battery change) and wraps after 99999.9 mm.
    float delta = 0;
    if (s_have_last) {
        delta = r->rain_mm - s_last_counter;
        if (delta < 0) {
            if (s_last_counter > 99000 && r->rain_mm < 1000)
                delta = r->rain_mm + 100000.0f - s_last_counter;  // wrap
            else
                delta = r->rain_mm;  // sensor restarted from 0
            ESP_LOGW(TAG, "rain counter went back %.1f -> %.1f, delta %.1f", s_last_counter, r->rain_mm, delta);
        }
        if (delta > 200) {
            ESP_LOGW(TAG, "ignoring implausible rain delta %.1f mm", delta);
            delta = 0;
        }
    }
    if (!s_have_last || r->rain_mm != s_last_counter) s_dirty = true;
    s_have_last = true;
    s_last_counter = r->rain_mm;

    int64_t minute = esp_timer_get_time() / 60000000LL;
    int idx = minute % 60;
    if (s_hour_stamp[idx] != minute) {
        s_hour_stamp[idx] = minute;
        s_hour_bucket[idx] = 0;
    }
    if (delta > 0) {
        s_hour_bucket[idx] += delta;
        s_day_acc += delta;
    }

    s.valid = true;
    s.r = *r;
    s.rssi_dbm = rssi;
    s.rx_time_us = esp_timer_get_time();
    s.seq++;
    s.packets_ok++;
    s.dewpoint_c = weather_dewpoint(r->temp_c, r->humidity);
    persist(false);
    xSemaphoreGive(s_mtx);
}

void weather_on_bad_packet(bool foreign, uint16_t id)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (foreign) {
        s.packets_foreign++;
        s.last_foreign_id = id;
    } else {
        s.packets_bad++;
    }
    xSemaphoreGive(s_mtx);
}

void weather_on_noise(float dbm)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s.noise_dbm = dbm;
    xSemaphoreGive(s_mtx);
}

void weather_on_indoor(const char *chip, float t, float p, bool has_hum, float hum)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s.indoor_ok = true;
    s.indoor_chip = chip;
    s.indoor_temp_c = t + g_cfg.indoor_temp_offset;
    s.indoor_has_humidity = has_hum;
    s.indoor_hum = hum;
    s.pressure_hpa = p;
    // Reduce to sea level using the outdoor temperature when available.
    float tc = s.valid ? s.r.temp_c : 15.0f;
    float h = g_cfg.altitude_m;
    s.slp_hpa = p * powf(1.0f - 0.0065f * h / (tc + 0.0065f * h + 273.15f), -5.257f);
    xSemaphoreGive(s_mtx);
}

void weather_on_indoor_lost(void)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s.indoor_ok = false;
    xSemaphoreGive(s_mtx);
}

void weather_get(weather_state_t *out)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    check_day_rollover();
    persist(false);
    s.rain_hour_mm = hour_sum(esp_timer_get_time() / 60000000LL);
    s.rain_day_mm = s_day_acc;
    *out = s;
    xSemaphoreGive(s_mtx);
}

int weather_age_s(void)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int age = s.valid ? (int)((esp_timer_get_time() - s.rx_time_us) / 1000000) : -1;
    xSemaphoreGive(s_mtx);
    return age;
}
