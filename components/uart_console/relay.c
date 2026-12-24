/* ESP32-S3: one binary-safe, full-duplex TCP session on a private IPv4 LAN. */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include "sdkconfig.h"
#include "esphome/core/defines.h"
#include "relay.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"

#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "autobaud_math.h"

#define U UART_NUM_1
#define CHUNK 512
#define STALL_US (30LL * 1000000)
#define FIN_QUIET_US (2LL * 1000000)
static const char *TAG = "uart_relay";
static QueueHandle_t uart_events;
typedef struct { uint32_t epoch, ip, mask;  } link_t;
static link_t link_state;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

static uint32_t reported_baud = CONFIG_RELAY_BAUD;
#ifdef CONFIG_RELAY_AUTOBAUD
static bool reported_scanning = true;
#else
static bool reported_scanning = false;
#endif

void relay_read_status(uint32_t *baud, bool *detecting) {
    portENTER_CRITICAL(&mux);
    *baud = reported_baud; *detecting = reported_scanning;
    portEXIT_CRITICAL(&mux);
}
#ifdef CONFIG_RELAY_AUTOBAUD
static void report_rate(uint32_t baud, bool detecting) {
    portENTER_CRITICAL(&mux);
    reported_baud = baud; reported_scanning = detecting;
    portEXIT_CRITICAL(&mux);
}
#endif

static void on_net(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    (void)arg;
    portENTER_CRITICAL(&mux);
    if (base == WIFI_EVENT && (event == WIFI_EVENT_STA_START || event == WIFI_EVENT_STA_DISCONNECTED)) {
        link_state = (link_t){.epoch = link_state.epoch + 1};
    } else if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        link_state = (link_t){.epoch = link_state.epoch + 1,
                              .ip = e->ip_info.ip.addr, .mask = e->ip_info.netmask.addr};
    } else if (base == IP_EVENT && event == IP_EVENT_STA_LOST_IP) {
        // Preserve the epoch even when the station still has its former DHCP lease.
        link_state.epoch++;
        link_state.ip = link_state.mask = 0;
    }
    portEXIT_CRITICAL(&mux);
}

static bool init_uart(void)
{
    const int tx = CONFIG_RELAY_TX, rx = CONFIG_RELAY_RX;
    int rts = UART_PIN_NO_CHANGE, cts = UART_PIN_NO_CHANGE;
    uart_config_t cfg = {.baud_rate = CONFIG_RELAY_BAUD, .data_bits = UART_DATA_8_BITS,
#ifdef CONFIG_RELAY_AUTOBAUD
        .source_clk = UART_SCLK_XTAL,
#else
        .source_clk = UART_SCLK_DEFAULT,
#endif
        .rx_flow_ctrl_thresh = 96};
#ifdef CONFIG_RELAY_PARITY_EVEN
    cfg.parity = UART_PARITY_EVEN;
#elif defined(CONFIG_RELAY_PARITY_ODD)
    cfg.parity = UART_PARITY_ODD;
#else
    cfg.parity = UART_PARITY_DISABLE;
#endif
#ifdef CONFIG_RELAY_STOP_TWO
    cfg.stop_bits = UART_STOP_BITS_2;
#else
    cfg.stop_bits = UART_STOP_BITS_1;
#endif
#ifdef CONFIG_RELAY_FLOW
    rts = CONFIG_RELAY_RTS;
    cts = CONFIG_RELAY_CTS;
    if (!GPIO_IS_VALID_OUTPUT_GPIO(rts) || !GPIO_IS_VALID_GPIO(cts) ||
        rts == cts || tx == rts || tx == cts || rx == rts || rx == cts) return false;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_CTS_RTS;
#else
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
#endif
    if (!GPIO_IS_VALID_OUTPUT_GPIO(tx) || !GPIO_IS_VALID_GPIO(rx) || tx == rx) return false;
    if (uart_param_config(U, &cfg) != ESP_OK) return false;
    if (uart_set_pin(U, tx, rx, rts, cts, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) return false;
    // No TX ring: only one task owns the peripheral and uart_tx_chars never waits for CTS.
    return uart_driver_install(U, 8192, 0, 64, &uart_events, 0) == ESP_OK;
}

static bool is_private(uint32_t addr_net)
{
    uint32_t a = ntohl(addr_net);
    return (a >> 24) == 10 || (a >> 20) == 0xac1 || (a >> 16) == 0xc0a8;
}

static bool nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static bool retryable(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == ENOBUFS;
}

static int listen_on(uint32_t ip)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(CONFIG_RELAY_PORT),
                            .sin_addr.s_addr = ip};
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (!nonblock(fd) || bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 1) < 0) {
        close(fd);
        return -1;
    }
    char s[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &a.sin_addr, s, sizeof(s)))
        ESP_LOGI(TAG, "Listening on %s:%d", s, CONFIG_RELAY_PORT);
    return fd;
}

