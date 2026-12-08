#include "led.h"
#include "board.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static volatile led_mode_t s_mode = LED_BOOT;

// Patterns as on/off durations in ms, terminated by 0. Each repeats forever.
static const uint16_t P_BOOT[] = { 100, 0 };            // treated as solid
static const uint16_t P_OK[] = { 60, 140, 60, 1740, 0 };
static const uint16_t P_AP[] = { 100, 100, 0 };
static const uint16_t P_NOWIFI[] = { 500, 500, 0 };
static const uint16_t P_NOSENS[] = { 60, 1940, 0 };
static const uint16_t P_UPERR[] = { 60, 140, 60, 140, 60, 1540, 0 };

static const uint16_t *pattern(led_mode_t m)
{
    switch (m) {
    case LED_OK: return P_OK;
    case LED_AP_MODE: return P_AP;
    case LED_NO_WIFI: return P_NOWIFI;
    case LED_NO_SENSOR: return P_NOSENS;
    case LED_UPLOAD_ERR: return P_UPERR;
    default: return P_BOOT;
    }
}

static void led_task(void *arg)
{
    for (;;) {
        led_mode_t m = s_mode;
        if (m == LED_BOOT) {
            gpio_set_level(PIN_LED, 1);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        const uint16_t *p = pattern(m);
        for (int i = 0; p[i] && s_mode == m; i++) {
            gpio_set_level(PIN_LED, (i & 1) == 0);
            vTaskDelay(pdMS_TO_TICKS(p[i]));
        }
    }
}

void led_init(void)
{
    gpio_config_t o = { .pin_bit_mask = 1ULL << PIN_LED, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&o);
    xTaskCreate(led_task, "led", 2048, NULL, 2, NULL);
}

void led_set(led_mode_t m) { s_mode = m; }
