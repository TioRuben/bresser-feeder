#include "config.h"
#include <string.h>
#include <stdlib.h>
#include "nvs.h"
#include "esp_log.h"
#include "env_defaults.h"  // generated from .env by main/CMakeLists.txt

static const char *TAG = "config";
static const char *NS = "cfg";

app_config_t g_cfg;

#define CPY(dst, src) strlcpy((dst), (src), sizeof(dst))

static void set_defaults(app_config_t *c)
{
    memset(c, 0, sizeof(*c));
    CPY(c->wifi_ssid, ENV_WIFI_SSID);
    CPY(c->wifi_pass, ENV_WIFI_PASSWORD);
    CPY(c->hostname, "bresserfeeder");
    CPY(c->web_user, ENV_WEB_USER);
    CPY(c->web_pass, ENV_WEB_PASSWORD);
    CPY(c->awekas_url, ENV_AWEKAS_URL);
    CPY(c->awekas_id, ENV_AWEKAS_ID);
    CPY(c->awekas_key, ENV_AWEKAS_KEY);
    c->awekas_enabled = c->awekas_url[0] != 0;
    c->awekas_interval = 0;
    CPY(c->wu_id, ENV_WUNDERGROUND_ID);
    CPY(c->wu_key, ENV_WUNDERGROUND_KEY);
    c->wu_enabled = c->wu_id[0] != 0;
    c->wu_interval = 60;
    c->altitude_m = 3;
    CPY(c->tz, "CET-1CEST,M3.5.0,M10.5.0/3");  // Europe/Madrid
    c->sensor_id = 0;
    c->lux_per_wm2 = 126.7f;
    c->indoor_temp_offset = 0;
    c->indoor_humidity = 50;
}

static void get_str(nvs_handle_t h, const char *key, char *dst, size_t len)
{
    size_t l = len;
    char tmp[len];
    if (nvs_get_str(h, key, tmp, &l) == ESP_OK) strlcpy(dst, tmp, len);
}

static void get_float(nvs_handle_t h, const char *key, float *dst)
{
    uint32_t v;
    if (nvs_get_u32(h, key, &v) == ESP_OK) memcpy(dst, &v, sizeof(v));
}

static void get_u16(nvs_handle_t h, const char *key, uint16_t *dst)
{
    uint16_t v;
    if (nvs_get_u16(h, key, &v) == ESP_OK) *dst = v;
}

static void get_bool(nvs_handle_t h, const char *key, bool *dst)
{
    uint8_t v;
    if (nvs_get_u8(h, key, &v) == ESP_OK) *dst = v != 0;
}

void config_load(void)
{
    set_defaults(&g_cfg);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "no stored config, using build defaults");
        return;
    }
    app_config_t *c = &g_cfg;
    get_str(h, "ssid", c->wifi_ssid, sizeof(c->wifi_ssid));
    get_str(h, "pass", c->wifi_pass, sizeof(c->wifi_pass));
    get_str(h, "host", c->hostname, sizeof(c->hostname));
    get_str(h, "wuser", c->web_user, sizeof(c->web_user));
    get_str(h, "wpass", c->web_pass, sizeof(c->web_pass));
    get_bool(h, "aw_en", &c->awekas_enabled);
    get_str(h, "aw_url", c->awekas_url, sizeof(c->awekas_url));
    get_str(h, "aw_id", c->awekas_id, sizeof(c->awekas_id));
    get_str(h, "aw_key", c->awekas_key, sizeof(c->awekas_key));
    get_u16(h, "aw_int", &c->awekas_interval);
    get_bool(h, "wu_en", &c->wu_enabled);
    get_str(h, "wu_id", c->wu_id, sizeof(c->wu_id));
    get_str(h, "wu_key", c->wu_key, sizeof(c->wu_key));
    get_u16(h, "wu_int", &c->wu_interval);
    get_float(h, "alt", &c->altitude_m);
    get_str(h, "tz", c->tz, sizeof(c->tz));
    get_u16(h, "sid", &c->sensor_id);
    get_float(h, "luxf", &c->lux_per_wm2);
    get_float(h, "itoff", &c->indoor_temp_offset);
    uint16_t ih = c->indoor_humidity;
    get_u16(h, "ihum", &ih);
    c->indoor_humidity = ih > 100 ? 100 : ih;
    nvs_close(h);
    ESP_LOGI(TAG, "config loaded (ssid '%s')", c->wifi_ssid);
}

static void put_float(nvs_handle_t h, const char *key, float f)
{
    uint32_t v;
    memcpy(&v, &f, sizeof(v));
    nvs_set_u32(h, key, v);
}

bool config_save(const app_config_t *c)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    nvs_set_str(h, "ssid", c->wifi_ssid);
    nvs_set_str(h, "pass", c->wifi_pass);
    nvs_set_str(h, "host", c->hostname);
    nvs_set_str(h, "wuser", c->web_user);
    nvs_set_str(h, "wpass", c->web_pass);
    nvs_set_u8(h, "aw_en", c->awekas_enabled);
    nvs_set_str(h, "aw_url", c->awekas_url);
    nvs_set_str(h, "aw_id", c->awekas_id);
    nvs_set_str(h, "aw_key", c->awekas_key);
    nvs_set_u16(h, "aw_int", c->awekas_interval);
    nvs_set_u8(h, "wu_en", c->wu_enabled);
    nvs_set_str(h, "wu_id", c->wu_id);
    nvs_set_str(h, "wu_key", c->wu_key);
    nvs_set_u16(h, "wu_int", c->wu_interval);
    put_float(h, "alt", c->altitude_m);
    nvs_set_str(h, "tz", c->tz);
    nvs_set_u16(h, "sid", c->sensor_id);
    put_float(h, "luxf", c->lux_per_wm2);
    put_float(h, "itoff", c->indoor_temp_offset);
    nvs_set_u16(h, "ihum", c->indoor_humidity);
    nvs_erase_key(h, "lat");  // no longer used
    nvs_erase_key(h, "lon");
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) g_cfg = *c;
    return err == ESP_OK;
}

bool config_has_wifi(void)
{
    return g_cfg.wifi_ssid[0] != 0;
}