static bool scanning;
#ifdef CONFIG_RELAY_AUTOBAUD
#define SCAN_US 1000000LL
static struct {
    uint32_t baud, last_hint;
    size_t cursor, saved_n;
    int64_t deadline;
    bool detector;
    ascii_sample_t sample;
    uint8_t saved[CHUNK];
    esp_log_level_t old_log;
} scan;
#endif

typedef struct {
    uint8_t bytes[CHUNK];
    size_t next, end;
    int64_t progress;
} pending_t;
typedef struct {
    int fd;
    pending_t to_uart, to_net;
    bool fin;
    int64_t last, tx_wait_start;
} session_t;
static session_t ses = {.fd = -1};

static void disconnect_peer(void)
{
#ifdef CONFIG_RELAY_AUTOBAUD
    scan.saved_n = 0;
#endif
    if (ses.fd >= 0) {
        close(ses.fd);
        ESP_LOGI(TAG, "Client released");
    }
    ses = (session_t){.fd = -1};
}

static void drain_events(void)
{
    uart_event_t ev;
    bool damaged = false;
    for (unsigned i = 0; i < 64 && xQueueReceive(uart_events, &ev, 0) == pdTRUE; ++i)
        if (ev.type == UART_FIFO_OVF || ev.type == UART_FRAME_ERR || ev.type == UART_PARITY_ERR)
            damaged = true;
    #ifdef CONFIG_RELAY_AUTOBAUD
    if (scanning) {
        scan.sample.bad |= damaged;
        return;
    }
#endif
    if (damaged && ses.fd >= 0) {
        ESP_LOGW(TAG, "UART overrun or frame/parity error; ending stream");
        disconnect_peer();
    }
}

static void admit(int fd, uint32_t peer, const link_t *net)
{
    if (ses.fd >= 0 || !is_private(peer) || ((peer ^ net->ip) & net->mask) ||
        uart_wait_tx_done(U, 0) != ESP_OK || !nonblock(fd)) {
        close(fd);
        return;
    }
    int one = 1, idle = 30, interval = 5, count = 3;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
    ESP_ERROR_CHECK(uart_flush_input(U));  // Don't replay bytes from before this session.
    ses = (session_t){.fd = fd, .last = esp_timer_get_time()};
#ifdef CONFIG_RELAY_AUTOBAUD
    scan.saved_n = 0;
#endif
    ESP_LOGI(TAG, "Client connected");
}

#ifdef CONFIG_RELAY_AUTOBAUD
static void scan_start(int64_t now)
{
    scan.baud = CONFIG_RELAY_BAUD;
    scan.deadline = now + SCAN_US;
    scan.old_log = esp_log_level_get("uart");
    esp_log_level_set("uart", ESP_LOG_ERROR); // Saturated counters on idle RX are ordinary.
    scan.detector = uart_detect_bitrate_start(U, NULL) == ESP_OK;
    scanning = true;
    ESP_LOGI(TAG, "Auto-baud listening passively (fallback %" PRIu32 "); first client write locks fallback",
             scan.baud);
}

static void scan_set_rate(uint32_t baud)
{
    if (scan.baud != baud) {
        ESP_ERROR_CHECK(uart_set_baudrate(U, baud));
        scan.baud = baud;
        report_rate(baud, true);
        ESP_LOGI(TAG, "Auto-baud trying %" PRIu32, baud);
    }
    ESP_ERROR_CHECK(uart_flush_input(U));
    xQueueReset(uart_events);
    scan.sample = (ascii_sample_t){0};
    scan.saved_n = 0;
}

static edge_measure_t scan_stop_detector(void)
{
    uart_bitrate_res_t r = {0};
    if (!scan.detector) return (edge_measure_t){0};
    scan.detector = false;
    // false is essential: true releases pins and disables the UART module.
    if (uart_detect_bitrate_stop(U, false, &r) != ESP_OK) return (edge_measure_t){0};
    return (edge_measure_t){r.clk_freq_hz, r.low_period, r.high_period,
                           r.pos_period, r.neg_period, r.edge_cnt};
}

