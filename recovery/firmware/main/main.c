/* USB-OTG CDC, NOT ESP's USB Serial/JTAG console. The target is on UART1. */
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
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
static _Alignas(max_align_t) uint8_t fallback[32768];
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
static bool diag_send(const char *line, int len, size_t cap)
{
    if (len <= 0 || (size_t)len >= cap || tud_cdc_n_write_available(1) < (unsigned)len)
        return false;
    tud_cdc_n_write(1, line, len);
    tud_cdc_n_write_flush(1);
    return true;
}
static void diagnostics(uint64_t now_ms)
{
    static uint64_t last_status, last_index, cursor, end;
    static enum { INDEX_IDLE, INDEX_START, INDEX_ROWS } index_state;
    if (!tud_cdc_n_connected(1)) {
        index_state = INDEX_IDLE;
        return;
    }
    /* Diagnostic commands cannot reach the target UART. 'i' enumerates
     * sealed chunk metadata only; no copy of the archive or payload. */
    uint8_t cmd[16];
    size_t n = tud_cdc_n_read(1, cmd, sizeof cmd);
    for (size_t i = 0; i < n; ++i) {
        if (cmd[i] == 'i' || cmd[i] == 'I') {
            cursor = p.first_seq;
            end = p.first_seq + p.count;
            index_state = INDEX_START;
        }
    }
    char line[480];
    if (now_ms - last_status >= 1000) {
        int len = snprintf(line, sizeof line,
            "capacity=%u arena=%u records=%u blocks=%u stored=%u pending=%u queued=%u "
            "captured=%" PRIu64 " evicted=%" PRIu64 " usb_submitted=%" PRIu64
            " oldest_ms=%" PRIu64 " newest_ms=%" PRIu64
            " decode_errors=%" PRIu64 " fifo_overruns=%" PRIu32
            " rx_pressure=%" PRIu32 " frame_errors=%" PRIu32 " parity_errors=%" PRIu32 "\r\n",
            (unsigned)p.cap, (unsigned)p.arena_cap, (unsigned)p.index_cap,
            (unsigned)p.count, (unsigned)p.stored, (unsigned)(p.pending_end - p.pending_pos),
            (unsigned)p.queued, p.captured, p.evicted, p.submitted,
            pump_oldest_ms(&p), pump_newest_ms(&p), p.decode_errors,
            fifo_overruns, rx_pressure, framing, parity);
        if (diag_send(line, len, sizeof line)) last_status = now_ms;
        return;
    }
    /* At most one metadata row every 10 ms; never interfere with console
     * output or allocate a snapshot. Evicted/drained rows are reported. */
    if (index_state == INDEX_IDLE || now_ms - last_index < 10) return;
    int len;
    if (index_state == INDEX_START) {
        len = snprintf(line, sizeof line, "index_begin first=%" PRIu64 " end=%" PRIu64 "\r\n", cursor, end);
        if (diag_send(line, len, sizeof line)) index_state = INDEX_ROWS;
    } else if (cursor >= end) {
        len = snprintf(line, sizeof line, "index_end\r\n");
        if (diag_send(line, len, sizeof line)) index_state = INDEX_IDLE;
    } else if (cursor < p.first_seq) {
        uint64_t gap_end = p.first_seq < end ? p.first_seq : end;
        len = snprintf(line, sizeof line, "index_gap from=%" PRIu64 " to=%" PRIu64 "\r\n", cursor, gap_end);
        if (diag_send(line, len, sizeof line)) cursor = gap_end;
    } else {
        const struct block *b = pump_block(&p, cursor);
        if (!b) { index_state = INDEX_IDLE; return; }
        len = snprintf(line, sizeof line,
            "block=%" PRIu64 " first_ms=%" PRIu64 " last_ms=%" PRIu64
            " logical=%u stored=%u sent=%u\r\n",
            cursor, b->first_ms, b->last_ms, (unsigned)b->logical,
            (unsigned)b->stored, (unsigned)b->sent);
        if (diag_send(line, len, sizeof line)) ++cursor;
    }
    last_index = now_ms;
}
void app_main(void)
{
    configure_target();
    size_t cap = 1792U * 1024U;
    /* ESP-IDF's ordinary heap allocation need not meet struct block's
     * alignment on Xtensa. An unaligned PSRAM arena fails pump_init(). */
    uint8_t *buf = heap_caps_aligned_alloc(_Alignof(struct block), cap,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pump_init(&p, buf, cap)) {
        heap_caps_free(buf);
        if (!pump_init(&p, fallback, sizeof fallback)) abort();
    }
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
        uint64_t now_ms = (uint64_t)esp_timer_get_time() / 1000u;
        pump_step(&p, &io, now_ms);
        if (p.active) tud_cdc_n_write_flush(CDC);
        p.active = active;
        diagnostics(now_ms);
        xSemaphoreGive(lock);
        vTaskDelay(1);
    }
}
