# Bresser Feeder

Firmware for a **Heltec WiFi LoRa 32 V3** (ESP32-S3 + SX1262) that receives a
**Bresser 7-in-1** outdoor weather sensor directly on 868 MHz and publishes the
data itself, replacing the WiFi module of the Bresser WSX3001 console.

- Receives and decodes the 7-in-1 sensor (temperature, humidity, wind, rain, light, UV).
- Measures indoor temperature and pressure with a BMP280 (a BME280 is detected
  automatically and its humidity is used).
- Uploads to an AWEKAS-format receiver ([awekas-receiver](https://github.com/TioRuben/awekas-receiver))
  and to Weather Underground.
- Web configuration portal, both on its own access point and on the home network,
  protected with HTTP Basic authentication, with firmware updates over WiFi.
- Status screen on the OLED on demand, status LED heartbeat.

Written in C on ESP-IDF 5.4, without Arduino.

## Hardware

| Part | Connection |
|------|------------|
| BMP280 / BME280 module VIN | 3V3 (J3 pin 2/3); do **not** use Ve, it depends on Vext |
| GND | GND |
| SDA | GPIO41 (J3 pin 8) |
| SCL | GPIO42 (J3 pin 7) |

The on-board SX1262, OLED, PRG button and LED are used as wired by Heltec
(see [main/board.h](main/board.h)).

## Building

Requires ESP-IDF 5.4.

1. Create a `.env` file in the project root (it is git-ignored). Its values are
   compiled in as **defaults**; anything saved from the web portal overrides them.

   ```
   WIFI_SSID=
   WIFI_PASSWORD=
   AWEKAS_URL=http://receiver.example.org/
   AWEKAS_ID=
   AWEKAS_KEY=
   WUNDERGROUND_ID=
   WUNDERGROUND_KEY=
   WEB_USER=
   WEB_PASSWORD=
   ```

   `AWEKAS_KEY` is the value sent as `PASSWORD`, i.e. already
   `sha256(user + salt)` as the receiver expects. `WEB_USER` / `WEB_PASSWORD`
   protect the web portal; leave `WEB_USER` empty to disable the password. If `AWEKAS_URL` does not
   contain a `.php` path, `weatherstation/updateweatherstation.php` is appended.

2. Build and flash:

   ```
   idf.py set-target esp32s3
   idf.py -p COM4 flash monitor
   ```

## Usage

### PRG button

| Action | Result |
|--------|--------|
| Short press | Shows the status screen for 20 s |
| Hold 1 s | Screen shows a countdown |
| Hold 5 s | Starts the configuration access point |

### Configuration portal

- With no WiFi configured, the device starts an open access point
  `BresserFeeder-XXXX`. Connect to it and open `http://192.168.4.1`
  (the captive portal usually opens it automatically).
- If the configured network cannot be reached for 3 minutes, the access point
  is opened as well, while the station keeps retrying. It closes once the
  station connects and no client is using it.
- An access point opened with the button closes after 15 minutes once the
  station is connected and no client is using it.
- On the home network the same page is at `http://<device-ip>/` or
  `http://bresserfeeder.local/`.
- The portal asks for the `WEB_USER` / `WEB_PASSWORD` credentials (HTTP Basic,
  also on the access point). They can be changed in the portal. HTTP Basic over
  plain HTTP is not encrypted, so treat the portal as LAN-only. If the password is
  lost, erase the flash (`idf.py -p COM4 erase-flash flash`) to return to the
  `.env` defaults.
- Secrets (WiFi password, web password, AWEKAS hash, WU key) are never shown; leave the field
  empty to keep the stored value. Saving restarts the device. There is also a
  plain **Restart** button.

JSON endpoints: `GET /api/status`, `GET /api/config`, `POST /api/config`
(form-encoded), `POST /api/reboot`, `GET /api/scan`, `POST /api/ota`.

### Firmware update over WiFi

In the portal's *Firmware update* section, choose `build/bresserfeeder.bin` and
install it. From the command line:

```
curl -u user:password --data-binary @build/bresserfeeder.bin http://bresserfeeder.local/api/ota
```

The image is written to the inactive OTA slot and validated before switching.
The new firmware is only confirmed once it connects to WiFi; if it cannot within
5 minutes it restarts and the bootloader rolls back to the previous image.

### Status LED

| Pattern | Meaning |
|---------|---------|
| Double blink every 2 s (heartbeat) | Everything OK |
| Fast blink (5 Hz) | Configuration access point active |
| Slow blink (1 Hz) | Not connected to WiFi |
| Single short blink every 2 s | No sensor packet in the last 2 minutes |
| Triple blink every 2 s | An upload service failed 3 times in a row |
| Solid | Booting |

### Status screen

WiFi SSID and signal, IP and channel, sensor ID / RF signal / age of the last
packet, outdoor temperature, humidity and UV, wind, rain (last hour / today),
indoor temperature and sea-level pressure, and the state of both uploads.

## Data and uploads

- **Receiver (AWEKAS format)**: plain HTTP `GET` on every new sensor packet
  (about every 12 s; configurable), with `action=updateraww&realtime=1&rtfreq=5&dateutc=now`
  and all values in imperial units, exactly as the console sent them. Values
  that are not measured are left out: `indoorhumidity` is only sent with a
  BME280, and `baromin` / `indoortempf` are skipped if the pressure sensor
  fails (the receiver skips missing fields since awekas-receiver 3bf884e).
- **Weather Underground**: HTTPS `GET` to
  `weatherstation.wunderground.com/weatherstation/updateweatherstation.php`
  with `action=updateraw&dateutc=now`, every 60 s by default, with the same
  rule for values that are not measured.
- `rainin` is the rain of the past 60 minutes and `dailyrainin` the rain since
  local midnight (time zone configurable, default Europe/Madrid). The sensor
  only sends a cumulative counter; the daily total is kept in NVS so it survives
  restarts, and counter resets (battery change) are handled.
- `baromin` is the station pressure reduced to sea level using the configured (default 3 m)
  altitude and the outdoor temperature.
- `solarradiation` is derived from the lux reading (default 126.7 lx per W/m²).
- Uploads stop if no sensor packet arrived for 5 minutes.

## Robustness

- WiFi country is set to ES, so channels 12 and 13 work; scanning covers all channels.
- Reconnection with exponential backoff (up to 30 s); the device restarts after
  30 minutes without WiFi when nobody is using the access point.
- Two 3 MB OTA app partitions with bootloader rollback.

## Credits

The 7-in-1 decoder ([main/bresser.c](main/bresser.c)) is a C port of
[BresserWeatherSensorReceiver](https://github.com/matthias-bs/BresserWeatherSensorReceiver)
by matthias-bs (MIT License), which builds on the
[rtl_433](https://github.com/merbanan/rtl_433) Bresser decoders.

## License

MIT, see [LICENSE](LICENSE). The Bresser decoder in `main/bresser.c` is a port
of MIT-licensed code; see Credits above.
