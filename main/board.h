// Pin map for the Heltec WiFi LoRa 32 V3 (ESP32-S3 + SX1262).
#pragma once

// SX1262 (SPI2)
#define PIN_LORA_NSS    8
#define PIN_LORA_SCK    9
#define PIN_LORA_MOSI   10
#define PIN_LORA_MISO   11
#define PIN_LORA_RST    12
#define PIN_LORA_BUSY   13
#define PIN_LORA_DIO1   14

// On-board SSD1306 OLED (own I2C bus)
#define PIN_OLED_SDA    17
#define PIN_OLED_SCL    18
#define PIN_OLED_RST    21
#define OLED_I2C_ADDR   0x3C

// External BMP280 / BME280 (second I2C bus)
#define PIN_ENV_SDA     41
#define PIN_ENV_SCL     42

// Misc
#define PIN_BUTTON_PRG  0   // active low
#define PIN_LED         35  // active high
#define PIN_VEXT        36  // active low: powers the OLED
