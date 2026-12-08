#include "display.h"
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "oled.h"
#include "wifi.h"
#include "weather.h"
#include "uploader.h"
#include "button.h"
#include "config.h"

static volatile int64_t s_until_us;
static bool s_on;

void display_show(uint32_t ms)
{
    s_until_us = esp_timer_get_time() + (int64_t)ms * 1000;
}

static void fmt_age(char *b, size_t n, int64_t t_us)
{
    if (!t_us) {
        snprintf(b, n, "--");
        return;
    }
    int s = (esp_timer_get_time() - t_us) / 1000000;
    if (s < 100) snprintf(b, n, "%ds", s);
    else if (s < 6000) snprintf(b, n, "%dm", s / 60);
    else snprintf(b, n, "%dh", s / 3600);
}

static const char *svc_state(const upload_status_t *u)
{
    static char b[2][20];
    static int k;
    char *o = b[k++ & 1];
    if (!u->enabled) return "off";
    if (!u->last_attempt_us) return "--";
    if (u->consecutive_fail == 0) {
        char a[12];
        fmt_age(a, sizeof(a), u->last_ok_us);
        snprintf(o, 20, "ok %s", a);
    } else {
        snprintf(o, 20, "E%d", u->last_code);
    }
    return o;
}

static void render(void)
{
    wifi_status_t ws;
    weather_state_t w;
    upload_status_t aw, wu;
    wifi_get_status(&ws);
    weather_get(&w);
    uploader_get_status(SVC_AWEKAS, &aw);
    uploader_get_status(SVC_WU, &wu);

    oled_clear();
    uint32_t held = button_held_ms();
    if (held >= 1000 && held < BUTTON_LONG_MS) {
        oled_printf(2, "  Keep holding PRG");
        oled_printf(4, "  AP mode in %lus", (unsigned long)((BUTTON_LONG_MS - held + 999) / 1000));
        oled_flush();
        return;
    }

    int row = 0;
    if (ws.ap_active) {
        oled_printf(row, "AP %s", ws.ap_ssid);
        oled_invert_row(row++);
        oled_printf(row++, "http://192.168.4.1 %u", ws.ap_clients);
    }
    if (ws.sta_configured) {
        if (ws.connected) {
            oled_printf(row++, "%-.13s %ddBm", ws.ssid, ws.rssi);
            oled_printf(row++, "IP %s ch%u", ws.ip, ws.channel);
        } else {
            oled_printf(row++, "%-.12s connecting", ws.ssid);
            if (!ws.ap_active) oled_printf(row++, "no IP (%lu drops)", (unsigned long)ws.disconnects);
        }
    } else if (!ws.ap_active) {
        oled_printf(row++, "WiFi not configured");
    }

    if (w.valid) {
        char age[12];
        fmt_age(age, sizeof(age), w.rx_time_us);
        oled_printf(row++, "RF %04X %.0fdBm %s%s", w.r.id, w.rssi_dbm, age, w.r.battery_ok ? "" : " BAT");
        oled_printf(row++, "%.1f\x7f" "C %u%% UV%.1f", w.r.temp_c, w.r.humidity, w.r.uv_index);
        oled_printf(row++, "W %.1f/%.1fm/s %.0f\x7f", w.r.wind_avg_ms, w.r.wind_gust_ms, w.r.wind_dir_deg);
        if (row < 7) oled_printf(row++, "Rain h%.1f d%.1fmm", w.rain_hour_mm, w.rain_day_mm);
    } else {
        oled_printf(row++, "RF waiting... %.0fdBm", w.noise_dbm);
    }
    if (row < 7) {
        if (w.indoor_ok)
            oled_printf(row++, "In %.1f\x7f" "C %.1fhPa", w.indoor_temp_c, w.slp_hpa);
        else
            oled_printf(row++, "No pressure sensor");
    }
    oled_printf(7, "AW %s WU %s", svc_state(&aw), svc_state(&wu));
    oled_flush();
}

static void display_task(void *arg)
{
    for (;;) {
        bool want = esp_timer_get_time() < s_until_us || button_held_ms() >= 1000;
        if (want) {
            render();
            if (!s_on) {
                oled_set_on(true);
                s_on = true;
            }
        } else if (s_on) {
            oled_set_on(false);
            s_on = false;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

void display_start(void)
{
    xTaskCreate(display_task, "display", 4096, NULL, 2, NULL);
}
