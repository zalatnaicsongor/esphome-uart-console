#include "pump.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { N=262144, CAP=1792*1024 };
static uint8_t u[N], h[N], so[N], to[N];
static _Alignas(max_align_t) uint8_t memory[CAP];
static size_t ul, hl, ui, hi, sout, tout, iter;
static uint64_t clock_ms;
static bool stalled, full_speed;
static uint32_t rand_state=1;
static uint32_t rnd(void) {
    rand_state ^= rand_state << 13;
    rand_state ^= rand_state >> 17;
    rand_state ^= rand_state << 5;
    return rand_state;
}
static size_t min(size_t a,size_t b){return a<b?a:b;}
static size_t hr(uint8_t*b,size_t n){n=min(n,hl-hi);memcpy(b,h+hi,n);hi+=n;return n;}
static size_t ur(uint8_t*b,size_t n){n=min(n,min(ul-ui,full_speed?256:13+iter%91));memcpy(b,u+ui,n);ui+=n;return n;}
static size_t tw(uint8_t*b,size_t n){n=min(n,full_speed?n:iter%9);assert(tout+n<=N);memcpy(to+tout,b,n);tout+=n;return n;}
static size_t sw(uint8_t*b,size_t n){n=stalled?0:min(n,full_speed?n:iter%24);assert(sout+n<=N);memcpy(so+sout,b,n);sout+=n;return n;}
static const struct io_ops io={hr,tw,ur,sw};
static void invariant(const struct pump*p) {
    assert(p->captured==p->evicted+p->submitted+p->queued);
    assert(p->stored<=p->arena_cap && p->count<=p->index_cap);
    assert(p->pending_pos<=p->pending_end && p->pending_end<=LZSS_BLOCK);
    size_t queued=p->pending_end-p->pending_pos, stored=0;
    for(size_t i=0;i<p->count;i++){
        const struct block*b=pump_block(p,p->first_seq+i);
        assert(b && b->sent<b->logical && b->stored<=b->logical);
        assert(b->first_ms<=b->last_ms);
        queued+=b->logical-b->sent;stored+=b->stored;
    }
    assert(queued==p->queued && stored==p->stored);
}
static void tick(struct pump*p) {
    ++iter;pump_step(p,&io,clock_ms);++clock_ms;invariant(p);
}
static void intake(struct pump*p,size_t n) {
    ul=n;
    while(ui<ul) tick(p);
}
static void drain(struct pump*p) {
    for(unsigned i=0;(p->queued||hi<hl||p->pos!=p->end)&&i<N*2;i++)tick(p);
    assert(!p->queued && hi==hl && p->pos==p->end);
}
static void reset(struct pump*p,size_t cap) {
    ul=hl=ui=hi=sout=tout=iter=clock_ms=0;
    stalled=false;full_speed=true;
    assert(pump_init(p,memory,cap));
}
static void random_bytes(uint8_t*p,size_t n){for(size_t i=0;i<n;i++)p[i]=(uint8_t)rnd();}
static void codec(void) {
    uint8_t in[LZSS_BLOCK],packed[LZSS_BLOCK+2],decoded[LZSS_BLOCK+2];
    uint16_t hash[LZSS_HASH];
    size_t nc=0,nr=0;
    for(size_t n=1;n<=LZSS_BLOCK;n++) for(unsigned mode=0;mode<4;mode++){
        for(size_t i=0;i<n;i++) in[i]=mode==0?(uint8_t)rnd():mode==1?(uint8_t)(i%11):mode==2?0:(uint8_t)(i*i+(i>>7));
        memset(packed,0xa5,sizeof packed);memset(decoded,0x5a,sizeof decoded);
        size_t m=lzss_encode(in,n,packed+1,n,hash);
        assert(packed[0]==0xa5 && packed[n+1]==0xa5);
        if(m){
            ++nc;assert(m<n);
            assert(lzss_decode(packed+1,m,decoded+1,n));
            assert(!memcmp(in,decoded+1,n));
            assert(decoded[0]==0x5a && decoded[n+1]==0x5a);
        }else ++nr;
        size_t limit=n/4;
        memset(packed,0xa5,sizeof packed);
        m=lzss_encode(in,n,packed+1,limit,hash);
        assert(!m||m<=limit);assert(packed[0]==0xa5&&packed[limit+1]==0xa5);
        if(m){assert(lzss_decode(packed+1,m,decoded+1,n));assert(!memcmp(in,decoded+1,n));}
    }
    assert(nc>0 && nr>0);
    uint8_t invalid[]={1,0,0}; /* match before any literal */
    assert(!lzss_decode(invalid,sizeof invalid,decoded+1,16));
    uint8_t truncated[]={1,0};assert(!lzss_decode(truncated,sizeof truncated,decoded+1,16));
    uint8_t too_long[]={2,'a',15,0};assert(!lzss_decode(too_long,sizeof too_long,decoded+1,8));
    random_bytes(in,LZSS_BLOCK);assert(lzss_encode(in,LZSS_BLOCK,packed,LZSS_BLOCK,hash)==0);
    for(unsigned k=0;k<20000;k++){
        size_t out=1+rnd()%LZSS_BLOCK, n=rnd()%out;
        random_bytes(packed+1,n); memset(decoded,0x5a,sizeof decoded);
        (void)lzss_decode(packed+1,n,decoded+1,out);
        assert(decoded[0]==0x5a&&decoded[out+1]==0x5a);
    }
    printf("PASS codec: %zu compressed, %zu raw-fallback cases over all lengths; bounded output and 20,000 malformed/random decode cases\n",nc,nr);
}
static void bridge(void) {
    struct pump p;
    reset(&p,CAP);for(size_t i=0;i<N;i++){u[i]=(uint8_t)(i*41+0x1b);h[i]=(uint8_t)(i*17-91);}
    full_speed=false;hl=N;intake(&p,N);
    assert(!hi&&!tout&&!sout&&p.queued==N);
    pump_session(&p,true);drain(&p);
    assert(!p.evicted&&sout==N&&tout==N&&!memcmp(so,u,N)&&!memcmp(to,h,N));
    puts("PASS 256 KiB both directions, all octets, closed DTR and partial/zero writes");
    reset(&p,32768);memset(u,'A',N);intake(&p,100000);
    assert(!p.evicted&&p.queued==100000&&p.stored<p.queued/5);
    size_t encoded=p.stored+p.pending_end;
    pump_session(&p,true);stalled=true;for(int i=0;i<100;i++)tick(&p);
    assert(!sout&&p.queued==100000);
    stalled=false;drain(&p);assert(sout==100000&&!memcmp(so,u,sout));
    printf("PASS compressed 100000 identical bytes inside 32 KiB fallback; stored %zu bytes\n",encoded);
    reset(&p,32768);random_bytes(u,N);intake(&p,N);
    assert(p.evicted&&p.first_seq>1);
    size_t retained=p.queued, lost=p.evicted;assert(retained+lost==N);
    pump_session(&p,true);drain(&p);
    assert(sout==retained&&!memcmp(so,u+lost,sout));
    printf("PASS incompressible raw fallback, arena wrap, exact eviction count: %zu lost, %zu retained\n",lost,retained);
    reset(&p,32768);random_bytes(u,N);intake(&p,8192);
    pump_session(&p,true);for(int i=0;i<5;i++)tick(&p);
    size_t prefix=sout;assert(prefix==315&&!memcmp(so,u,prefix));
    stalled=true;intake(&p,N);lost=p.evicted;retained=p.queued;
    assert(prefix+lost+retained==N&&lost>0);
    stalled=false;drain(&p);assert(sout==prefix+retained&&!memcmp(so+prefix,u+prefix+lost,retained));
    puts("PASS partial decoded-head eviction and subsequent FIFO suffix");
}
static void timing(void) {
    struct pump p;reset(&p,32768);u[0]=1;u[1]=2;u[2]=3;
    ul=1;tick(&p);clock_ms=4999;ul=2;tick(&p);assert(!p.count);
    clock_ms=5000;ul=3;tick(&p);
    const struct block*b=pump_block(&p,p.first_seq);
    assert(b&&b->first_ms==0&&b->last_ms==4999&&b->logical==2);
    assert(p.pending_first==5000&&pump_oldest_ms(&p)==0&&pump_newest_ms(&p)==5000);
    pump_session(&p,true);drain(&p);assert(sout==3&&!memcmp(so,u,3));
    reset(&p,32768);
    for(size_t i=0;i<100;i++){u[i]=(uint8_t)i;clock_ms=i*(uint64_t)BLOCK_AGE_MS;ul=i+1;tick(&p);}
    assert(p.count==p.index_cap&&p.evicted==99-p.index_cap);
    assert(pump_oldest_ms(&p)==p.evicted*BLOCK_AGE_MS);
    pump_session(&p,true);
    { size_t lost=p.evicted;drain(&p);assert(sout==100-lost&&!memcmp(so,u+lost,sout)); }
    reset(&p,32768);u[0]=0x1b;ul=1;pump_session(&p,true);tick(&p);
    assert(sout==1&&so[0]==0x1b&&!p.count&&!p.queued);
    puts("PASS monotonic 5s chunk rotation, metadata cap, timestamp boundaries and single-byte immediate live output");
}
static void reconnect(void) {
    struct pump p;reset(&p,32768);full_speed=false;hl=64;ul=48;
    pump_session(&p,true);tick(&p);size_t delivered=tout;assert(delivered==1&&p.end-p.pos==63);
    pump_session(&p,false);hl=hi;intake(&p,63);
    assert(tout==delivered);pump_session(&p,true);drain(&p);
    assert(tout==delivered&&sout==63&&!memcmp(so,u,63));
    puts("PASS disconnect purges stale operator writes, retains queued target bytes");
    reset(&p,32768);memset(u,'B',LZSS_BLOCK);intake(&p,LZSS_BLOCK);
    const struct block*b=pump_block(&p,p.first_seq);assert(b&&b->stored<b->logical);
    p.arena[b->start]=1; /* impossible first token back-reference */
    pump_session(&p,true);tick(&p);
    assert(p.decode_errors==1&&p.evicted==LZSS_BLOCK&&!sout&&!p.queued);
    puts("PASS corrupt compressed block detected and counted instead of emitting invalid bytes");
}
static void storage_alignment(void) {
    struct pump p;
    assert(!pump_init(&p, NULL, CAP));
    for (size_t i = 1; i < _Alignof(struct block); ++i)
        assert(!pump_init(&p, memory + i, CAP - i));
    assert(pump_init(&p, memory, CAP));
    assert(pump_init(&p, memory, 32768));
    puts("PASS aligned arena and fallback; reject misaligned or null storage");
}
int main(void){storage_alignment();codec();bridge();timing();reconnect();}
