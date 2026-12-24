"""Compile the actual auto-baud estimator and scanner with mocked UART/time/socket APIs.
Run: python tests/host_auto.py .
No physical hardware is emulated; checks application-level state transitions.
"""
import pathlib, subprocess, sys, tempfile
project = pathlib.Path(sys.argv[1] if len(sys.argv)>1 else ".").resolve()
src = (project / "components" / "uart_console" / "relay.c").read_text()
def snippet(start, end):
    return src[src.index(start):src.index(end,src.index(start))]
state = snippet("static bool scanning;", "static void disconnect_peer")
disconnect = snippet("static void disconnect_peer", "static void drain_events")
scanner = snippet("#ifdef CONFIG_RELAY_AUTOBAUD\nstatic void scan_start", "// One tick, both directions.")
retry = snippet("static bool retryable(void)", "static int listen_on")
macros = "\n".join(l for l in src.splitlines() if l.startswith(("#define CHUNK ", "#define FIN_QUIET_US ")))
pre = r'''
#include <inttypes.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <assert.h>
#include "autobaud_math.h"
#define CONFIG_RELAY_AUTOBAUD 1
#define CONFIG_RELAY_BAUD 115200u
#define U 1
#define ESP_OK 0
#define ESP_LOG_ERROR 3
#define ESP_ERROR_CHECK(x) assert((x)==ESP_OK)
#define ESP_LOGI(tag,...) ((void)0)
#define MSG_PEEK 2
typedef int esp_log_level_t;
typedef struct { uint32_t low_period,high_period,pos_period,neg_period,edge_cnt,clk_freq_hz; } uart_bitrate_res_t;
static uart_bitrate_res_t measurement;
static bool detector=false, haserr=false, failstop=false;
static uint32_t wirebaud=115200;
static int wire_count,tcpstate,txcalls,flushes;
static unsigned char wire[1024];
static void report_rate(uint32_t rate,bool searching){(void)rate;(void)searching;}
static int uart_events;
static esp_log_level_t esp_log_level_get(const char*t){(void)t;return 0;}
static void esp_log_level_set(const char*t,esp_log_level_t a){(void)t;(void)a;}
static int uart_detect_bitrate_start(int u,void*p){assert(u==1&&p==NULL&&!detector);detector=true;return ESP_OK;}
static int uart_detect_bitrate_stop(int u,bool deinit,uart_bitrate_res_t *r) {assert(u==1&&!deinit&&detector);detector=false;*r=measurement;return failstop?1:ESP_OK;}
static int uart_set_baudrate(int u,uint32_t rate){assert(u==1);wirebaud=rate;return ESP_OK;}
static int uart_flush_input(int u){assert(u==1);wire_count=0;flushes++;return ESP_OK;}
static int xQueueReset(int q){(void)q;haserr=false;return ESP_OK;}
static int uart_read_bytes(int u,void *b,size_t n,int wait){assert(u==1&&wait==0);if(n>(size_t)wire_count)n=wire_count;memcpy(b,wire,n);memmove(wire,wire+n,wire_count-n);wire_count-=n;return n;}
static int close(int fd){assert(fd==7);return ESP_OK;}
static int recv(int fd,void *b,size_t n,int flags){assert(fd==7&&n==1&&flags==MSG_PEEK);if(tcpstate>0){*(char*)b='x';return 1;}if(tcpstate==0){errno=EAGAIN;return -1;}if(tcpstate==-1)return 0;errno=ECONNRESET;return -1;}
'''
post_state = r'''
static void drain_events(void){scan.sample.bad|=haserr;haserr=false;}
'''
test = r'''
static uart_bitrate_res_t synth(uint32_t rate,uint32_t clk){
    uint32_t pulse=(clk+rate/2)/rate, two=(2*clk+rate/2)/rate;
    if(pulse>=4095)pulse=4095;
    if(two>=4095)two=4095;
    return (uart_bitrate_res_t){pulse,pulse,two,two,20,clk};
}
static uint32_t hint(uart_bitrate_res_t r){return auto_hint((edge_measure_t){r.clk_freq_hz,r.low_period,r.high_period,r.pos_period,r.neg_period,r.edge_cnt});}
static void reset(void){
    memset(&scan,0,sizeof(scan));scanning=false;detector=false;haserr=false;failstop=false;
    ses=(session_t){.fd=7};wirebaud=CONFIG_RELAY_BAUD;tcpstate=0;wire_count=flushes=0;
    measurement=(uart_bitrate_res_t){0};
    scan_start(0);
}
static void rx(const char *s){wire_count=strlen(s);memcpy(wire,s,wire_count);}
int main(void){
    // Ideal repeated ASCII U waveform at the actual selected 40 MHz UART clock.
    int nvalid=0,nsat=0;
    for(size_t i=0;i<AUTO_RATE_COUNT;i++){
        uint32_t rate=auto_rates[i];uart_bitrate_res_t r=synth(rate,40000000);
        uint32_t h=hint(r);
        if(r.low_period>=4095){assert(!h);nsat++;}
        else {
            if(h!=rate)fprintf(stderr,"ideal hint: input baud=%u decoded=%u\n",rate,h);
            assert(h==rate);nvalid++;
        }
    }
    printf("PASS %d ideal distinguishable rates; %d saturated rates rejected\n",nvalid,nsat);
    uart_bitrate_res_t r=synth(115200,40000000);r.edge_cnt=2;assert(!hint(r));
    r=synth(115200,40000000);r.low_period*=2;assert(!hint(r));
    r=synth(115200,40000000);r.pos_period*=2;assert(!hint(r));
    assert(!hint((uart_bitrate_res_t){0}));
    ascii_sample_t s={0};ascii_observe(&s,'U');ascii_observe(&s,'U');
    assert(auto_confident(s,115200,115200));assert(!auto_confident(s,57600,115200));
    assert(!auto_confident(s,115200,0));ascii_observe(&s,0);assert(!auto_confident(s,115200,115200));
    puts("PASS estimator noise/conflict rejection");
    reset();assert(scanning && detector);assert(scan_tick(SCAN_US));assert(scanning&&wirebaud==CONFIG_RELAY_BAUD);assert(scan_tick(2*SCAN_US));assert(wirebaud==CONFIG_RELAY_BAUD);
    puts("PASS idle windows retain 115200 fallback");
    reset();measurement=synth(57600,40000000);rx("garbage");haserr=true;
    assert(scan_tick(SCAN_US));assert(scanning&&wirebaud==57600&&ses.to_net.end==0&&scan.saved_n==0);
    rx("UU");measurement=synth(57600,40000000);
    assert(scan_tick(2*SCAN_US));assert(!scanning&&!detector&&wirebaud==57600);
    assert(ses.to_net.end==2&&!memcmp(ses.to_net.bytes,"UU",2));
    puts("PASS candidate change, errored bytes not replayed, confirmation prefix retained");
    reset();measurement=synth(115200,40000000);rx("ASCII boot message with enough distinct text");
    assert(scan_tick(10));assert(!scanning&&ses.to_net.end==strlen("ASCII boot message with enough distinct text"));
    puts("PASS early confidence of clean long ASCII");
    reset();measurement=synth(115200,40000000);rx("old");assert(scan_tick(10));
    assert(scanning&&scan.saved_n==3);disconnect_peer();assert(scan.saved_n==0&&ses.fd<0);
    ses=(session_t){.fd=7};rx("UU");assert(scan_tick(SCAN_US));
    assert(!scanning&&ses.to_net.end==2&&!memcmp(ses.to_net.bytes,"UU",2));
    puts("PASS disconnected client prefix is never replayed into next session");
    reset();measurement=synth(115200,40000000);failstop=true;rx("UU");
    assert(scan_tick(SCAN_US));assert(scanning&&detector&&ses.to_net.end==0);
    puts("PASS detector API failure is not evidence to confirm sparse text");
    reset();measurement=synth(57600,40000000);assert(scan_tick(SCAN_US));assert(wirebaud==57600);
    tcpstate=1;assert(scan_tick(SCAN_US+1));assert(!scanning&&!detector&&wirebaud==CONFIG_RELAY_BAUD&&ses.to_net.end==0);
    puts("PASS first network write peeks and locks fallback without consuming payload");
    reset();rx("UU");measurement=synth(115200,40000000);haserr=true;
    assert(scan_tick(SCAN_US));assert(scanning&&ses.to_net.end==0);
    puts("PASS frame/parity failure prevents lock");
    reset();tcpstate=-1;assert(scan_tick(1));assert(ses.fin);
    assert(!scan_tick(1+FIN_QUIET_US));
    puts("PASS half-close timeout while scanning");
    reset();tcpstate=-2;assert(!scan_tick(1));assert(scanning);
    puts("PASS socket failure releases scanning session");
}
'''
with tempfile.TemporaryDirectory() as d:
    code=pathlib.Path(d)/"auto_test.c";exe=code.with_suffix("")
    code.write_text(pre+"\n"+macros+"\n"+state+"\n"+disconnect+"\n"+post_state+"\n"+retry+"\n"+scanner+"\n"+test)
    subprocess.run(["cc","-Wall","-Wextra","-Werror","-Wno-unused-variable","-std=c11","-fsanitize=undefined","-I",str(project/"components"/"uart_console"),str(code),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
