#include "uploader.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "config.h"
#include "weather.h"
#include "wifi.h"

static const char *TAG = "upload";

#define WU_URL "https://weatherstation.wunderground.com/weatherstation/updateweatherstation.php"
#define AWEKAS_PATH "weatherstation/updateweatherstation.php"
#define SOFTWARE "bresserfeeder-1.0"

static SemaphoreHandle_t s_mtx;
static upload_status_t s_st[SVC_COUNT];
static uint32_t s_sent_seq[SVC_COUNT];

static inline float c2f(float c) { return c * 1.8f + 32.0f; }
static inline float ms2mph(float ms) { return ms * 2.236936f; }
static inline float mm2in(float mm) { return mm / 25.4f; }
static inline float hpa2inhg(float h) { return h * 0.0295299830714f; }

// Append "&key=value" with URL encoding of value.
static void add(char *buf, size_t len, const char *key, const char *val)
{
    size_t n = strlen(buf);
    n += snprintf(buf + n, len > n ? len - n : 0, "%s%s=", strchr(buf, '?') ? "&" : "?", key);
    for (const char *p = val; *p && n + 4 < len; p++) {
        unsigned char c = *p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            buf[n++] = c;
        else
            n += snprintf(buf + n, len - n, "%%%02X", c);
    }
    buf[n < len ? n : len - 1] = 0;
}

static void addf(char *buf, size_t len, const char *key, const char *fmt, double v)
{
    char tmp[24];
    snprintf(tmp, sizeof(tmp), fmt, v);
    add(buf, len, key, tmp);
}

// Only values that are actually measured are sent; missing ones are left out.
static void add_measurements(char *u, size_t n, const weather_state_t *w)
{
    const bresser_reading_t *r = &w->r;
    if (w->indoor_ok) addf(u, n, "baromin", "%.3f", hpa2inhg(w->slp_hpa));
    addf(u, n, "tempf", "%.1f", c2f(r->temp_c));
    addf(u, n, "dewptf", "%.1f", c2f(w->dewpoint_c));
    addf(u, n, "humidity", "%.0f", r->humidity);
    if (r->has_wind_light) {
        addf(u, n, "windspeedmph", "%.1f", ms2mph(r->wind_avg_ms));
        addf(u, n, "windgustmph", "%.1f", ms2mph(r->wind_gust_ms));
        addf(u, n, "winddir", "%.0f", r->wind_dir_deg);
    }
    addf(u, n, "rainin", "%.3f", mm2in(w->rain_hour_mm));
    addf(u, n, "dailyrainin", "%.3f", mm2in(w->rain_day_mm));
    if (r->has_wind_light) {
        addf(u, n, "solarradiation", "%.1f", r->light_lux / (g_cfg.lux_per_wm2 > 0 ? g_cfg.lux_per_wm2 : 126.7f));
        addf(u, n, "UV", "%.1f", r->uv_index);
    }
    if (w->indoor_ok) {
        addf(u, n, "indoortempf", "%.1f", c2f(w->indoor_temp_c));
        if (w->indoor_has_humidity) addf(u, n, "indoorhumidity", "%.0f", w->indoor_hum);
    }
}

static void build_awekas(char *u, size_t n, const weather_state_t *w)
{
    strlcpy(u, g_cfg.awekas_url, n);
    if (!strstr(u, ".php")) {
        if (u[strlen(u) - 1] != '/') strlcat(u, "/", n);
        strlcat(u, AWEKAS_PATH, n);
    }
    add(u, n, "ID", g_cfg.awekas_id);
    add(u, n, "PASSWORD", g_cfg.awekas_key);
    add(u, n, "action", "updateraww");
    add(u, n, "realtime", "1");
    add(u, n, "rtfreq", "5");
    add(u, n, "dateutc", "now");
    add_measurements(u, n, w);
}

static void build_wu(char *u, size_t n, const weather_state_t *w)
{
    strlcpy(u, WU_URL, n);
    add(u, n, "ID", g_cfg.wu_id);
    add(u, n, "PASSWORD", g_cfg.wu_key);
    add(u, n, "action", "updateraw");
    add(u, n, "dateutc", "now");
    add_measurements(u, n, w);
    add(u, n, "softwaretype", SOFTWARE);
}

// Log the URL with the PASSWORD value masked.
static void log_url(const char *name, const char *u)
{
    char tmp[1024];
    strlcpy(tmp, u, sizeof(tmp));
    char *p = strstr(tmp, "PASSWORD=");
    if (p) {
        p += 9;
        char *e = strchr(p, '&');
        size_t tail = e ? strlen(e) : 0;
        memmove(p + 3, e ? e : p + strlen(p), tail + 1);
        memcpy(p, "***", 3);
    }
    ESP_LOGI(TAG, "%s -> %s", name, tmp);
}

