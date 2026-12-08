// WiFi station with automatic reconnection, plus the configuration access point.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    AP_REASON_NONE = 0,
    AP_REASON_NO_CONFIG,   // no SSID configured
    AP_REASON_BUTTON,      // PRG held for 5 s
    AP_REASON_NO_CONNECT,  // station could not connect for a while
} ap_reason_t;

typedef struct {
    bool     sta_configured;
    bool     connected;
    char     ssid[33];
    int8_t   rssi;
    uint8_t  channel;
    char     ip[16];
    uint32_t disconnects;
    bool     ap_active;
    ap_reason_t ap_reason;
    char     ap_ssid[33];
    uint8_t  ap_clients;
    bool     time_synced;
} wifi_status_t;

void wifi_init(void);
void wifi_start_ap(ap_reason_t reason);
void wifi_stop_ap(void);
void wifi_get_status(wifi_status_t *st);
bool wifi_is_connected(void);