static void scan_finish(int64_t now, bool confirmed)
{
    (void)scan_stop_detector();
    if (!confirmed) {
        scan_set_rate(CONFIG_RELAY_BAUD);
    } else if (ses.fd >= 0 && scan.saved_n) {
        // Only this active client's received prefix is held, never earlier
        // sessions. Subsequent serial bytes continue in the driver's RX ring.
        memcpy(ses.to_net.bytes, scan.saved, scan.saved_n);
        ses.to_net.next = 0;
        ses.to_net.end = scan.saved_n;
        ses.to_net.progress = ses.last = now;
    }
    scan.saved_n = 0;
    scanning = false;
    report_rate(scan.baud, false);
    esp_log_level_set("uart", scan.old_log);
    ESP_LOGI(TAG, "UART baud locked at %" PRIu32 " (%s)",
             scan.baud, confirmed ? "received ASCII" : "configured fallback, client input");
}

// Until confidence, never forward bytes at an unconfirmed candidate rate.
static bool scan_tick(int64_t now)
{
    uint8_t b[CHUNK];
    int got = uart_read_bytes(U, b, sizeof(b), 0);
    if (got < 0) return false;
    for (int i = 0; i < got; ++i) ascii_observe(&scan.sample, b[i]);
    if (ses.fd >= 0 && got > 0) {
        size_t keep = (size_t)got;
        if (keep > CHUNK - scan.saved_n) keep = CHUNK - scan.saved_n;
        memcpy(scan.saved + scan.saved_n, b, keep);
        scan.saved_n += keep;
    }
    // Drain any just-reported frame/parity/overrun event before deciding that
    // printable bytes are evidence of correctly framed data.
    drain_events();
    // Check once per second, sooner on a substantial clean burst so a
    // confirmed stream starts flowing before the first full-second boundary.
    if (now >= scan.deadline || (!scan.sample.bad && scan.sample.printable >= 32 && scan.sample.distinct)) {
        edge_measure_t m = scan_stop_detector();
        uint32_t hint = auto_hint(m);
        if (auto_confident(scan.sample, scan.baud, hint)) {
            scan_finish(now, true);
            return true;
        }
        // An incomplete/noisy window is never delivered. If RX is silent,
        // leave rate unchanged while rearming; otherwise move to a candidate.
        uint32_t next = scan.baud;
        if (hint && hint != scan.baud && hint != scan.last_hint) {
            next = hint;
            scan.last_hint = hint; // Try each changed hardware hint once.
        } else if (scan.sample.any || scan.sample.bad || m.edges) {
            do {
                next = auto_rates[scan.cursor++ % AUTO_RATE_COUNT];
            } while (next == scan.baud);
        }
        scan_set_rate(next);
        scan.detector = uart_detect_bitrate_start(U, NULL) == ESP_OK;
        scan.deadline = now + SCAN_US;
    }
    if (ses.fd >= 0) {
        uint8_t p;
        // PEEK does not consume any TCP data. The normal pump gets the first byte
        // after we have explicitly locked the initial rate, even after silence.
        int n = recv(ses.fd, &p, 1, MSG_PEEK);
        if (n > 0) {
            scan_finish(now, false);
        } else if (n == 0) {
            if (!ses.fin) { ses.fin = true; ses.last = now; }
            if (now - ses.last >= FIN_QUIET_US) return false;
        } else if (!retryable()) return false;
    }
    return true;
}
#endif

