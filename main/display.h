// Status screen on the OLED. It is off by default and shown on demand.
#pragma once
#include <stdint.h>

void display_start(void);
// Show the status screen for ms milliseconds (restarts the timer if already visible).
void display_show(uint32_t ms);
