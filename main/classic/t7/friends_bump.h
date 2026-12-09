/* TamaNest 2026-12-08: Rurounik's Friends Bump (R3k FriendsBump22), copied with one change: times are in game
 * microseconds (TamaNest passes classic_game.c's s_us) instead of his 4 MHz cycle count - 20 s for a whole exchange,
 * 1 ms between bytes, as in his version. A tap on the screen in the game's own Bump screen (BFF / SPECIAL) makes a
 * pretend friend or Special kiosk answer; the game picks and saves its reward itself.
 *
 * Friends E9B7AB38: byte-level virtual RF transport, CPU-owner only.
 * Included by t7_memory.c after the native I/O definitions. No save writes.
 * ROM: bank 0 A759 parser, A5EA/A6A0 byte-completion handlers.
 * Synthetic partner; not a physical RF driver or an official kiosk catalogue. */
#ifndef TN_FRIENDS_BUMP22_H
#define TN_FRIENDS_BUMP22_H
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
static struct {
    uint64_t now,deadline,next;
    uint8_t mode,packet,at,len,id0,id1,jewel,bytes[19];
    bool paused;
} tn_fb;
static unsigned tn_friends_bump_mode(void){
    if(!g_t7_static_off || g_wram[0x22]!=8 || !(g_wram[0x12f]&0x20))return 0;
    unsigned m=g_wram[0x24];return m==0x11||m==0x12||m==0x15?m:0;
}
void tn_friends_bump_reset(void){memset(&tn_fb,0,sizeof tn_fb);}
unsigned tn_friends_bump_wait(void){return tn_fb.paused||tn_fb.mode?0:tn_friends_bump_mode();}
unsigned tn_friends_bump_active(void){return tn_fb.mode;}
static unsigned tn_fb_owned(unsigned id){return g_wram[id<30?0x340+id:0x360+id-30];}
static uint8_t tn_fb_reward(unsigned mode,uint32_t seed){
    /* BFF ordinary reward pool, ROM bank 0 at 928D. SPECIAL uses a
     * synthetic rotating selection, preferring missing jewels outside that pool. */
    static const uint8_t regular[]={1,5,6,8,10,11,13,14,15,16,18,20,21,24,25,29,30,31,34,37,38,40,41,44,45,46,49,50,52,53,58,59};
    if(mode==0x12){unsigned k=seed%sizeof regular;for(unsigned i=0;i<sizeof regular;i++){unsigned id=regular[(k+i)%sizeof regular];if(!tn_fb_owned(id))return (uint8_t)id;}return regular[k];}
    unsigned k=seed%60;
    for(unsigned pass=0;pass<2;pass++)for(unsigned i=0;i<60;i++){
        unsigned id=(k+i)%60;bool common=false;
        for(unsigned j=0;j<sizeof regular;j++)if(regular[j]==id){common=true;break;}
        if((pass||!common)&&!tn_fb_owned(id))return (uint8_t)id;
    }
    return (uint8_t)k;
}
/* One explicit tap, only in the actual native link screen. Return 1=start,
 * 2=left native mode (not proof of award), 3=cancel/timeout. */