// One tick, both directions. Never drop or duplicate the unsent tail of a partial write.
static bool pump(int64_t now)
{
    pending_t *u = &ses.to_uart, *n = &ses.to_net;
    if (!ses.fin && u->next == u->end) {
        int got = recv(ses.fd, u->bytes, sizeof(u->bytes), 0);
        if (got > 0) { u->next = 0; u->end = got; u->progress = now; }
        else if (got == 0) { ses.fin = true; ses.last = now; }
        else if (!retryable()) return false;
    }
    if (u->next < u->end) {
        int out = uart_tx_chars(U, (const char *)u->bytes + u->next, u->end - u->next);
        if (out < 0) return false;
        if (out > 0) { u->next += out; u->progress = ses.last = now; }
        else if (now - u->progress > STALL_US) return false;
    }
    if (n->next == n->end) {
        int got = uart_read_bytes(U, n->bytes, sizeof(n->bytes), 0);
        if (got < 0) return false;
        if (got > 0) { n->next = 0; n->end = got; n->progress = ses.last = now; }
    }
    if (n->next < n->end) {
        int out = send(ses.fd, n->bytes + n->next, n->end - n->next, 0);
        if (out > 0) { n->next += out; n->progress = ses.last = now; }
        else if (out == 0 || !retryable() || now - n->progress > STALL_US) return false;
    }
    // A client may shut down only its write side and still expect the UART reply.
    if (ses.fin && u->next == u->end && n->next == n->end) {
        // At low baud a whole FIFO can take several seconds after the final enqueue.
        // Allow a response window measured from physical TX drain, not from enqueue.
        if (uart_wait_tx_done(U, 0) != ESP_OK) {
            if (!ses.tx_wait_start) ses.tx_wait_start = now;
            if (now - ses.tx_wait_start > STALL_US) return false;
            ses.last = now;
        } else if (now - ses.last >= FIN_QUIET_US) {
            return false;
        }
    }
    return true;
}

static void relay_worker(void *arg)
{
    (void)arg;
    // ESPHome owns Wi-Fi, NVS, and Improv. Observe station state; never call esp_wifi_connect().
    portENTER_CRITICAL(&mux);
    const uint32_t before = link_state.epoch;
    portEXIT_CRITICAL(&mux);
    esp_netif_t *ni = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info = {0};
    wifi_ap_record_t ap;
    if (ni && esp_wifi_sta_get_ap_info(&ap) == ESP_OK && esp_netif_get_ip_info(ni, &info) == ESP_OK) {
        portENTER_CRITICAL(&mux);
        if (link_state.epoch == before)
            link_state = (link_t){.epoch = before + 1, .ip = info.ip.addr, .mask = info.netmask.addr};
        portEXIT_CRITICAL(&mux);
    }
#ifdef CONFIG_RELAY_AUTOBAUD
    scan_start(esp_timer_get_time());
#endif
    uint32_t epoch = 0;
    int srv = -1;
    int64_t next_listen = 0;
    for (;;) {
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&mux);
        link_t net = link_state;
        portEXIT_CRITICAL(&mux);
        if (epoch != net.epoch) {
            disconnect_peer();
            if (srv >= 0) close(srv);
            srv = -1; epoch = net.epoch; next_listen = 0;
            if (net.ip && !is_private(net.ip)) ESP_LOGW(TAG, "Not listening on non-private IPv4");
        }
        drain_events();
        if (srv < 0 && is_private(net.ip) && net.mask && now >= next_listen) {
            srv = listen_on(net.ip);
            next_listen = now + 1000000;
        }
        if (srv >= 0) {
            struct sockaddr_in addr;
            socklen_t len = sizeof(addr);
            int fd = accept(srv, (struct sockaddr *)&addr, &len);
            if (fd >= 0) admit(fd, addr.sin_addr.s_addr, &net);
            else if (!retryable()) {
                close(srv); srv = -1; next_listen = now + 1000000;
            }
        }
#ifdef CONFIG_RELAY_AUTOBAUD
        if (scanning && !scan_tick(now)) disconnect_peer();
#endif
        if (!scanning && ses.fd >= 0 && !pump(now)) disconnect_peer();
        vTaskDelay(scanning || ses.fd >= 0 ? 1 : pdMS_TO_TICKS(20));
    }
}

bool relay_start(void)
{
    if (!init_uart()) return false;
    esp_event_handler_instance_t wh = NULL, ih = NULL;
    if (esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_net, NULL, &wh) != ESP_OK) goto fail;
    if (esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, on_net, NULL, &ih) != ESP_OK) goto fail;
    if (xTaskCreate(relay_worker, "uart_relay", 6144, NULL, 3, NULL) == pdPASS) return true;
fail:
    if (ih) esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ih);
    if (wh) esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wh);
    uart_driver_delete(U);
    return false;
}

uint32_t relay_private_ip(uint32_t *mask)
{
    portENTER_CRITICAL(&mux);
    const link_t net = link_state;
    portEXIT_CRITICAL(&mux);
    *mask = net.mask;
    return net.mask && is_private(net.ip) ? net.ip : 0;
}
