#include "portal.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "mbedtls/base64.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "config.h"
#include "weather.h"
#include "wifi.h"
#include "uploader.h"

static const char *TAG = "portal";

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");

// ---------- small JSON writer ----------
typedef struct {
    char *buf;
    size_t len, cap;
} jbuf_t;

static void jraw(jbuf_t *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void jraw(jbuf_t *j, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(j->buf + j->len, j->cap - j->len, fmt, ap);
    va_end(ap);
    if (n > 0) j->len = (j->len + n < j->cap) ? j->len + n : j->cap - 1;
}

static void jstr(jbuf_t *j, const char *key, const char *v)
{
    jraw(j, "\"%s\":\"", key);
    for (const unsigned char *p = (const unsigned char *)(v ? v : ""); *p; p++) {
        if (*p == '"' || *p == '\\') jraw(j, "\\%c", *p);
        else if (*p < 0x20) jraw(j, "\\u%04x", *p);
        else jraw(j, "%c", *p);
    }
    jraw(j, "\",");
}

static void jnum(jbuf_t *j, const char *key, double v, int dec)
{
    jraw(j, "\"%s\":%.*f,", key, dec, v);
}

static void jbool(jbuf_t *j, const char *key, bool v) { jraw(j, "\"%s\":%s,", key, v ? "true" : "false"); }

static void jend(jbuf_t *j, char close)
{
    if (j->len && j->buf[j->len - 1] == ',') j->len--;
    jraw(j, "%c", close);
}

static esp_err_t send_json(httpd_req_t *req, jbuf_t *j)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, j->buf, j->len);
}

static double age_s(int64_t t_us) { return t_us ? (esp_timer_get_time() - t_us) / 1e6 : -1; }

// ---------- HTTP Basic authentication ----------
static char s_auth_expected[200];  // "Basic <base64(user:pass)>", empty = auth disabled

static void auth_init(void)
{
    s_auth_expected[0] = 0;
    if (!g_cfg.web_user[0]) {
        ESP_LOGW(TAG, "no web user configured: portal is not password protected");
        return;
    }
    char up[sizeof(g_cfg.web_user) + sizeof(g_cfg.web_pass) + 1];
    snprintf(up, sizeof(up), "%s:%s", g_cfg.web_user, g_cfg.web_pass);
    strcpy(s_auth_expected, "Basic ");
    size_t olen = 0;
    mbedtls_base64_encode((unsigned char *)s_auth_expected + 6, sizeof(s_auth_expected) - 7, &olen,
                          (const unsigned char *)up, strlen(up));
    s_auth_expected[6 + olen] = 0;
}

static bool auth_ok(httpd_req_t *req)
{
    if (!s_auth_expected[0]) return true;
    char hdr[sizeof(s_auth_expected)];
    size_t len = httpd_req_get_hdr_value_len(req, "Authorization");
    if (len > 0 && len < sizeof(hdr) &&
        httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
        len == strlen(s_auth_expected)) {
        unsigned char diff = 0;  // constant-time compare
        for (size_t i = 0; i < len; i++) diff |= hdr[i] ^ s_auth_expected[i];
        if (!diff) return true;
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Bresser Feeder\", charset=\"UTF-8\"");
    httpd_resp_sendstr(req, "Authentication required");
    return false;
}

#define REQUIRE_AUTH(req) \
    do {                  \
        if (!auth_ok(req)) return ESP_OK; \
    } while (0)

// ---------- handlers ----------
static esp_err_t h_index(httpd_req_t *req)
{
    REQUIRE_AUTH(req);
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1);
}

static void svc_json(jbuf_t *j, const char *name, upload_service_t svc)
{
    upload_status_t u;
    uploader_get_status(svc, &u);
    jraw(j, "\"%s\":{", name);
    jbool(j, "enabled", u.enabled);
    jnum(j, "code", u.last_code, 0);
    jnum(j, "last_attempt_age", age_s(u.last_attempt_us), 0);
    jnum(j, "last_ok_age", age_s(u.last_ok_us), 0);
    jnum(j, "ok", u.ok, 0);
    jnum(j, "fail", u.fail, 0);
    jstr(j, "msg", u.msg);
    jend(j, '}');
    jraw(j, ",");
}

