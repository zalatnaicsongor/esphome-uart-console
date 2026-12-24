/* A local HTTP page is a client of the *same* raw socket as nc, not a second
 * UART driver. Web requests never choose a target address, port or path. */
#include "esphome/core/defines.h"
#include "terminal.h"
#include "terminal_page.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static httpd_handle_t http;
static struct ifreq iface;
static uint32_t bound_ip;

// Native uart_tcp's connection sensor is written on the ESPHome loop, read by HTTP.
static atomic_bool bridge_busy;
void terminal_set_busy(bool busy) { atomic_store(&bridge_busy,busy); }

static bool private_address(uint32_t addr) {
    uint32_t v=ntohl(addr);
    return (v >> 24)==10 || (v >> 20)==0xac1 || (v >> 16)==0xc0a8;
}
static uint32_t station_ip(uint32_t *mask) {
    *mask=0;
    esp_netif_t *ni=esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    wifi_ap_record_t ap;
    esp_netif_ip_info_t info;
    if (!ni || esp_wifi_sta_get_ap_info(&ap)!=ESP_OK ||
        esp_netif_get_ip_info(ni,&info)!=ESP_OK || !private_address(info.ip.addr)) return 0;
    *mask=info.netmask.addr;
    return *mask ? info.ip.addr : 0;
}
// The HTTP server task owns all of the following while http is running.
static int stream = -1;
static int64_t last;
static uint32_t owner;
static char token[33];
static void release(void) {
    if (stream != -1) close(stream);
    stream = -1; token[0] = 0; owner = 0;
}
static void expire(void *unused) {
    (void)unused;
    if (stream >= 0 && esp_timer_get_time() - last > 15000000LL) release();
}
static bool get_addrs(int fd, uint32_t *peer, uint32_t *local) {
    struct sockaddr_in p, l;
    socklen_t len = sizeof(p);
    if (getpeername(fd,(struct sockaddr *)&p,&len) || p.sin_family != AF_INET) return false;
    len = sizeof(l);
    if (getsockname(fd,(struct sockaddr *)&l,&len) || l.sin_family != AF_INET) return false;
    uint32_t mask, ip = station_ip(&mask);
    uint32_t v = ntohl(p.sin_addr.s_addr);
    if (!ip || ip != l.sin_addr.s_addr || ((p.sin_addr.s_addr ^ ip) & mask) ||
        !((v >> 24) == 10 || (v >> 20) == 0xac1 || (v >> 16) == 0xc0a8)) return false;
    *peer = p.sin_addr.s_addr; *local = ip; return true;
}
static esp_err_t allow_peer(httpd_handle_t h, int fd) {
    (void)h; uint32_t p, l;
    return get_addrs(fd,&p,&l) ? ESP_OK : ESP_FAIL;
}
static bool header_is(httpd_req_t *r, const char *name, const char *want) {
    char value[80];
    return httpd_req_get_hdr_value_str(r,name,value,sizeof(value)) == ESP_OK && !strcmp(value,want);
}
static bool admit_http(httpd_req_t *r, uint32_t *peer, uint32_t *local) {
    if (!get_addrs(httpd_req_to_sockfd(r),peer,local)) return false;
    char ip[INET_ADDRSTRLEN], with_port[24], origin[32];
    if (!inet_ntop(AF_INET,local,ip,sizeof(ip))) return false;
    snprintf(with_port,sizeof(with_port),"%s:80",ip);
    snprintf(origin,sizeof(origin),"http://%s",ip);
    if (!header_is(r,"Host",ip) && !header_is(r,"Host",with_port)) return false;
    return r->method == HTTP_GET || (header_is(r,"Origin",origin) && header_is(r,"X-UART-Console","1"));
}
static void headers(httpd_req_t *r) {
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"X-Content-Type-Options","nosniff");
    httpd_resp_set_hdr(r,"Content-Security-Policy","default-src 'none'; script-src 'self'; connect-src 'self'; style-src 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
}
static esp_err_t error(httpd_req_t *r, const char *status, const char *msg) {
    httpd_resp_set_status(r,status); httpd_resp_set_type(r,"text/plain");
    httpd_resp_sendstr(r,msg); return ESP_FAIL; // discard unread body and do not reuse connection
}
static esp_err_t handle(httpd_req_t *r) {
    uint32_t p,ip; headers(r);
    if (!admit_http(r,&p,&ip)) return error(r,"403 Forbidden","Use the bridge's own private IPv4 address.");
    if (r->method == HTTP_GET) {
        if (!strcmp(r->uri,"/status")) {
            char json[48];
            snprintf(json,sizeof(json),"{\"baud\":%lu}",(unsigned long)CONSOLE_BAUD_RATE);
            httpd_resp_set_type(r,"application/json"); return httpd_resp_sendstr(r,json);
        }
        const bool js = !strcmp(r->uri,"/app.js");
        httpd_resp_set_type(r,js ? "text/javascript; charset=utf-8":"text/html; charset=utf-8");
        return httpd_resp_sendstr(r,js ? terminal_js : terminal_html);
    }
    expire(NULL);
    if (!strcmp(r->uri,"/open")) {
        if (r->content_len) return error(r,"400 Bad Request","Unexpected body.");
        if (stream >= 0 || atomic_load(&bridge_busy)) return error(r,"409 Conflict","The UART already has an active session.");
        int fd = socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if (fd < 0) return error(r,"503 Service Unavailable","No socket.");
        struct sockaddr_in a = {.sin_family=AF_INET,.sin_port=htons(CONSOLE_TCP_PORT),.sin_addr.s_addr=ip};
        struct timeval tv = {.tv_sec=1};
        if (setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof(tv)) || connect(fd,(struct sockaddr *)&a,sizeof(a))) {
            close(fd); return error(r,"503 Service Unavailable","Bridge is not listening yet.");
        }
        stream=fd; owner=p; last=esp_timer_get_time();
        uint8_t bytes[16]; esp_fill_random(bytes,sizeof(bytes));
        for (size_t i=0; i<sizeof(bytes); ++i) snprintf(token+2*i,3,"%02x",bytes[i]);
        httpd_resp_set_type(r,"text/plain"); return httpd_resp_sendstr(r,token);
    }
    if (stream < 0 || p != owner || !header_is(r,"X-UART-Session",token))
        return error(r,"403 Forbidden","Session expired or owned by another browser.");
    last=esp_timer_get_time();
    if (!strcmp(r->uri,"/close")) {
        release(); return httpd_resp_send(r,NULL,0);
    }
    uint8_t buf[2048];
    if (!strcmp(r->uri,"/tx")) {
        if (r->content_len > sizeof(buf)) return error(r,"413 Payload Too Large","Max 2048 bytes.");
        size_t used=0;
        while (used < r->content_len) {
            int n=httpd_req_recv(r,(char *)buf+used,r->content_len-used);
            if (n <= 0) return error(r,"400 Bad Request","Incomplete request.");
            used+=(size_t)n;
        }
        for (size_t i=0;i<used;) {
            int n=send(stream,buf+i,used-i,0);
            if (n<=0) {release(); return error(r,"409 Conflict","Busy or disconnected. Input is not retried.");}
            i+=(size_t)n;
        }
        return httpd_resp_send(r,NULL,0);
    }
    if (r->content_len) return error(r,"400 Bad Request","Unexpected body.");
    int n=recv(stream,buf,sizeof(buf),MSG_DONTWAIT);
    if (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)) n=-2;
    if (n==0 || n==-1) {
        release(); return error(r,"409 Conflict","Bridge is busy or the UART session ended.");
    }
    httpd_resp_set_type(r,"application/octet-stream");
    return httpd_resp_send(r,(const char*)buf,n==-2 ? 0 : n);
}
void terminal_stop(void) {
    if (http) {httpd_stop(http); http=NULL;}
    release(); bound_ip=0;
}
void terminal_tick(void) {
    uint32_t mask,ip=station_ip(&mask);
    if (ip != bound_ip) terminal_stop();
    if (!ip) return;
    if (http) { (void)httpd_queue_work(http,expire,NULL); return; }
    esp_netif_t *ni=esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!ni || esp_netif_get_netif_impl_name(ni,iface.ifr_name)!=ESP_OK) return;
    httpd_config_t c=HTTPD_DEFAULT_CONFIG();
    c.if_name=&iface; c.open_fn=allow_peer; c.max_open_sockets=3; c.lru_purge_enable=true;
    c.max_uri_handlers=7; c.stack_size=8192; c.recv_wait_timeout=2; c.send_wait_timeout=2;
    if (httpd_start(&http,&c)!=ESP_OK) {http=NULL; return;}
    bound_ip=ip;
    static const char *const paths[]={"/","/app.js","/status","/open","/rx","/tx","/close"};
    for (size_t i=0;i<7;i++) {
        httpd_uri_t u={.uri=paths[i],.method=i<3 ? HTTP_GET : HTTP_POST,.handler=handle};
        if (httpd_register_uri_handler(http,&u)!=ESP_OK) {terminal_stop(); return;}
    }
}
