"""Integration: actual relay pump, POSIX TCP, simulated UART FIFO, and shipped loopback CLI."""
import importlib.util
import pathlib, subprocess, sys, tempfile, socket, struct
from time import sleep
proj=pathlib.Path(sys.argv[1]).resolve(); src=(proj/"components"/"uart_console"/"relay.c").read_text()
def snippet(start, end):
    return src[src.index(start):src.index(end,src.index(start))]
types=snippet("typedef struct {\n    uint8_t bytes[CHUNK];","static void disconnect_peer")
pump=snippet("static bool pump(int64_t now)", "static void relay_worker")
retry=snippet("static bool retryable(void)", "static int listen_on")
macros="\n".join(l for l in src.splitlines() if l.startswith(("#define CHUNK ", "#define STALL_US ", "#define FIN_QUIET_US ")))
pre=r"""
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <assert.h>
#define U 1
static unsigned char fifo[128];
static size_t used=0;
#define ESP_OK 0
static int uart_wait_tx_done(int port,int wait){assert(port==1 && wait==0);return used!=0;}
static int uart_tx_chars(int port,const char *b,size_t n){assert(port==1);if(n>128-used)n=128-used;if(n>81)n=81;memcpy(fifo+used,b,n);used+=n;return n;}
static int uart_read_bytes(int port,void*b,size_t n,int t){assert(port==1&&t==0);if (n>used)n=used;if(n>37)n=37;memcpy(b,fifo,n);memmove(fifo,fifo+n,used-n);used-=n;return n;}
static int64_t micros(void){struct timespec t;assert(clock_gettime(CLOCK_MONOTONIC,&t)==0);return (int64_t)t.tv_sec*1000000+t.tv_nsec/1000;}
"""
main=r"""
int main(void){
    int srv=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);assert(srv>=0);
    struct sockaddr_in a={.sin_family=AF_INET,.sin_port=0,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    assert(bind(srv,(void*)&a,sizeof(a))==0);
    assert(listen(srv,1)==0);
    socklen_t len=sizeof(a);assert(getsockname(srv,(void*)&a,&len)==0);
    printf("%u\n",ntohs(a.sin_port));fflush(stdout);
    for(int i=0;i<2;++i){
        int fd=accept(srv,NULL,NULL);assert(fd>=0);
        assert(fcntl(fd,F_SETFL,O_NONBLOCK)==0);
        ses=(session_t){.fd=fd,.last=micros()};used=0;
        while(pump(micros()))usleep(150);
        close(fd);
    }
    close(srv);
}
"""
with tempfile.TemporaryDirectory() as d:
    code=pathlib.Path(d)/"server.c"; exe=code.with_suffix("")
    code.write_text(pre+"\n"+macros+"\n"+types+"\n"+retry+"\n"+pump+"\n"+main)
    subprocess.run(["cc","-Wall","-Wextra","-Werror","-fsanitize=undefined","-std=c11",str(code),"-o",str(exe)],check=True)
    with subprocess.Popen([str(exe)],stdout=subprocess.PIPE,text=True) as server:
        try:
            port=int(server.stdout.readline())
            subprocess.run([sys.executable,str(proj/"tools"/"loopback.py"),"127.0.0.1","--port",str(port),"--size","131072","--timeout","15"],check=True,timeout=22)
            with socket.create_connection(("127.0.0.1",port),timeout=10) as client:
                test=bytes(range(256))*65
                client.sendall(test);client.shutdown(socket.SHUT_WR)
                got=b""
                while chunk:=client.recv(1024): got+=chunk
                assert got==test, (len(got),len(test))
            print("PASS second real TCP session, 16,640 bytes echoed after write-half-close")
            assert server.wait(timeout=4)==0
        finally:
            if server.poll() is None: server.kill()