static esp_err_t h_status(httpd_req_t *req)
{
    REQUIRE_AUTH(req);
    static char buf[2048];
    jbuf_t j = { buf, 0, sizeof(buf) };
    wifi_status_t ws;
    weather_state_t w;
    wifi_get_status(&ws);
    weather_get(&w);

    jraw(&j, "{");
    jstr(&j, "version", esp_app_get_description()->version);
    jstr(&j, "partition", esp_ota_get_running_partition()->label);
    jnum(&j, "uptime", esp_timer_get_time() / 1e6, 0);
    jnum(&j, "heap", esp_get_free_heap_size(), 0);
    time_t now = time(NULL);
    char ts[32] = "";
    if (ws.time_synced) {
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    }
    jstr(&j, "time", ts);

    jraw(&j, "\"wifi\":{");
    jbool(&j, "configured", ws.sta_configured);
    jbool(&j, "connected", ws.connected);
    jstr(&j, "ssid", ws.ssid);
    jnum(&j, "rssi", ws.rssi, 0);
    jnum(&j, "channel", ws.channel, 0);
    jstr(&j, "ip", ws.ip);
    jnum(&j, "disconnects", ws.disconnects, 0);
    jbool(&j, "ap_active", ws.ap_active);
    jstr(&j, "ap_ssid", ws.ap_ssid);
    jnum(&j, "ap_clients", ws.ap_clients, 0);
    jend(&j, '}');
    jraw(&j, ",");

    jraw(&j, "\"sensor\":{");
    jbool(&j, "valid", w.valid);
    if (w.valid) {
        jraw(&j, "\"id\":\"%04X\",", w.r.id);
        jnum(&j, "type", w.r.type, 0);
        jnum(&j, "age", age_s(w.rx_time_us), 0);
        jnum(&j, "rssi", w.rssi_dbm, 1);
        jbool(&j, "battery_ok", w.r.battery_ok);
        jnum(&j, "temp_c", w.r.temp_c, 1);
        jnum(&j, "humidity", w.r.humidity, 0);
        jnum(&j, "dewpoint_c", w.dewpoint_c, 1);
        jnum(&j, "wind_avg_ms", w.r.wind_avg_ms, 1);
        jnum(&j, "wind_gust_ms", w.r.wind_gust_ms, 1);
        jnum(&j, "wind_dir", w.r.wind_dir_deg, 0);
        jnum(&j, "rain_total_mm", w.r.rain_mm, 1);
        jnum(&j, "rain_hour_mm", w.rain_hour_mm, 1);
        jnum(&j, "rain_day_mm", w.rain_day_mm, 1);
        jnum(&j, "light_lux", w.r.light_lux, 0);
        jnum(&j, "uv", w.r.uv_index, 1);
    }
    jnum(&j, "packets_ok", w.packets_ok, 0);
    jnum(&j, "packets_bad", w.packets_bad, 0);
    jnum(&j, "packets_foreign", w.packets_foreign, 0);
    if (w.packets_foreign) jraw(&j, "\"last_foreign_id\":\"%04X\",", w.last_foreign_id);
    jnum(&j, "noise_dbm", w.noise_dbm, 1);
    jend(&j, '}');
    jraw(&j, ",");

    jraw(&j, "\"indoor\":{");
    jbool(&j, "ok", w.indoor_ok);
    jstr(&j, "chip", w.indoor_chip ? w.indoor_chip : "none");
    if (w.indoor_ok) {
        jnum(&j, "temp_c", w.indoor_temp_c, 1);
        jnum(&j, "pressure_hpa", w.pressure_hpa, 1);
        jnum(&j, "slp_hpa", w.slp_hpa, 1);
        if (w.indoor_has_humidity) jnum(&j, "humidity", w.indoor_hum, 0);
    }
    jend(&j, '}');
    jraw(&j, ",");

    svc_json(&j, "awekas", SVC_AWEKAS);
    svc_json(&j, "wu", SVC_WU);
    jend(&j, '}');
    return send_json(req, &j);
}

