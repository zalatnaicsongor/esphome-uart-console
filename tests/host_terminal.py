"""Run the real HTTP session handler over a real test_local TCP stream with a mock IDF HTTP request."""
import pathlib, subprocess, sys, tempfile
p=pathlib.Path(sys.argv[1] if len(sys.argv)>1 else ".").resolve()
actual=(p/"components/uart_web_terminal/terminal.c").read_text()
body=actual[actual.index("static int stream ="):actual.index("void terminal_stop(")]
pre=r'''
#define _DEFAULT_SOURCE
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ESP_OK 0
#define ESP_FAIL -1
#define HTTP_GET 0
#define HTTP_POST 1
#define CONSOLE_TCP_PORT 3333
#define CONSOLE_BAUD_RATE 115200
static atomic_bool bridge_busy;
typedef int esp_err_t, httpd_handle_t;
typedef struct {int method;const char *uri,*host,*origin,*custom,*key;size_t content_len,off;unsigned char data[2048];}httpd_req_t;
static uint32_t test_local,test_peer,mask;
static struct sockaddr_in listener;
static char code[40], reply[4096];static size_t reply_len;
static int64_t now;
static const char *terminal_js="js", *terminal_html="html";
static uint32_t station_ip(uint32_t *m){*m=mask;return test_local;}
static int64_t esp_timer_get_time(void){return now;}
static void esp_fill_random(void *p,size_t n){memset(p,0xb5,n);}
static int httpd_req_to_sockfd(httpd_req_t *r){(void)r;return 12;}
static int httpd_req_get_hdr_value_str(httpd_req_t *r,const char*k,char*out,size_t n){
 const char *v=!strcmp(k,"Host")?r->host:!strcmp(k,"Origin")?r->origin:!strcmp(k,"X-UART-Console")?r->custom:r->key;
 if(!v||strlen(v)>=n)return ESP_FAIL;
 strcpy(out,v);return ESP_OK;
}
static void httpd_resp_set_hdr(httpd_req_t*r,const char*k,const char*v){(void)r;(void)k;(void)v;}
static void httpd_resp_set_status(httpd_req_t*r,const char*s){(void)r;snprintf(code,sizeof(code),"%s",s);}
static void httpd_resp_set_type(httpd_req_t*r,const char*s){(void)r;(void)s;}
static int httpd_resp_send(httpd_req_t*r,const char*s,int n){(void)r;assert(n>=0 && (size_t)n<sizeof(reply));if(n)memcpy(reply,s,n);reply[n]=0;reply_len=n;return 0;}
static int httpd_resp_sendstr(httpd_req_t*r,const char*s){return httpd_resp_send(r,s,(int)strlen(s));}
static int httpd_req_recv(httpd_req_t*r,char*out,size_t n){if(n>3)n=3;memcpy(out,r->data+r->off,n);r->off+=n;return n;}
static int names(struct sockaddr *a,socklen_t *n,uint32_t ip){struct sockaddr_in *v=(void*)a;*n=sizeof(*v);*v=(struct sockaddr_in){.sin_family=AF_INET,.sin_addr.s_addr=ip};return 0;}
#define getsockname(fd,a,len) ((void)(fd),names(a,len,test_local))
#define getpeername(fd,a,len) ((void)(fd),names(a,len,test_peer))
static int test_connect(int fd,struct sockaddr *a,socklen_t n){assert(n==sizeof(listener));assert(((struct sockaddr_in*)a)->sin_addr.s_addr==test_local);assert(ntohs(((struct sockaddr_in*)a)->sin_port)==3333);return connect(fd,(struct sockaddr*)&listener,sizeof(listener));}
#define connect test_connect
'''
post=r'''
#undef getsockname
#undef getpeername
#undef connect
int main(void){
 int l=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);assert(l>=0);
 listener=(struct sockaddr_in){.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
 assert(!bind(l,(struct sockaddr*)&listener,sizeof(listener)));assert(!listen(l,1));
 socklen_t sl=sizeof(listener);assert(!getsockname(l,(struct sockaddr*)&listener,&sl));
 test_local=inet_addr("192.168.3.2");test_peer=inet_addr("192.168.3.4");mask=inet_addr("255.255.255.0");
 httpd_req_t q={.method=HTTP_GET,.uri="/",.host="192.168.3.2"};
 assert(allow_peer(0,12)==ESP_OK);assert(handle(&q)==ESP_OK && !strcmp(reply,"html") && stream==-1);
 q.uri="/status";assert(handle(&q)==ESP_OK && strstr(reply,"115200"));
 q.method=HTTP_POST;q.uri="/open";q.origin="http://192.168.3.2";q.custom="1";
 q.host="unrelated.invalid";assert(handle(&q)==ESP_FAIL && stream==-1);q.host="192.168.3.2";
 q.origin="http://192.168.3.2:81";assert(handle(&q)==ESP_FAIL && stream==-1);q.origin="http://192.168.3.2";
 q.custom=NULL;assert(handle(&q)==ESP_FAIL && stream==-1);q.custom="1";
 test_peer=inet_addr("192.168.4.4");assert(allow_peer(0,12)==ESP_FAIL);test_peer=inet_addr("192.168.3.4");
 atomic_store(&bridge_busy,true);assert(handle(&q)==ESP_FAIL && strstr(code,"409"));atomic_store(&bridge_busy,false);
 assert(handle(&q)==ESP_OK && strlen(reply)==32);char key[33];strcpy(key,reply);q.key=key;
 int t=accept(l,NULL,NULL);assert(t>=0);assert(handle(&q)==ESP_FAIL && strstr(code,"409"));
 char b[16];assert(recv(t,b,1,MSG_DONTWAIT)<0 && errno==EAGAIN); // opening never writes to UART
 unsigned char wire[]={0,255,'<','x','>',27,3,13};q.uri="/tx";q.key="wrong";
 q.content_len=sizeof(wire);memcpy(q.data,wire,sizeof(wire));
 assert(handle(&q)==ESP_FAIL);q.key=key;
 test_peer=inet_addr("192.168.3.5");assert(handle(&q)==ESP_FAIL);test_peer=inet_addr("192.168.3.4");
 assert(handle(&q)==ESP_OK);assert(recv(t,b,sizeof(wire),MSG_WAITALL)==sizeof(wire) && !memcmp(b,wire,sizeof(wire)));
 assert(send(t,wire,sizeof(wire),0)==sizeof(wire));q.uri="/rx";q.content_len=0;
 // The HTTP endpoint polls with MSG_DONTWAIT; a successful send does not
 // imply that the loopback receiver already has all bytes (notably on Darwin).
 size_t received=0;
 while(received<sizeof(wire)){
   struct pollfd ready={.fd=stream,.events=POLLIN};assert(poll(&ready,1,3000)==1);
   assert(handle(&q)==ESP_OK && reply_len>0 && reply_len<=sizeof(wire)-received);
   assert(!memcmp(reply,wire+received,reply_len));received+=reply_len;
 }
 q.uri="/tx";q.content_len=2049;assert(handle(&q)==ESP_FAIL && strstr(code,"413"));q.content_len=0;
 now=16000000;expire(NULL);assert(stream==-1&&recv(t,b,1,0)==0);close(t);
 q.uri="/rx";assert(handle(&q)==ESP_FAIL && strstr(code,"403"));
 q.uri="/open";assert(handle(&q)==ESP_OK);t=accept(l,NULL,NULL);q.uri="/close";assert(handle(&q)==ESP_OK && stream==-1);
 close(t);close(l);puts("PASS: terminal ownership, Host/Origin checks, private subnet, no initial TX, bounded binary round-trip, timeout, release");
}
'''
with tempfile.TemporaryDirectory() as d:
    code=pathlib.Path(d)/"terminal_test.c";exe=code.with_suffix("")
    code.write_text(pre+body+post)
    subprocess.run(["cc","-Wall","-Wextra","-Werror","-std=c11","-fsanitize=undefined",str(code),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
