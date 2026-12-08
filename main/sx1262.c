// Minimal SX1262 driver for GFSK reception (Heltec WiFi LoRa 32 V3).
// Command set and register addresses from the Semtech SX1261/2 datasheet rev 2.1.
#include "sx1262.h"
#include <string.h>
#include "board.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

static const char *TAG = "sx1262";

#define CMD_SET_STANDBY            0x80
#define CMD_SET_RX                 0x82
#define CMD_SET_RF_FREQUENCY       0x86
#define CMD_SET_PACKET_TYPE        0x8A
#define CMD_SET_MODULATION_PARAMS  0x8B
#define CMD_SET_PACKET_PARAMS      0x8C
#define CMD_SET_BUFFER_BASE_ADDR   0x8F
#define CMD_CALIBRATE              0x89
#define CMD_CALIBRATE_IMAGE        0x98
#define CMD_SET_REGULATOR_MODE     0x96
#define CMD_SET_DIO3_AS_TCXO       0x97
#define CMD_SET_DIO2_AS_RF_SWITCH  0x9D
#define CMD_SET_DIO_IRQ_PARAMS     0x08
#define CMD_CLEAR_IRQ_STATUS       0x02
#define CMD_CLEAR_DEVICE_ERRORS    0x07
#define CMD_WRITE_REGISTER         0x0D
#define CMD_READ_REGISTER          0x1D
#define CMD_READ_BUFFER            0x1E
#define CMD_GET_IRQ_STATUS         0x12
#define CMD_GET_RX_BUFFER_STATUS   0x13
#define CMD_GET_PACKET_STATUS      0x14
#define CMD_GET_RSSI_INST          0x15
#define CMD_GET_DEVICE_ERRORS      0x17
#define CMD_GET_STATUS             0xC0

#define REG_SYNC_WORD_0            0x06C0
#define REG_RX_GAIN                0x08AC

#define IRQ_RX_DONE                0x0002
#define IRQ_ALL                    0x03FF

static spi_device_handle_t s_spi;
static SemaphoreHandle_t s_irq_sem;
static SemaphoreHandle_t s_lock;
static uint8_t s_payload_len;

static void IRAM_ATTR dio1_isr(void *arg)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_irq_sem, &hp);
    if (hp) portYIELD_FROM_ISR();
}