static esp_err_t h_get_config(httpd_req_t *req)
{
    REQUIRE_AUTH(req);
    static char buf[1536];
    jbuf_t j = { buf, 0, sizeof(buf) };
    const app_config_t *c = &g_cfg;
    jraw(&j, "{");
    jstr(&j, "wifi_ssid", c->wifi_ssid);
    jbool(&j, "wifi_pass_set", c->wifi_pass[0]);
    jstr(&j, "hostname", c->hostname);
    jstr(&j, "web_user", c->web_user);
    jbool(&j, "web_pass_set", c->web_pass[0]);
    jbool(&j, "awekas_enabled", c->awekas_enabled);
    jstr(&j, "awekas_url", c->awekas_url);
    jstr(&j, "awekas_id", c->awekas_id);
    jbool(&j, "awekas_key_set", c->awekas_key[0]);
    jnum(&j, "awekas_interval", c->awekas_interval, 0);
    jbool(&j, "wu_enabled", c->wu_enabled);
    jstr(&j, "wu_id", c->wu_id);
    jbool(&j, "wu_key_set", c->wu_key[0]);
    jnum(&j, "wu_interval", c->wu_interval, 0);
    jnum(&j, "altitude_m", c->altitude_m, 1);
    jstr(&j, "tz", c->tz);
    if (c->sensor_id) jraw(&j, "\"sensor_id\":\"%04X\",", c->sensor_id);
    else jstr(&j, "sensor_id", "");
    jnum(&j, "lux_per_wm2", c->lux_per_wm2, 1);
    jnum(&j, "indoor_temp_offset", c->indoor_temp_offset, 1);
    jnum(&j, "indoor_humidity", c->indoor_humidity, 0);
    jend(&j, '}');
    return send_json(req, &j);
}

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

// Returns true if key is present in the form body; value is decoded into out.
static bool form_get(const char *body, const char *key, char *out, size_t len)
{
    char tmp[256];
    if (httpd_query_key_value(body, key, tmp, sizeof(tmp)) != ESP_OK) return false;
    url_decode(tmp);
    strlcpy(out, tmp, len);
    return true;
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

static void schedule_restart(void) { xTaskCreate(restart_task, "restart", 2048, NULL, 5, NULL); }

static esp_err_t h_post_config(httpd_req_t *req)
{
    REQUIRE_AUTH(req);
    static char body[2048];
    int total = req->content_len;
    if (total <= 0 || total >= (int)sizeof(body)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body size");
        return ESP_FAIL;
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, body + got, total - got);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
            return ESP_FAIL;
        }
        got += r;
    }
    body[got] = 0;

    app_config_t c = g_cfg;
    char v[256];
    form_get(body, "wifi_ssid", c.wifi_ssid, sizeof(c.wifi_ssid));
    if (form_get(body, "wifi_pass", v, sizeof(v)) && v[0]) strlcpy(c.wifi_pass, v, sizeof(c.wifi_pass));
    if (form_get(body, "wifi_pass_clear", v, sizeof(v))) c.wifi_pass[0] = 0;
    if (form_get(body, "hostname", v, sizeof(v)) && v[0]) strlcpy(c.hostname, v, sizeof(c.hostname));
    form_get(body, "web_user", c.web_user, sizeof(c.web_user));
    if (form_get(body, "web_pass", v, sizeof(v)) && v[0]) strlcpy(c.web_pass, v, sizeof(c.web_pass));
    c.awekas_enabled = form_get(body, "awekas_enabled", v, sizeof(v));
    form_get(body, "awekas_url", c.awekas_url, sizeof(c.awekas_url));
    form_get(body, "awekas_id", c.awekas_id, sizeof(c.awekas_id));
    if (form_get(body, "awekas_key", v, sizeof(v)) && v[0]) strlcpy(c.awekas_key, v, sizeof(c.awekas_key));
    if (form_get(body, "awekas_interval", v, sizeof(v))) c.awekas_interval = atoi(v);
    c.wu_enabled = form_get(body, "wu_enabled", v, sizeof(v));
    form_get(body, "wu_id", c.wu_id, sizeof(c.wu_id));
    if (form_get(body, "wu_key", v, sizeof(v)) && v[0]) strlcpy(c.wu_key, v, sizeof(c.wu_key));
    if (form_get(body, "wu_interval", v, sizeof(v))) c.wu_interval = atoi(v) < 5 ? 5 : atoi(v);
    if (form_get(body, "altitude_m", v, sizeof(v))) c.altitude_m = strtof(v, NULL);
    if (form_get(body, "tz", v, sizeof(v)) && v[0]) strlcpy(c.tz, v, sizeof(c.tz));
    if (form_get(body, "sensor_id", v, sizeof(v))) c.sensor_id = (uint16_t)strtoul(v, NULL, 16);
    if (form_get(body, "lux_per_wm2", v, sizeof(v))) c.lux_per_wm2 = strtof(v, NULL);
    if (form_get(body, "indoor_temp_offset", v, sizeof(v))) c.indoor_temp_offset = strtof(v, NULL);
    if (form_get(body, "indoor_humidity", v, sizeof(v))) {
        int h = atoi(v);
        c.indoor_humidity = h < 0 ? 0 : h > 100 ? 100 : h;
    }

    if (!config_save(&c)) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "could not save");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "configuration saved, restarting");
    httpd_resp_sendstr(req, "Saved. Restarting...");
    schedule_restart();
    return ESP_OK;
}

