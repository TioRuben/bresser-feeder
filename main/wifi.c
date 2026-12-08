#include "wifi.h"
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "mdns.h"
#include "config.h"
#include "dns.h"

static const char *TAG = "wifi";

#define AP_AUTO_AFTER_S     180   // open the AP after this long without a connection
#define AP_BUTTON_TIMEOUT_S 900   // AP started by the button closes after 15 min (if STA works)
#define RESTART_AFTER_S     1800  // reboot if disconnected this long and nobody uses the AP

static esp_netif_t *s_sta, *s_ap;
static volatile bool s_connected;
static volatile bool s_ap_active;
static volatile ap_reason_t s_ap_reason;
static char s_ip[16] = "";
static char s_ap_ssid[33];
static uint32_t s_disconnects;
static int64_t s_disconnected_since;
static int64_t s_ap_started;
static int64_t s_next_retry;
static int s_backoff_s = 1;
static bool s_sntp_started;

static int64_t now_s(void) { return esp_timer_get_time() / 1000000; }

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        if (s_connected) {
            s_disconnects++;
            s_disconnected_since = now_s();
        }
        s_connected = false;
        s_ip[0] = 0;
        ESP_LOGW(TAG, "disconnected (reason %d), retry in %d s", d->reason, s_backoff_s);
        s_next_retry = now_s() + s_backoff_s;
        s_backoff_s = s_backoff_s >= 30 ? 30 : s_backoff_s * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_backoff_s = 1;
        s_next_retry = 0;
        ESP_LOGI(TAG, "connected, ip %s", s_ip);
        if (!s_sntp_started) {
            esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            esp_netif_sntp_init(&sc);
            s_sntp_started = true;
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        ESP_LOGI(TAG, "client joined the AP");
    }
}

static void apply_sta_config(void)
{
    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, g_cfg.wifi_ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, g_cfg.wifi_pass, sizeof(wc.sta.password));
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.failure_retry_cnt = 2;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
}

void wifi_start_ap(ap_reason_t reason)
{
    if (s_ap_active) {
        s_ap_reason = reason;
        s_ap_started = now_s();
        return;
    }
    ESP_LOGI(TAG, "starting access point '%s' (reason %d)", s_ap_ssid, reason);
    esp_wifi_set_mode(config_has_wifi() ? WIFI_MODE_APSTA : WIFI_MODE_AP);
    wifi_config_t ac = { 0 };
    strlcpy((char *)ac.ap.ssid, s_ap_ssid, sizeof(ac.ap.ssid));
    ac.ap.ssid_len = strlen(s_ap_ssid);
    ac.ap.channel = 1;
    ac.ap.max_connection = 4;
    ac.ap.authmode = WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_AP, &ac);
    s_ap_active = true;
    s_ap_reason = reason;
    s_ap_started = now_s();
    dns_captive_start();
}

void wifi_stop_ap(void)
{
    if (!s_ap_active || !config_has_wifi()) return;
    ESP_LOGI(TAG, "stopping access point");
    dns_captive_stop();
    esp_wifi_set_mode(WIFI_MODE_STA);
    s_ap_active = false;
    s_ap_reason = AP_REASON_NONE;
}

static uint8_t ap_clients(void)
{
    if (!s_ap_active) return 0;
    wifi_sta_list_t l;
    if (esp_wifi_ap_get_sta_list(&l) != ESP_OK) return 0;
    return l.num;
}

static void wifi_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        int64_t t = now_s();
        if (!config_has_wifi()) continue;

        if (!s_connected && s_next_retry && t >= s_next_retry) {
            s_next_retry = 0;
            esp_wifi_connect();
        }
        if (!s_connected && !s_ap_active && t - s_disconnected_since > AP_AUTO_AFTER_S)
            wifi_start_ap(AP_REASON_NO_CONNECT);
        if (s_connected && s_ap_active && ap_clients() == 0) {
            if (s_ap_reason == AP_REASON_NO_CONNECT ||
                (s_ap_reason == AP_REASON_BUTTON && t - s_ap_started > AP_BUTTON_TIMEOUT_S))
                wifi_stop_ap();
        }
        if (!s_connected && t - s_disconnected_since > RESTART_AFTER_S && ap_clients() == 0) {
            ESP_LOGE(TAG, "no WiFi for %d s, restarting", RESTART_AFTER_S);
            esp_restart();
        }
    }
}

void wifi_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta = esp_netif_create_default_wifi_sta();
    s_ap = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta, g_cfg.hostname);

    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "BresserFeeder-%02X%02X", mac[4], mac[5]);

    s_disconnected_since = now_s();
    if (config_has_wifi()) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        apply_sta_config();
    } else {
        esp_wifi_set_mode(WIFI_MODE_AP);
    }
    // Spain: channels 1-13 (the console firmware lost the AP on channels 12/13)
    esp_wifi_set_country_code("ES", true);
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);
    if (!config_has_wifi()) wifi_start_ap(AP_REASON_NO_CONFIG);

    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(g_cfg.hostname);
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    xTaskCreate(wifi_task, "wifi_mgr", 3072, NULL, 3, NULL);
}

bool wifi_is_connected(void) { return s_connected; }

void wifi_get_status(wifi_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->sta_configured = config_has_wifi();
    st->connected = s_connected;
    strlcpy(st->ssid, g_cfg.wifi_ssid, sizeof(st->ssid));
    if (s_connected) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            st->rssi = ap.rssi;
            st->channel = ap.primary;
        }
    }
    strlcpy(st->ip, s_ip, sizeof(st->ip));
    st->disconnects = s_disconnects;
    st->ap_active = s_ap_active;
    st->ap_reason = s_ap_reason;
    strlcpy(st->ap_ssid, s_ap_ssid, sizeof(st->ap_ssid));
    st->ap_clients = ap_clients();
    time_t now = time(NULL);
    st->time_synced = now > 1700000000;
}
