// Minimal SX1262 driver: GFSK receive with fixed packet length.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    uint32_t freq_hz;
    uint32_t bitrate;        // bit/s
    uint32_t fdev_hz;        // frequency deviation
    uint8_t  rx_bw;          // SX126x RX bandwidth code (see datasheet table 13-47)
    uint16_t preamble_bits;
    const uint8_t *sync_word;
    uint8_t  sync_len;       // bytes
    uint8_t  payload_len;    // fixed packet length
} sx1262_fsk_cfg_t;

typedef struct {
    uint8_t data[64];
    uint8_t len;
    float   rssi_dbm;
} sx1262_packet_t;

esp_err_t sx1262_init(const sx1262_fsk_cfg_t *cfg);
// Start continuous RX. Packets are delivered via sx1262_wait_packet().
esp_err_t sx1262_start_rx(void);
// Block up to timeout_ms waiting for a received packet. Returns true when one was read.
bool sx1262_wait_packet(sx1262_packet_t *pkt, uint32_t timeout_ms);
// Instantaneous channel RSSI (noise floor when nothing is transmitting).
float sx1262_rssi_inst(void);