static esp_err_t h_reboot(httpd_req_t *req)
{
    REQUIRE_AUTH(req);
    httpd_resp_sendstr(req, "Restarting...");
    schedule_restart();
    return ESP_OK;
}

static esp_err_t h_scan(httpd_req_t *req)
{
    REQUIRE_AUTH(req);
    wifi_scan_config_t sc = { .show_hidden = false };
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    static char buf[2048];
    jbuf_t j = { buf, 0, sizeof(buf) };
    jraw(&j, "[");
    if (err == ESP_OK) {
        uint16_t n = 20;
        wifi_ap_record_t recs[20];
        esp_wifi_scan_get_ap_records(&n, recs);
        for (int i = 0; i < n; i++) {
            if (!recs[i].ssid[0]) continue;
            jraw(&j, "{");
            jstr(&j, "ssid", (const char *)recs[i].ssid);
            jnum(&j, "rssi", recs[i].rssi, 0);
            jnum(&j, "ch", recs[i].primary, 0);
            jbool(&j, "open", recs[i].authmode == WIFI_AUTH_OPEN);
            jend(&j, '}');
            jraw(&j, ",");
        }
    }
    jend(&j, ']');
    return send_json(req, &j);
}

// Firmware update: the request body is the raw application image (build/bresserfeeder.bin).
static esp_err_t h_ota(httpd_req_t *req)
{
    REQUIRE_AUTH(req);
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    int total = req->content_len;
    if (!part || total <= 0 || total > (int)part->size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing or oversized image");
        return ESP_FAIL;
    }
    esp_ota_handle_t ota;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "OTA: receiving %d bytes into %s", total, part->label);
    static char buf[4096];
    int done = 0, last_pct = -10;
    while (done < total) {
        int r = httpd_req_recv(req, buf, total - done < (int)sizeof(buf) ? total - done : (int)sizeof(buf));
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) {
            ESP_LOGE(TAG, "OTA: connection lost at %d bytes", done);
            esp_ota_abort(ota);
            return ESP_FAIL;
        }
        if (done == 0 && (unsigned char)buf[0] != 0xE9) {  // ESP image magic byte
            esp_ota_abort(ota);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "not an ESP32 application image");
            return ESP_FAIL;
        }
        err = esp_ota_write(ota, buf, r);
        if (err != ESP_OK) {
            esp_ota_abort(ota);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
            return ESP_FAIL;
        }
        done += r;
        int pct = (int)(done * 100LL / total);
        if (pct >= last_pct + 10) {
            ESP_LOGI(TAG, "OTA: %d%%", pct);
            last_pct = pct;
        }
    }
    err = esp_ota_end(ota);  // validates the image (checksum, chip, ...)
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA: image rejected: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, err == ESP_ERR_OTA_VALIDATE_FAILED ? "image validation failed" : esp_err_to_name(err));
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "OTA: done, restarting into %s", part->label);
    httpd_resp_sendstr(req, "Update installed. Restarting...");
    schedule_restart();
    return ESP_OK;
}

// Captive portal: send any unknown URL to the main page.
static esp_err_t h_404(httpd_req_t *req, httpd_err_code_t err)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/");  // relative: works on the AP and on the LAN
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

void portal_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 15;
    auth_init();
    httpd_handle_t srv;
    if (httpd_start(&srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "http server failed to start");
        return;
    }
    const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = h_index },
        { .uri = "/api/status", .method = HTTP_GET, .handler = h_status },
        { .uri = "/api/config", .method = HTTP_GET, .handler = h_get_config },
        { .uri = "/api/config", .method = HTTP_POST, .handler = h_post_config },
        { .uri = "/api/reboot", .method = HTTP_POST, .handler = h_reboot },
        { .uri = "/api/scan", .method = HTTP_GET, .handler = h_scan },
        { .uri = "/api/ota", .method = HTTP_POST, .handler = h_ota },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(srv, &uris[i]);
    httpd_register_err_handler(srv, HTTPD_404_NOT_FOUND, h_404);
    ESP_LOGI(TAG, "web portal on port 80");
}
