// Bresser Feeder: receives a Bresser 7-in-1 weather sensor on 868 MHz with the
// Heltec WiFi LoRa 32 V3 and uploads the data to an AWEKAS-format receiver and
// to Weather Underground.
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "board.h"
#include "config.h"
#include "sx1262.h"
#include "bresser.h"
#include "weather.h"
#include "bmp280.h"
#include "oled.h"
#include "display.h"
#include "led.h"
#include "button.h"
#include "wifi.h"
#include "portal.h"
#include "uploader.h"

static const char *TAG = "main";

static void radio_task(void *arg)
{
    static const uint8_t sync[] = { 0xAA, 0x2D };  // last preamble byte + first sync byte
    const sx1262_fsk_cfg_t cfg = {
        .freq_hz = 868300000, .bitrate = 8210, .fdev_hz = 57136, .rx_bw = 0x0A /* 234.3 kHz */,
        .preamble_bits = 32, .sync_word = sync, .sync_len = 2, .payload_len = BRESSER_PAYLOAD_LEN,
    };
    while (sx1262_init(&cfg) != ESP_OK) {
        ESP_LOGE(TAG, "SX1262 init failed, retrying");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    sx1262_start_rx();
    sx1262_packet_t p;
    for (;;) {
        if (!sx1262_wait_packet(&p, 5000)) {
            weather_on_noise(sx1262_rssi_inst());
            continue;
        }
        bresser_reading_t r;
        bresser_status_t st = bresser_decode(p.data, p.len, &r);
        if (st == BRESSER_ERR_DIGEST || st == BRESSER_ERR_SYNC) {
            weather_on_bad_packet(false, 0);
            continue;
        }
        if (st != BRESSER_OK || (g_cfg.sensor_id && r.id != g_cfg.sensor_id)) {
            ESP_LOGI(TAG, "ignoring sensor %04X type %u", r.id, r.type);
            weather_on_bad_packet(true, r.id);
            continue;
        }
        ESP_LOGI(TAG, "id=%04X T=%.1fC H=%u%% wind=%.1f/%.1fm/s dir=%.0f rain=%.1fmm lux=%.0f uv=%.1f bat=%s rssi=%.1f",
                 r.id, r.temp_c, r.humidity, r.wind_avg_ms, r.wind_gust_ms, r.wind_dir_deg, r.rain_mm,
                 r.light_lux, r.uv_index, r.battery_ok ? "ok" : "LOW", p.rssi_dbm);
        weather_on_reading(&r, p.rssi_dbm);
    }
}

static void indoor_task(void *arg)
{
    bool ok = bmp280_init(PIN_ENV_SDA, PIN_ENV_SCL) == ESP_OK;
    int fails = 0;
    for (;;) {
        if (!ok) {
            // Sensor missing at boot: try again every minute (e.g. loose wire).
            vTaskDelay(pdMS_TO_TICKS(60000));
            ok = bmp280_init(PIN_ENV_SDA, PIN_ENV_SCL) == ESP_OK;
            continue;
        }
        bmp280_data_t d;
        if (bmp280_read(&d) == ESP_OK) {
            fails = 0;
            weather_on_indoor(bmp280_chip_name(), d.temp_c, d.press_hpa, bmp280_has_humidity(), d.humidity);
            vTaskDelay(pdMS_TO_TICKS(10000));
        } else {
            // The first conversion after reset takes a moment; retry quickly.
            if (++fails == 3) {
                ESP_LOGW(TAG, "pressure sensor not responding, dropping indoor values");
                weather_on_indoor_lost();
            }
            vTaskDelay(pdMS_TO_TICKS(fails < 3 ? 1000 : 10000));
        }
    }
}

static void on_short_press(void) { display_show(20000); }

static void on_long_press(void)
{
    ESP_LOGI(TAG, "PRG held: starting configuration AP");
    wifi_start_ap(AP_REASON_BUTTON);
    display_show(30000);
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    led_init();
    config_load();
    setenv("TZ", g_cfg.tz, 1);
    tzset();
    weather_init();

    oled_init();
    oled_set_on(false);
    display_start();
    button_init(on_short_press, on_long_press);

    xTaskCreate(radio_task, "radio", 4096, NULL, 6, NULL);
    xTaskCreate(indoor_task, "indoor", 3072, NULL, 3, NULL);

    wifi_init();
    portal_start();
    uploader_start();
    bool pending_verify = false;
    esp_ota_img_states_t ota_state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &ota_state) == ESP_OK &&
        ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
        pending_verify = true;
        ESP_LOGW(TAG, "new firmware: waiting for WiFi before confirming it");
    }
    display_show(20000);  // status at boot

    // Status LED
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        wifi_status_t ws;
        wifi_get_status(&ws);
        int age = weather_age_s();
        led_mode_t m;
        if (ws.ap_active) m = LED_AP_MODE;
        else if (!ws.connected) m = LED_NO_WIFI;
        else if (age < 0 || age > 120) m = LED_NO_SENSOR;
        else if (!uploader_healthy()) m = LED_UPLOAD_ERR;
        else m = LED_OK;
        led_set(m);

        // A freshly updated image is confirmed once it reaches the network (or
        // immediately when no WiFi is configured). If it cannot within 5 minutes,
        // restart: the bootloader then rolls back to the previous image.
        if (pending_verify) {
            if (ws.connected || !ws.sta_configured) {
                esp_ota_mark_app_valid_cancel_rollback();
                pending_verify = false;
                ESP_LOGI(TAG, "new firmware confirmed");
            } else if (esp_timer_get_time() > 300LL * 1000000) {
                ESP_LOGE(TAG, "new firmware could not connect, rolling back");
                esp_restart();
            }
        }
    }
}