unsigned tn_friends_bump_tick(uint64_t cyc,unsigned tap,bool paused,uint32_t seed){
    tn_fb.now=cyc;tn_fb.paused=paused;unsigned mode=tn_friends_bump_mode();
    if(tn_fb.mode){
        if(paused||cyc>=tn_fb.deadline||mode!=tn_fb.mode){unsigned result=(!paused&&mode!=tn_fb.mode&&tn_fb.packet==2)?2:3;tn_fb.mode=0;tn_fb.at=tn_fb.len=tn_fb.packet=0;return result;}
        return 0;
    }
    if(paused||!mode||tap!=mode)return 0;
    tn_fb.mode=(uint8_t)mode;tn_fb.packet=tn_fb.at=tn_fb.len=0;tn_fb.deadline=cyc+20000000ULL;tn_fb.next=cyc;
    tn_fb.id0=0x2d;tn_fb.id1=mode==0x15?0x16:0x15;
    if((g_wram[0x300]&63)==tn_fb.id0&&(g_wram[0x301]&63)==tn_fb.id1)tn_fb.id1^=1;
    tn_fb.jewel=tn_fb_reward(mode,seed);return 1;
}
static bool tn_fb_frame(void){
    if(tn_fb.packet>=2)return false;
    uint8_t *b=tn_fb.bytes;
    unsigned cmd=tn_fb.packet?(tn_fb.mode==0x15?0x30:tn_fb.mode==0x12?7:6):(tn_fb.mode==0x12?1:0);
    unsigned n=tn_fb.packet?(cmd==6?4:5):15;
    memset(b,0,sizeof tn_fb.bytes);b[0]=0xf0;b[1]=(uint8_t)cmd;b[2]=(uint8_t)n;
    b[3]=1;b[4]=(uint8_t)cmd;b[5]=tn_fb.id0;b[6]=tn_fb.id1;
    if(!tn_fb.packet){
        static const uint8_t friend_name[8]={19,0,12,0,5,17,13,3};
        static const uint8_t kiosk_name[8]={10,8,14,18,10,26,26,26};
        b[8]=g_wram[0x310]; /* valid character already used by the guest */
        memcpy(b+10,tn_fb.mode==0x15?kiosk_name:friend_name,8);
    }else if(n==5)b[7]=tn_fb.jewel;
    unsigned sum=0;for(unsigned i=1;i<n+3;i++)sum+=b[i];b[n+3]=(uint8_t)sum;
    tn_fb.at=0;tn_fb.len=(uint8_t)(n+4);return true;
}
/* Exact four STA $3004,#55 sites immediately before F92C. Called on the
 * CPU owner with live interpreter PC, not the stale saved CPU.pc. */
void tn_friends_bump_poll(uint16_t pc){
    unsigned mode=tn_friends_bump_mode();
    if(tn_fb.paused||!mode||g_rom_bank_id!=0||tn_fb.now<tn_fb.next)return;
    if((pc==0x83fe||pc==0x84cd)&&(g_wram[0x164]&1)&&g_wram[0x169]==1){
        /* A5EA: native TX byte completed. No fabricated high-level result. */
        g_wram[0xb1]&=(uint8_t)~0x20; t7_io_write(0x3071,g_wram[0xb1]);
        t7_io_write(0x3031,0);g_wram[0x169]=0x10;
        t7_io_write(0x303c,(uint8_t)(g_cpureg[0x3c]&~1u));t7_io_write(0x3074,0x20);
        tn_fb.next=tn_fb.now+1000;return;
    }
    if(tn_fb.mode!=mode||!(g_wram[0x164]&2)||g_wram[0x169]!=0)return;
    if(pc!=(mode==0x12?0x8524:0x8259))return;
    unsigned phase=g_wram[0x166];
    if(!tn_fb.len){if(phase!=1||!tn_fb_frame())return;}
    unsigned at=tn_fb.at,expected=at==0?1:at==1?2:at==2?4:at+1==tn_fb.len?16:8;
    if(phase!=expected)return;
    /* A6A0 RX completion, byte delivered to native parser (A759). */
    g_wram[0xb1]&=(uint8_t)~0x20;t7_io_write(0x3071,g_wram[0xb1]);
    t7_io_write(0x3031,(uint8_t)(g_cpureg[0x31]&~3u));t7_io_write(0x3074,0x20);
    g_wram[0x168]=tn_fb.bytes[at];g_wram[0x169]=8;
    if(++tn_fb.at==tn_fb.len){tn_fb.at=tn_fb.len=0;++tn_fb.packet;}
    tn_fb.next=tn_fb.now+1000;
}
#endif
