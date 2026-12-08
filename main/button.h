// PRG button (GPIO0): short press shows the status screen, holding for 5 s starts the AP.
#pragma once
#include <stdint.h>

#define BUTTON_LONG_MS 5000

typedef void (*button_cb_t)(void);

// on_short: called on release after a press shorter than BUTTON_LONG_MS.
// on_long: called once when the press reaches BUTTON_LONG_MS.
void button_init(button_cb_t on_short, button_cb_t on_long);
// Milliseconds the button has been held, 0 if released.
uint32_t button_held_ms(void);
