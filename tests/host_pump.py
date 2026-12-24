"""Model target UART/socket calls; compile the relay's actual C pump on a host C11 compiler."""
import pathlib, subprocess, sys, tempfile
p = pathlib.Path(sys.argv[1]).read_text()
def snippet(start, end):
    return p[p.index(start):p.index(end,p.index(start))]
types = snippet("typedef struct {\n    uint8_t bytes[CHUNK];","static void disconnect_peer")
pump = snippet("static bool pump(int64_t now)", "static void relay_worker")
retry = snippet("static bool retryable(void)", "static int listen_on")
macros = "\n".join(l for l in p.splitlines() if l.startswith(("#define CHUNK ", "#define STALL_US ", "#define FIN_QUIET_US ")))
mock = r"""
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <errno.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define U 1
#define N (512*19+37)
static unsigned char innet[N], inuart[N], outnet[N], outuart[N];
static size_t nr,ur,nw,uw;
static int ticks, fin, unavail,navail,harderror,wire_busy;
#define ESP_OK 0
static int uart_wait_tx_done(int port,int wait){assert(port==1 && wait==0);return wire_busy?1:ESP_OK;}
static size_t min_(size_t a, size_t b){return a<b?a:b;}
static int recv(int fd, void *b,size_t n,int flags){
    (void)flags; assert(fd==7);
    if (nr==N) {if (fin) return 0; errno=EWOULDBLOCK;return -1;}
    if (!(ticks % 7)) {errno=EINTR;return -1;}
    n=min_(min_(n,N-nr),149);memcpy(b,innet+nr,n);nr+=n;return (int)n;
}
static int send(int fd, const void *b,size_t n,int flags){
    (void)flags; assert(fd==7);
    if (harderror){errno=ECONNRESET;return -1;}
    if (navail || !(ticks % 5)) {errno=EAGAIN;return -1;}
    n=min_(n,(size_t)(ticks%13+1));assert(nw+n<=N);memcpy(outnet+nw,b,n);nw+=n;return (int)n;
}
static int uart_tx_chars(int port,const char *b,size_t n){
    assert(port==1);if(unavail || !(ticks%4))return 0;
    n=min_(n,(size_t)(ticks%19+1));assert(uw+n<=N);memcpy(outuart+uw,b,n);uw+=n;return (int)n;
}
static int uart_read_bytes(int port,void *b,size_t n,int timeout){
    assert(port==1 && timeout==0);if (!(ticks%6))return 0;
    n=min_(min_(n,N-ur),77);memcpy(b,inuart+ur,n);ur+=n;return (int)n;
}
"""
test = r"""
static void reset(void){
    nr=ur=nw=uw=0;ticks=1;fin=unavail=navail=harderror=wire_busy=0;
    ses=(session_t){.fd=7};
    for(size_t i=0;i<N;i++){innet[i]=(unsigned char)(i*67+11);inuart[i]=(unsigned char)(i*113+31);}
}
int main(void){
    reset();
    for(; ticks<20000 && (nw<N||uw<N);ticks++){
        assert(pump((int64_t)ticks*1000));
    }
    assert(nw==N && uw==N);
    assert(!memcmp(outnet,inuart,N));
    assert(!memcmp(outuart,innet,N));
    puts("PASS full duplex: 9765 bytes each way, NUL/FF, short writes and EAGAIN/EINTR");
    fin=1;
    int64_t t=(int64_t)++ticks*1000;
    assert(pump(t));assert(ses.fin);
    assert(pump(t+FIN_QUIET_US-1));
    assert(!pump(t+FIN_QUIET_US));
    puts("PASS network write-half-close: response grace and orderly release");
    reset(); nr=ur=N; fin=1; wire_busy=1; t=1;
    assert(pump(t));assert(ses.fin);assert(pump(t+5000000));
    wire_busy=0;assert(pump(t+5000001));assert(pump(t+5000000+FIN_QUIET_US-1));
    assert(!pump(t+5000000+FIN_QUIET_US));
    puts("PASS slow physical UART drain after FIN: finish sending before reply grace expires");
    reset(); nr=ur=N; fin=1; wire_busy=1;
    assert(pump(100));assert(pump(STALL_US+100));assert(!pump(STALL_US+101));
    puts("PASS forever-busy hardware FIFO on FIN: releases after deadline");
    reset();unavail=1;assert(pump(100));++ticks;assert(!pump(STALL_US+101));
    puts("PASS stuck UART transmission: closes after deadline");
    reset();navail=1;assert(pump(100));++ticks;assert(!pump(STALL_US+101));
    puts("PASS stuck socket writer: closes after deadline");
    reset();harderror=1;assert(!pump(100));
    puts("PASS hard socket error: aborts session");
    return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    src=pathlib.Path(d)/"pump_test.c";exe=src.with_suffix("")
    src.write_text(mock+"\n"+macros+"\n"+types+"\n"+retry+"\n"+pump+"\n"+test)
    subprocess.run(["cc","-Wall","-Wextra","-Werror","-O1","-fsanitize=undefined","-std=c11",str(src),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