static esp_err_t wait_busy(uint32_t timeout_ms)
{
    int64_t limit = (int64_t)timeout_ms * 1000;
    int64_t waited = 0;
    while (gpio_get_level(PIN_LORA_BUSY)) {
        if (waited > 2000) {
            vTaskDelay(1);
            waited += 1000 * portTICK_PERIOD_MS;
        } else {
            esp_rom_delay_us(10);
            waited += 10;
        }
        if (waited > limit) return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

// Full-duplex transfer of tx (len bytes); rx may be NULL.
static esp_err_t xfer(const uint8_t *tx, uint8_t *rx, size_t len)
{
    esp_err_t err = wait_busy(100);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BUSY stuck high");
        return err;
    }
    spi_transaction_t t = { .length = len * 8, .tx_buffer = tx, .rx_buffer = rx };
    return spi_device_polling_transmit(s_spi, &t);
}

static esp_err_t cmd(uint8_t op, const uint8_t *args, size_t n)
{
    uint8_t buf[16];
    buf[0] = op;
    if (n) memcpy(&buf[1], args, n);
    return xfer(buf, NULL, n + 1);
}

// Read command: opcode, then one status/NOP byte, then n data bytes.
static esp_err_t cmd_read(uint8_t op, uint8_t *out, size_t n)
{
    uint8_t tx[16] = { op }, rx[16];
    esp_err_t err = xfer(tx, rx, n + 2);
    if (err == ESP_OK) memcpy(out, &rx[2], n);
    return err;
}

static esp_err_t write_reg(uint16_t addr, const uint8_t *data, size_t n)
{
    uint8_t buf[16] = { CMD_WRITE_REGISTER, addr >> 8, addr & 0xFF };
    memcpy(&buf[3], data, n);
    return xfer(buf, NULL, n + 3);
}

static uint8_t get_status(void)
{
    uint8_t tx[2] = { CMD_GET_STATUS, 0 }, rx[2] = { 0 };
    xfer(tx, rx, 2);
    return rx[1];
}

static uint16_t get_device_errors(void)
{
    uint8_t e[2] = { 0 };
    cmd_read(CMD_GET_DEVICE_ERRORS, e, 2);
    return (e[0] << 8) | e[1];
}

esp_err_t sx1262_init(const sx1262_fsk_cfg_t *cfg)
{
    s_irq_sem = xSemaphoreCreateBinary();
    s_lock = xSemaphoreCreateMutex();
    s_payload_len = cfg->payload_len;

    gpio_config_t out = { .pin_bit_mask = 1ULL << PIN_LORA_RST, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&out);
    gpio_config_t in = { .pin_bit_mask = 1ULL << PIN_LORA_BUSY, .mode = GPIO_MODE_INPUT };
    gpio_config(&in);
    gpio_config_t irq = { .pin_bit_mask = 1ULL << PIN_LORA_DIO1, .mode = GPIO_MODE_INPUT,
                          .intr_type = GPIO_INTR_POSEDGE };
    gpio_config(&irq);
    gpio_install_isr_service(0);  // may already be installed
    gpio_isr_handler_add(PIN_LORA_DIO1, dio1_isr, NULL);

    spi_bus_config_t bus = { .mosi_io_num = PIN_LORA_MOSI, .miso_io_num = PIN_LORA_MISO,
                             .sclk_io_num = PIN_LORA_SCK, .quadwp_io_num = -1, .quadhd_io_num = -1,
                             .max_transfer_sz = 300 };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_DISABLED));
    spi_device_interface_config_t dev = { .clock_speed_hz = 8 * 1000 * 1000, .mode = 0,
                                          .spics_io_num = PIN_LORA_NSS, .queue_size = 2 };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &s_spi));

    // Hardware reset
    gpio_set_level(PIN_LORA_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(2));
    gpio_set_level(PIN_LORA_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    if (wait_busy(100) != ESP_OK) return ESP_ERR_NOT_FOUND;

    uint8_t a[8];
    a[0] = 0x00;  // STDBY_RC
    cmd(CMD_SET_STANDBY, a, 1);
    uint8_t st = get_status();
    if (((st >> 4) & 0x07) != 0x02) {
        ESP_LOGE(TAG, "unexpected status 0x%02x after standby", st);
        return ESP_ERR_NOT_FOUND;
    }

    cmd(CMD_CLEAR_DEVICE_ERRORS, (uint8_t[]){ 0, 0 }, 2);
    // TCXO on DIO3: 1.8 V, 5 ms startup (320 x 15.625 us)
    a[0] = 0x02; a[1] = 0x00; a[2] = 0x01; a[3] = 0x40;
    cmd(CMD_SET_DIO3_AS_TCXO, a, 4);
    a[0] = 0x7F;  // calibrate all blocks
    cmd(CMD_CALIBRATE, a, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    wait_busy(50);
    uint16_t errs = get_device_errors();
    if (errs) ESP_LOGW(TAG, "device errors after calibration: 0x%04x", errs);
    cmd(CMD_CLEAR_DEVICE_ERRORS, (uint8_t[]){ 0, 0 }, 2);

    a[0] = 0x01; cmd(CMD_SET_DIO2_AS_RF_SWITCH, a, 1);
    a[0] = 0x01; cmd(CMD_SET_REGULATOR_MODE, a, 1);  // DC-DC
    a[0] = 0x00; cmd(CMD_SET_PACKET_TYPE, a, 1);     // GFSK

    // Image calibration for 863-870 MHz
    a[0] = 0xD7; a[1] = 0xDB;
    cmd(CMD_CALIBRATE_IMAGE, a, 2);
    wait_busy(50);

    uint32_t frf = (uint32_t)(((uint64_t)cfg->freq_hz << 25) / 32000000ULL);
    a[0] = frf >> 24; a[1] = frf >> 16; a[2] = frf >> 8; a[3] = frf;
    cmd(CMD_SET_RF_FREQUENCY, a, 4);

    uint32_t br = (uint32_t)((32ULL * 32000000ULL) / cfg->bitrate);
    uint32_t fdev = (uint32_t)(((uint64_t)cfg->fdev_hz << 25) / 32000000ULL);
    a[0] = br >> 16; a[1] = br >> 8; a[2] = br;
    a[3] = 0x00;            // no pulse shaping
    a[4] = cfg->rx_bw;
    a[5] = fdev >> 16; a[6] = fdev >> 8; a[7] = fdev;
    cmd(CMD_SET_MODULATION_PARAMS, a, 8);

    uint8_t pp[9] = {
        cfg->preamble_bits >> 8, cfg->preamble_bits & 0xFF,
        0x05,                    // preamble detector: 16 bits
        cfg->sync_len * 8,       // sync word length in bits
        0x00,                    // no address filtering
        0x00,                    // fixed length packets
        cfg->payload_len,
        0x01,                    // CRC off
        0x00,                    // whitening off
    };
    cmd(CMD_SET_PACKET_PARAMS, pp, 9);

    uint8_t sw[8] = { 0 };
    memcpy(sw, cfg->sync_word, cfg->sync_len);
    write_reg(REG_SYNC_WORD_0, sw, 8);

    uint8_t gain = 0x96;  // boosted RX gain
    write_reg(REG_RX_GAIN, &gain, 1);

    a[0] = 0x00; a[1] = 0x00;
    cmd(CMD_SET_BUFFER_BASE_ADDR, a, 2);

    uint8_t irqp[8] = { 0, IRQ_RX_DONE, 0, IRQ_RX_DONE, 0, 0, 0, 0 };
    cmd(CMD_SET_DIO_IRQ_PARAMS, irqp, 8);

    errs = get_device_errors();
    ESP_LOGI(TAG, "init ok (%.3f MHz, %lu bps, fdev %lu Hz, errors 0x%04x)",
             cfg->freq_hz / 1e6, (unsigned long)cfg->bitrate, (unsigned long)cfg->fdev_hz, errs);
    return ESP_OK;
}

static void start_rx_locked(void)
{
    uint8_t a[3] = { 0x00 };
    cmd(CMD_SET_STANDBY, a, 1);
    cmd(CMD_CLEAR_IRQ_STATUS, (uint8_t[]){ (IRQ_ALL >> 8), IRQ_ALL & 0xFF }, 2);
    a[0] = 0xFF; a[1] = 0xFF; a[2] = 0xFF;  // continuous RX
    cmd(CMD_SET_RX, a, 3);
}

esp_err_t sx1262_start_rx(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    start_rx_locked();
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

bool sx1262_wait_packet(sx1262_packet_t *pkt, uint32_t timeout_ms)
{
    if (!xSemaphoreTake(s_irq_sem, pdMS_TO_TICKS(timeout_ms))) {
        // Recover from a missed edge: poll the line once.
        if (!gpio_get_level(PIN_LORA_DIO1)) return false;
    }
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t irq[2];
    cmd_read(CMD_GET_IRQ_STATUS, irq, 2);
    uint16_t flags = (irq[0] << 8) | irq[1];
    if (flags & IRQ_RX_DONE) {
        uint8_t bs[2];
        cmd_read(CMD_GET_RX_BUFFER_STATUS, bs, 2);
        uint8_t len = bs[0] ? bs[0] : s_payload_len;
        if (len > sizeof(pkt->data)) len = sizeof(pkt->data);
        uint8_t tx[3 + 64] = { CMD_READ_BUFFER, bs[1], 0 }, rx[3 + 64];
        xfer(tx, rx, 3 + len);
        memcpy(pkt->data, &rx[3], len);
        pkt->len = len;
        uint8_t ps[3];
        cmd_read(CMD_GET_PACKET_STATUS, ps, 3);
        pkt->rssi_dbm = -(float)ps[1] / 2.0f;  // RssiSync
        ok = true;
    }
    start_rx_locked();
    xSemaphoreGive(s_lock);
    return ok;
}

float sx1262_rssi_inst(void)
{
    uint8_t r = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cmd_read(CMD_GET_RSSI_INST, &r, 1);
    xSemaphoreGive(s_lock);
    return -(float)r / 2.0f;
}
