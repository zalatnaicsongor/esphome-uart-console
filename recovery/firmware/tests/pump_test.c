#include "pump.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
enum { N=131072 };
static unsigned char u[N],h[N],so[N],to[N];
static size_t ul,hl,ui,hi,sout,tout,iter;
static size_t min(size_t a,size_t b){return a<b?a:b;}
static size_t hr(uint8_t*b,size_t n){n=min(n,hl-hi); memcpy(b,h+hi,n); hi+=n;return n;}
static size_t ur(uint8_t*b,size_t n){n=min(n,min(ul-ui,13+iter%91)); memcpy(b,u+ui,n);ui+=n;return n;}
static size_t tw(uint8_t*b,size_t n){n=min(n,iter%9);assert(tout+n<=N);memcpy(to+tout,b,n);tout+=n;return n;}
static size_t sw(uint8_t*b,size_t n){n=min(n,iter%24);assert(sout+n<=N);memcpy(so+sout,b,n);sout+=n;return n;}
static const struct io_ops io={hr,tw,ur,sw};
static void run(struct pump*p,size_t count){while(count--){++iter;pump_step(p,&io);assert(p->captured==p->evicted+p->submitted+p->used);}}
int main(void){
 static uint8_t history[N];
 struct pump p;
 for(size_t i=0;i<N;i++){u[i]=(uint8_t)(i*41+0x1b); h[i]=(uint8_t)(i*17-91);}
 pump_init(&p,history,N);ul=hl=N;
 run(&p,4101); assert(!hi && !tout && !sout && p.used==N);
 pump_session(&p,true);run(&p,N);
 assert(!p.evicted && sout==N && tout==N && !memcmp(so,u,N) && !memcmp(to,h,N));
 puts("PASS 128KiB each way, all octets; closed DTR buffers target, no host-to-UART; partial and zero writes");
 /* Very small ring forces both per-read oversize and wrap. */
 ul=hl=ui=hi=sout=tout=iter=0; pump_init(&p,history,71); ul=4096;
 run(&p,999);assert(p.evicted==4025 && p.used==71);pump_session(&p,true);run(&p,200);
 assert(sout==71 && !memcmp(so,u+4025,71));
 puts("PASS wrapping/oversized chunks/overflow preserve newest bytes; exact eviction count");
 ul=hl=ui=hi=sout=tout=iter=0; pump_init(&p,history,101); hl=64; ul=48;
 pump_session(&p,true);run(&p,1);size_t delivered=tout;assert(delivered==1 && p.end-p.pos==63);
 pump_session(&p,false);hl=hi; /* simulates callback discarding stale USB input FIFO */
 ul=63;run(&p,64);assert(tout==delivered);pump_session(&p,true);run(&p,64);
 assert(tout==delivered);assert(sout==63&&!memcmp(so,u,63));
 puts("PASS disconnect purges pending commands; target history survives session boundaries in order");
}