static void do_get(upload_service_t svc, const char *url)
{
    char body[64] = "";
    esp_http_client_config_t hc = {
        .url = url,
        .timeout_ms = 10000,
        .crt_bundle_attach = strncmp(url, "https", 5) == 0 ? esp_crt_bundle_attach : NULL,
        .user_agent = SOFTWARE,
        .disable_auto_redirect = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    int code;
    esp_err_t err = esp_http_client_open(c, 0);
    if (err == ESP_OK) {
        esp_http_client_fetch_headers(c);
        code = esp_http_client_get_status_code(c);
        int r = esp_http_client_read_response(c, body, sizeof(body) - 1);
        body[r > 0 ? r : 0] = 0;
        for (char *p = body; *p; p++)
            if (*p == '\r' || *p == '\n') *p = ' ';
    } else {
        code = -err;
        snprintf(body, sizeof(body), "%s", esp_err_to_name(err));
    }
    esp_http_client_cleanup(c);

    bool ok = code == 200;
    if (svc == SVC_WU) ok = ok && strstr(body, "success");
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    upload_status_t *st = &s_st[svc];
    st->last_code = code;
    st->last_attempt_us = esp_timer_get_time();
    strlcpy(st->msg, body, sizeof(st->msg));
    if (ok) {
        st->ok++;
        st->consecutive_fail = 0;
        st->last_ok_us = st->last_attempt_us;
    } else {
        st->fail++;
        st->consecutive_fail++;
    }
    xSemaphoreGive(s_mtx);
    if (ok)
        ESP_LOGI(TAG, "%s ok (%d)", svc == SVC_WU ? "WU" : "AWEKAS", code);
    else
        ESP_LOGW(TAG, "%s failed: %d %s", svc == SVC_WU ? "WU" : "AWEKAS", code, body);
}

static bool due(upload_service_t svc, const weather_state_t *w, uint16_t interval)
{
    if (w->seq == s_sent_seq[svc]) return false;  // nothing new since last upload
    int64_t last = s_st[svc].last_attempt_us;
    int64_t min_gap = (interval ? interval : 5) * 1000000LL;
    // After failures back off a little so we do not hammer a dead server.
    if (s_st[svc].consecutive_fail > 3) min_gap = 60 * 1000000LL;
    return last == 0 || esp_timer_get_time() - last >= min_gap;
}

static void upload_task(void *arg)
{
    static char url[1024];
    static weather_state_t w;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        s_st[SVC_AWEKAS].enabled = g_cfg.awekas_enabled && g_cfg.awekas_url[0];
        s_st[SVC_WU].enabled = g_cfg.wu_enabled && g_cfg.wu_id[0];
        if (!wifi_is_connected()) continue;
        weather_get(&w);
        if (!w.valid) continue;
        int age = weather_age_s();
        if (age < 0 || age > WEATHER_STALE_S) continue;
        // Right after boot give the pressure sensor a moment so the first
        // uploads are complete (without a sensor, go ahead after 30 s).
        if (!w.indoor_ok && esp_timer_get_time() < 30LL * 1000000) continue;

        if (s_st[SVC_AWEKAS].enabled && due(SVC_AWEKAS, &w, g_cfg.awekas_interval)) {
            s_sent_seq[SVC_AWEKAS] = w.seq;
            build_awekas(url, sizeof(url), &w);
            log_url("AWEKAS", url);
            do_get(SVC_AWEKAS, url);
        }
        if (s_st[SVC_WU].enabled && due(SVC_WU, &w, g_cfg.wu_interval)) {
            s_sent_seq[SVC_WU] = w.seq;
            build_wu(url, sizeof(url), &w);
            log_url("WU", url);
            do_get(SVC_WU, url);
        }
    }
}

void uploader_start(void)
{
    s_mtx = xSemaphoreCreateMutex();
    xTaskCreate(upload_task, "upload", 8192, NULL, 4, NULL);
}

void uploader_get_status(upload_service_t svc, upload_status_t *out)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    *out = s_st[svc];
    xSemaphoreGive(s_mtx);
}

bool uploader_healthy(void)
{
    bool ok = true;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    for (int i = 0; i < SVC_COUNT; i++)
        if (s_st[i].enabled && s_st[i].consecutive_fail >= 3) ok = false;
    xSemaphoreGive(s_mtx);
    return ok;
}
