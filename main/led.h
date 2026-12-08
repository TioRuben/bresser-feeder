// Status LED patterns (white LED on GPIO35).
#pragma once

typedef enum {
    LED_BOOT,        // solid on while starting
    LED_OK,          // heartbeat: double blink every 2 s
    LED_AP_MODE,     // fast blink (5 Hz): configuration access point active
    LED_NO_WIFI,     // slow blink (1 Hz): not connected to WiFi
    LED_NO_SENSOR,   // single short blink every 2 s: no recent sensor data
    LED_UPLOAD_ERR,  // triple blink every 2 s: uploads failing
} led_mode_t;

void led_init(void);
void led_set(led_mode_t m);
