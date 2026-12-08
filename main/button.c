#include "button.h"
#include <stdbool.h>
#include "board.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static button_cb_t s_short, s_long;
static volatile uint32_t s_held;

static void button_task(void *arg)
{
    bool fired_long = false;
    int stable = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(20));
        bool down = gpio_get_level(PIN_BUTTON_PRG) == 0;
        if (down) {
            if (stable < 3) {  // 60 ms debounce
                stable++;
                continue;
            }
            s_held += 20;
            if (!fired_long && s_held >= BUTTON_LONG_MS) {
                fired_long = true;
                if (s_long) s_long();
            }
        } else {
            if (stable >= 3 && !fired_long && s_short) s_short();
            stable = 0;
            s_held = 0;
            fired_long = false;
        }
    }
}

void button_init(button_cb_t on_short, button_cb_t on_long)
{
    s_short = on_short;
    s_long = on_long;
    gpio_config_t i = { .pin_bit_mask = 1ULL << PIN_BUTTON_PRG, .mode = GPIO_MODE_INPUT,
                        .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&i);
    xTaskCreate(button_task, "button", 3072, NULL, 5, NULL);
}

uint32_t button_held_ms(void) { return s_held; }
