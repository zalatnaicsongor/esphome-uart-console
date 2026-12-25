/* USB-OTG CDC, NOT ESP's USB Serial/JTAG console. The target is on UART1. */
#include <stdio.h>
#include <inttypes.h>
#include "esp_heap_caps.h"
#include "driver/uart.h"
#include "esp_check.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"
#include "pump.h"

enum { TARGET = UART_NUM_1, TARGET_TX = 17, TARGET_RX = 18, CDC = 0 };
static SemaphoreHandle_t lock;
static struct pump p;
static QueueHandle_t uart_events;
static uint32_t fifo_overruns, rx_pressure, framing, parity;
static uint8_t fallback[32768];
static char serial_number[20];
static const char *strings[] = {
    (const char[]){0x09, 0x04}, "Personal Lab", "W1700K Recovery UART",
    serial_number, "W1700K serial"
};

static size_t usb_read(uint8_t *b, size_t n) { return tud_cdc_n_read(CDC, b, n); }
static size_t usb_write(uint8_t *b, size_t n)
{
    /* Don't add a stack-sized queue when a host stops draining its port.
     * Hold the bulk of pending output in our observable history instead. */
    if (tud_cdc_n_write_available(CDC) < CONFIG_TINYUSB_CDC_TX_BUFSIZE) return 0;
    return tud_cdc_n_write(CDC, b, n);
}
static size_t target_read(uint8_t *b, size_t n)
{
    int r = uart_read_bytes(TARGET, b, n, 0);
    return r > 0 ? (size_t)r : 0;
}
static size_t target_write(uint8_t *b, size_t n)
{
    int r = uart_tx_chars(TARGET, (const char *)b, n);
    return r > 0 ? (size_t)r : 0;
}
static const struct io_ops io = { usb_read, target_write, target_read, usb_write };

static void reset_session(bool open)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (p.active != open) {
        /* No application command queue crosses DTR-low or an unplug. UART
         * bytes already submitted to the hardware FIFO may finish normally. */
        pump_session(&p, open);
        /* Keep target RX history and ongoing input from the device. */
        if (tud_mounted()) {
            tud_cdc_n_read_flush(CDC);
            tud_cdc_n_write_clear(CDC);
        }
    }
    xSemaphoreGive(lock);
}
static void line_state(int itf, cdcacm_event_t *event)
{
    if (itf == CDC) reset_session(event->line_state_changed_data.dtr);
}
static void usb_event(tinyusb_event_t *event, void *arg)
{
    (void)arg;
    /* Fresh enumeration is also a session boundary: a USB bus reset may
     * trigger a new mount without first notifying the application of unmount. */
    if (event->id == TINYUSB_EVENT_DETACHED || event->id == TINYUSB_EVENT_ATTACHED)
        reset_session(false);
}
static void configure_target(void)
{
    const uart_config_t cfg = {
        .baud_rate = 115200, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT
    };
    ESP_ERROR_CHECK(uart_param_config(TARGET, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(TARGET, TARGET_TX, TARGET_RX,
                    UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    /* No TX ring; reads interrupt-driven with bounded RX storage. */
    ESP_ERROR_CHECK(uart_driver_install(TARGET, 8192, 0, 64, &uart_events, 0));
}
static void monitor_uart(void)
{
    uart_event_t e;
    for (int i=0; i<64 && xQueueReceive(uart_events, &e, 0); ++i) {
        switch (e.type) {
        case UART_FIFO_OVF: ++fifo_overruns; break;
        case UART_BUFFER_FULL: ++rx_pressure; break;
        case UART_FRAME_ERR: ++framing; break;
        case UART_PARITY_ERR: ++parity; break;
        default: break;
        }
    }
}
static void diagnostics(void)
{
    static TickType_t last;
    if (!tud_cdc_n_connected(1)) return;
    tud_cdc_n_read_flush(1); /* Diagnostic interface is read-only. */
    TickType_t now = xTaskGetTickCount();
    if (now - last < pdMS_TO_TICKS(1000)) return;
    last = now;
    char line[272];
    int len = snprintf(line, sizeof line,
        "capacity=%u queued=%u captured=%" PRIu64 " evicted=%" PRIu64
        " usb_submitted=%" PRIu64 " fifo_overruns=%" PRIu32
        " rx_pressure=%" PRIu32 " frame_errors=%" PRIu32 " parity_errors=%" PRIu32 "\r\n",
        (unsigned)p.cap, (unsigned)p.used, p.captured, p.evicted, p.submitted,
        fifo_overruns, rx_pressure, framing, parity);
    if (len > 0 && len < sizeof line && tud_cdc_n_write_available(1) >= (unsigned)len) {
        tud_cdc_n_write(1, line, len);
        tud_cdc_n_write_flush(1);
    }
}
void app_main(void)
{
    configure_target();
    size_t cap = 1792U * 1024U;
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { cap = sizeof fallback; buf = fallback; }
    pump_init(&p, buf, cap);
    lock = xSemaphoreCreateMutex();
    configASSERT(lock);
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_efuse_mac_get_default(mac));
    snprintf(serial_number, sizeof serial_number, "KIRBY-%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    tinyusb_config_t usb = TINYUSB_DEFAULT_CONFIG();
    usb.descriptor.string = strings;
    usb.descriptor.string_count = sizeof strings / sizeof strings[0];
    usb.event_cb = usb_event;
    ESP_ERROR_CHECK(tinyusb_driver_install(&usb));
    const tinyusb_config_cdcacm_t cdc = {
        .cdc_port = CDC, .callback_line_state_changed = line_state
    };
    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&cdc));
    const tinyusb_config_cdcacm_t diag = { .cdc_port = TINYUSB_CDC_ACM_1 };
    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&diag));
    if (tud_cdc_n_connected(CDC)) reset_session(true);
    for (;;) {
        xSemaphoreTake(lock, portMAX_DELAY);
        /* During USB suspend, temporarily stop submitting either direction,
         * without forgetting a still-open DTR session or its pending input. */
        bool active = p.active;
        p.active = active && tud_cdc_n_connected(CDC);
        monitor_uart();
        pump_step(&p, &io);
        if (p.active) tud_cdc_n_write_flush(CDC);
        p.active = active;
        diagnostics();
        xSemaphoreGive(lock);
        vTaskDelay(1);
    }
}
