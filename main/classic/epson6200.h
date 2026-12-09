/* TamaNest Classic: runtime E0C6200 interpreter, 1.06 MHz / 768-nibble profile.
 * Hardware/instruction reference: azya52/BrickEmuPy E0C6200.py, CC0 1.0,
 * commit 07fca03ac50ce39e13190de4f058ed65d5b6af22. No ROM-specific generated code.
 * Host-neutral C; original ROM fetched on every instruction. */
#ifndef TN_EPSON6200_H
#define TN_EPSON6200_H
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#define EP_ROM_BYTES 16384u
#define EP_OSC3 1060000u
#define EP_OSC1 32768u
#define EP_TIME_HZ ((uint64_t)EP_OSC3 * EP_OSC1)
/* One tick is 1/(OSC3*OSC1) second. Both clocks are exact rational integers. */
enum { EP_C=1, EP_Z=2, EP_D=4, EP_I=8 };
typedef struct {
    uint64_t ticks;
    uint32_t instructions, illegal;
    int32_t osc_phase, sw_phase, pt_phase, tm_phase;
    uint16_t pc,npc,x,y;
    uint16_t shot, env_count;
    uint8_t a,b,sp,f,halt,delay,keys,sound_on,sound_live,env_step;
    uint8_t tm,swl,swh,pt,rd,sd;
    uint8_t ram[0x300],vram[0xa0],io[0x80];
} ep_state;
typedef struct { ep_state s; const uint8_t *rom; uint32_t rom_size,osc3; bool p20_low; } ep_cpu;
/* Input override is scoped to the current CPU instruction, never serialized. */
static ep_state *ep_link_input_owner;
static inline uint64_t ep_time_ns(uint64_t t) { const uint64_t d=EP_TIME_HZ/1000; return (t/d)*1000000ULL + (t%d)*1000000ULL/d; }
static inline void ep_reset_profile(ep_cpu *c,const uint8_t *rom,uint32_t size,uint32_t osc3) { memset(c,0,sizeof *c);c->rom=rom;c->rom_size=size;c->osc3=osc3;c->s.pc=c->s.npc=0x100;c->s.io[0x41]=15;c->s.io[0x71]=8;c->s.io[0x73]=8;c->s.env_step=7; }
static inline void ep_reset(ep_cpu *c,const uint8_t *rom){ep_reset_profile(c,rom,EP_ROM_BYTES,EP_OSC3);}
static inline uint64_t ep_profile_time_hz(uint32_t osc3){return (uint64_t)osc3*EP_OSC1;}
static inline uint64_t ep_profile_ns(uint64_t t,uint32_t osc3){uint64_t d=ep_profile_time_hz(osc3);return (t/d)*1000000000ULL+(t%d)/(d/1000ULL)*1000000ULL+((t%d)%(d/1000ULL))*1000000ULL/(d/1000ULL);}
static inline uint64_t ep_profile_wall_ticks(uint64_t us,uint32_t osc3){uint64_t d=ep_profile_time_hz(osc3);return (us/1000000ULL)*d+(us%1000000ULL)*d/1000000ULL;}
static inline uint8_t ep_port(ep_state *s,unsigned n) { return (s->io[0x7d]&(1u<<n))?s->io[0x60+n]:(((s->io[0x7e]&(1u<<n))?0:15)&((n==2&&ep_link_input_owner==s)?14:15)); }
static inline unsigned ep_read(ep_state *s,unsigned a) {
    if(a<0x300)return s->ram[a];
    if(a>=0xe00&&a<0xe50)return s->vram[a-0xe00];
    if(a>=0xe80&&a<0xed0)return s->vram[a-0xe80+80];
    if(a<0xf00||a>=0xf80)return 0;
    a-=0xf00; if(a<=5){unsigned v=s->io[a];s->io[a]=0;return v;}
    switch(a){case 0x20:return s->tm&15;case 0x21:return s->tm>>4;case 0x22:return s->swl;case 0x23:return s->swh;case 0x24:return s->pt&15;case 0x25:return s->pt>>4;case 0x26:return s->rd&15;case 0x27:return s->rd>>4;case 0x30:return s->sd&15;case 0x31:return s->sd>>4;case 0x40:return 15^(s->keys&15);case 0x42:return 15^(s->keys>>4);case 0x60:case 0x61:case 0x62:case 0x63:return ep_port(s,a-0x60);case 0x73:return 0;case 0x75:return s->io[a]|(s->shot?8:0);case 0x76:return 0;default:return s->io[a];}
}
static inline void ep_write(ep_state *s,unsigned a,unsigned v) {
    v&=15;
    if(a<0x300){s->ram[a]=v;return;}
    if(a>=0xe00&&a<0xe50){s->vram[a-0xe00]=v;return;}
    if(a>=0xe80&&a<0xed0){s->vram[a-0xe80+80]=v;return;}
    if(a<0xf00||a>=0xf80)return;
    a-=0xf00;
    switch(a){
    case 0x10:case 0x14:case 0x15:case 0x41:case 0x50:case 0x51:case 0x52:case 0x53:case 0x60:case 0x61:case 0x62:case 0x63:case 0x70:case 0x71:case 0x72:case 0x7d:case 0x7e:s->io[a]=v;break;
    case 0x11:s->io[a]=v&3;break;case 0x12:case 0x13:s->io[a]=v&1;break;
    case 0x26:s->rd=(s->rd&0xf0)|v;break;case 0x27:s->rd=(s->rd&15)|(v<<4);break;
    case 0x30:s->sd=(s->sd&0xf0)|v;break;case 0x31:s->sd=(s->sd&15)|(v<<4);break;
    case 0x54:s->io[a]=v;s->sound_on=s->sound_live=!(v&8);s->shot=0;s->env_count=(s->sound_on&&(s->io[0x75]&1))?((s->io[0x75]&2)?4096:2048):0;break;
    case 0x74:s->io[a]=v;if(s->sound_on)s->sound_live=1;break;
    case 0x75: /* ENVON and BZSHOT are independent. Do not mute a one-shot
                  * when the ROM writes BZSHOT with ENVON clear (Digimon menu). */
        s->io[a]=v&3;
        if(v&1)s->env_step=7;else{s->env_step=7;s->env_count=0;}
        if(v&4)s->env_step=7;
        if((v&8)&&!s->shot)s->shot=(s->io[0x74]&8)?2048:1024;
        s->sound_live=(s->sound_on||s->shot!=0);break;
    case 0x76:if(v&2)s->tm=0;break;
    case 0x77:if(v&2)s->swl=s->swh=0;s->io[a]=v&1;break;
    case 0x78:if(v&2)s->pt=s->rd;s->io[a]=v&1;break;
    case 0x79:s->io[a]=v;break;
    default:break;}
}
static inline void ep_ptick(ep_state *s){if(--s->pt==0){s->pt=s->rd;s->io[2]|=1;}if(s->io[0x79]&8)s->io[0x53]^=8;}
static inline void ep_keys(ep_cpu *c,unsigned down){ep_state *s=&c->s;down&=255;unsigned changed=(s->keys^down)&s->io[0x14];unsigned edge=changed & (down ^ (15^s->io[0x41]));unsigned k1edge=((s->keys^down)>>4)&(down>>4)&s->io[0x15];s->keys=down;if(edge){s->io[4]|=1;if(edge&8)ep_ptick(s);}if(k1edge)s->io[5]|=1;}
static inline void ep_osc1(ep_state *s){
    if(s->shot && !--s->shot)s->sound_live=s->sound_on;
    if(s->env_count && !--s->env_count){if(s->env_step){s->sound_live=1;s->env_step--;}s->env_count=(s->io[0x75]&2)?4096:2048;}
    unsigned ptc=s->io[0x79]&7;
    if(ptc>1 && --s->pt_phase<=0){s->pt_phase+=(128>>(ptc-2));ep_ptick(s);}
    s->sw_phase-=100;if(s->sw_phase<=0){s->sw_phase+=32768;if(s->io[0x77]&1){if(++s->swl==10){s->swl=0;s->io[1]|=2;if(++s->swh==10){s->swh=0;s->io[1]|=1;}}}}
    if(--s->tm_phase<=0){s->tm_phase+=128;unsigned old=s->tm; s->tm++;unsigned fall=old&~s->tm;if(fall&4)s->io[0]|=1;if(fall&16)s->io[0]|=2;if(fall&64)s->io[0]|=4;if(fall&128)s->io[0]|=8;}
}
static inline unsigned ep_hz(const ep_cpu *c){static const uint8_t div[8]={8,10,12,14,16,20,24,28};return c->s.sound_live?32768u/div[c->s.io[0x74]&7]:0;}
static inline unsigned ep_reg(ep_state *s,unsigned r){switch(r){case 0:return s->a;case 1:return s->b;case 2:return ep_read(s,s->x);default:return ep_read(s,s->y);}}
static inline void ep_setreg(ep_state *s,unsigned r,unsigned v){v&=15;switch(r){case 0:s->a=v;break;case 1:s->b=v;break;case 2:ep_write(s,s->x,v);break;default:ep_write(s,s->y,v);break;}}
static inline void ep_flag(ep_state *s,unsigned f,bool v){s->f=(s->f&~f)|(v?f:0);}
static inline void ep_nz(ep_state *s,int v){ep_flag(s,EP_Z,(v&15)==0);}
static inline void ep_next(ep_state *s){s->pc=s->npc=(s->pc&0x1000)|((s->pc+1)&0xfff);}
static inline uint16_t ep_inc(uint16_t x,unsigned d){return (x&0xf00)|((x+d)&255);}
static inline void ep_push(ep_state *s,unsigned v){--s->sp;ep_write(s,s->sp,v);}
static inline unsigned ep_pop(ep_state *s){unsigned v=ep_read(s,s->sp);++s->sp;return v;}
static inline void ep_pushpc(ep_state *s,unsigned v){ep_push(s,v>>8);ep_push(s,v>>4);ep_push(s,v);}
static inline void ep_ret(ep_state *s){unsigned lo=ep_read(s,s->sp),mid=ep_read(s,(unsigned)s->sp+1),hi=ep_read(s,(unsigned)s->sp+2);s->sp+=3;s->pc=s->npc=(s->pc&0x1000)|(hi<<8)|(mid<<4)|lo;}
static inline int ep_alu(ep_state *s,unsigned op,int a,int b){int v;switch(op){case 0:case 1:v=a+b+(op==1&&(s->f&EP_C));ep_flag(s,EP_C,v>15);if((s->f&EP_D)&&v>9){v+=6;s->f|=EP_C;}break;case 2:case 3:v=a-b-(op==3&&(s->f&EP_C));ep_flag(s,EP_C,v<0);if((s->f&EP_D)&&v<0)v+=10;break;case 4:v=a&b;break;case 5:v=a|b;break;default:v=a^b;break;}ep_nz(s,v);return v&15;}
static inline void ep_cmp(ep_state *s,int a,int b){ep_flag(s,EP_C,a<b);ep_flag(s,EP_Z,a==b);}
/* Generic 12-bit opcode decoder, no dispatch tables derived from ROM contents. */
static unsigned ep_exec(ep_state *s,unsigned o){
    unsigned h=o>>8,r=o&3,i=o&15,q=o&3,rr=(o>>2)&3,v,k;int res;
    if(o>0xfff){s->illegal++;return 5;}
    if(h<=7){switch(h){case 0:s->pc=(s->npc&0x1f00)|(o&255);return 5;
    case 1:ep_ret(s);ep_write(s,s->x,i);ep_write(s,ep_inc(s->x,1),(o>>4)&15);s->x=ep_inc(s->x,2);return 12;
    case 2:case 3:case 6:case 7:{unsigned flag=h<4?EP_C:EP_Z;bool cond=(s->f&flag)!=0;if(cond==(h==2||h==6))s->pc=(s->npc&0x1f00)|(o&255);else ep_next(s);return 5;}
    case 4:case 5:ep_pushpc(s,s->pc+1);s->pc=(s->pc&0x1000)|(h==4?(s->npc&0xf00):0)|(o&255);if(h==5)s->npc=s->pc;return 7;}}
    if(h==8||h==11){uint16_t *p=h==8?&s->y:&s->x;*p=(*p&0xf00)|(o&255);ep_next(s);return 5;}
    if(h==9){ep_write(s,s->x,i);ep_write(s,ep_inc(s->x,1),(o>>4)&15);s->x=ep_inc(s->x,2);ep_next(s);return 5;}
    if(h==10){k=(o>>4)&15;if(k<8){uint16_t *p=(k&2)?&s->y:&s->x;unsigned sh=(k&1)?0:4;v=(*p>>sh)&15;if(k<4){res=v+i+(s->f&EP_C);ep_flag(s,EP_C,res>15);ep_nz(s,res);*p=(*p&~(15u<<sh))|((res&15)<<sh);}else ep_cmp(s,v,i);ep_next(s);return 7;}
        if(k==15){v=(ep_reg(s,r)<<1)+(s->f&EP_C);ep_flag(s,EP_C,v>15);ep_setreg(s,r,v);}
        else {unsigned a=ep_reg(s,rr),b=ep_reg(s,q);ep_setreg(s,rr,ep_alu(s,k-8,a,b));}ep_next(s);return 7;}
    if(h==12||h==13){r=(o>>4)&3;k=(o>>6)&7;/* C00..DFF */
        v=ep_reg(s,r);switch(k){case 0:case 1:ep_setreg(s,r,ep_alu(s,k,v,i));break;case 2:case 3:case 4:case 5:ep_setreg(s,r,ep_alu(s,k==5?3:k+2,v,i));break;case 6:ep_flag(s,EP_Z,(v&i)==0);break;case 7:ep_cmp(s,v,i);break;}ep_next(s);return 7;}
    if(o<0xe40){ep_setreg(s,(o>>4)&3,i);ep_next(s);return 5;}
    if(o<0xe60){s->npc=(o<<8)&0x1f00;s->pc=(s->pc&0x1000)|((s->pc+1)&0xfff);s->delay=1;return 5;}
    if(o<0xe80){uint16_t *p=o<0xe70?&s->x:&s->y;ep_write(s,*p,i);*p=ep_inc(*p,1);ep_next(s);return 5;}
    if(o<0xec0){k=(o>>2)&15;uint16_t *p=(k&4)?&s->y:&s->x;unsigned pos=k&3;if(pos==3){if(k==3){v=ep_reg(s,r)|((s->f&EP_C)<<4);ep_flag(s,EP_C,v&1);ep_setreg(s,r,v>>1);ep_next(s);return 5;}s->illegal++;return 5;}unsigned sh=8-4*pos;if(k<8){v=ep_reg(s,r);*p=(*p&~(15u<<sh))|(v<<sh);}else ep_setreg(s,r,(*p>>sh)&15);ep_next(s);return 5;}
    if(o<0xf00){k=(o>>4)&3;if(k==1){s->illegal++;return 5;}v=ep_reg(s,q);ep_setreg(s,rr,v);if(k==2)s->x=ep_inc(s->x,1);if(k==3)s->y=ep_inc(s->y,1);ep_next(s);return 5;}
    if(o<0xf20){unsigned a=ep_reg(s,rr),b=ep_reg(s,q);if(o<0xf10)ep_cmp(s,a,b);else ep_flag(s,EP_Z,(a&b)==0);ep_next(s);return 7;}
    if(o<0xf40){if(!(o&8)){s->illegal++;return 5;}uint16_t *p=(o&4)?&s->y:&s->x;unsigned a=ep_read(s,*p),b=ep_reg(s,r);ep_write(s,*p,ep_alu(s,o<0xf30?1:3,a,b));*p=ep_inc(*p,1);ep_next(s);return 7;}
    if(o<0xf60){if(o<0xf50){s->delay=(i&EP_I)&&!(s->f&EP_I);s->f|=i;}else s->f&=i;ep_next(s);return 7;}
    if(o<0xf80){res=(int)ep_read(s,i)+(o<0xf70?1:-1);ep_flag(s,EP_C,res>15||res<0);ep_nz(s,res);ep_write(s,i,res);ep_next(s);return 7;}
    if(o<0xfc0){switch((o>>4)&3){case 0:ep_write(s,i,s->a);break;case 1:ep_write(s,i,s->b);break;case 2:s->a=ep_read(s,i);break;case 3:s->b=ep_read(s,i);break;}ep_next(s);return 5;}
    if(o<0xfe0){k=o&15;bool pop=o>=0xfd0;if(k<4){if(pop)ep_setreg(s,k,ep_pop(s));else{--s->sp;ep_write(s,s->sp,ep_reg(s,k));}}else if(k<10){uint16_t *p=k<7?&s->x:&s->y;unsigned sh=8-4*((k-4)%3);if(pop)*p=(*p&~(15u<<sh))|(ep_pop(s)<<sh);else ep_push(s,*p>>sh);}else if(k==10){if(pop){v=ep_pop(s);s->delay=(v&EP_I)&&!(s->f&EP_I);s->f=v;}else ep_push(s,s->f);}else if(k==11){if(pop)++s->sp;else --s->sp;}else if(pop&&k>=14){ep_ret(s);if(k==14){ep_next(s);return 12;}return 7;}else{s->illegal++;return 5;}ep_next(s);return 5;}
    if(o<0xfe4){s->sp=(s->sp&15)|(ep_reg(s,r)<<4);ep_next(s);return 5;}if(o<0xfe8){ep_setreg(s,r,s->sp>>4);ep_next(s);return 5;}if(o==0xfe8){s->pc=(s->npc&0x1f00)|(s->b<<4)|s->a;return 5;}
    if(o>=0xff0&&o<0xff4){s->sp=(s->sp&0xf0)|ep_reg(s,r);ep_next(s);return 5;}if(o>=0xff4&&o<0xff8){ep_setreg(s,r,s->sp&15);ep_next(s);return 5;}
    if(o==0xff8){s->halt=1;ep_next(s);return 5;}if(o==0xffb||o==0xfff){ep_next(s);return o==0xffb?5:7;}
    s->illegal++;return 5;
}
static inline uint32_t ep_step(ep_cpu *c){ep_state *s=&c->s;ep_link_input_owner=c->p20_low?s:NULL;unsigned cyc=7;if(!s->halt){unsigned p=(s->pc&0x1fff)*2;if(p>=c->rom_size)p-=c->rom_size;unsigned op=((unsigned)c->rom[p]<<8)|c->rom[p+1];s->delay=0;cyc=ep_exec(s,op);s->instructions++;}
    if((s->f&EP_I)&&!s->delay){unsigned vec=0;if(s->io[2]&s->io[0x12])vec=12;else if(s->io[3]&s->io[0x13])vec=10;else if(s->io[5])vec=8;else if(s->io[4])vec=6;else if(s->io[1]&s->io[0x11])vec=4;else if(s->io[0]&s->io[0x10])vec=2;if(vec){ep_pushpc(s,s->pc);s->f&=~EP_I;s->halt=0;s->pc=s->npc=(s->npc&0x1000)|0x100|vec;cyc+=13;}}
    uint32_t t=cyc*((s->io[0x70]&8)?EP_OSC1:c->osc3);s->ticks+=t;s->osc_phase-=(int32_t)t;while(s->osc_phase<=0){s->osc_phase+=(int32_t)c->osc3;ep_osc1(s);}ep_link_input_owner=NULL;return t;}
static inline bool ep_lcd(const ep_state *s,unsigned addr,unsigned bit){if(s->io[0x71]&8)return false;if(s->io[0x71]&4)return true;return (s->vram[addr]>>bit)&1;}
static inline void ep_frame(const ep_cpu *c,bool alt,uint32_t out[16],uint8_t *icons){static const uint8_t cols[32]={0,2,4,6,8,10,12,14,18,20,22,24,26,28,30,32,72,70,68,66,64,62,60,58,54,52,50,48,46,44,42,40};static const uint8_t row[16]={0,0,0,0,1,1,1,1,80,80,80,80,81,81,81,81};static const uint8_t normal[8]={16,34,36,38,159,157,155,137};*icons=0;for(unsigned y=0;y<16;y++){uint32_t bits=0;for(unsigned x=0;x<32;x++)if(ep_lcd(&c->s,cols[x]+row[y],y&3))bits|=1u<<x;out[y]=bits;}for(unsigned k=0;k<8;k++)if(ep_lcd(&c->s,alt?(k<4?16:137):normal[k],alt?k&3:(k<4?0:3)))*icons|=1u<<k;}
/* Digimon V1 ES/J, V2/V3/V4: coordinates from the pinned BrickEmuPy SVG segment IDs. */
static inline void ep_frame_digimon(const ep_cpu *c,uint32_t out[16],uint8_t *icons){
 static const uint8_t cols[32]={40,42,44,46,48,50,52,54,58,60,62,64,66,68,70,72,38,36,34,32,30,28,26,24,16,14,12,10,8,6,4,2};
 static const uint8_t row[16]={81,81,81,81,80,80,80,80,1,1,1,1,0,0,0,0};
 static const uint8_t ic[8]={137,155,157,159,22,20,18,0};
 *icons=0;for(unsigned y=0;y<16;y++){uint32_t bits=0;for(unsigned x=0;x<32;x++)if(ep_lcd(&c->s,cols[x]+row[y],3-(y&3)))bits|=1u<<x;out[y]=bits;}
 for(unsigned k=0;k<8;k++)if(ep_lcd(&c->s,ic[k],k<4?3:0))*icons|=1u<<k;
}
/* Yasashii SVG matrix: 32x16, reversed COM order and distinct segment order.
 * 6 external lamps are P0/P1/P2 and R2/R1/R0, not LCD icons. */
static inline void ep_frame_yas(const ep_cpu *c,uint32_t out[16],uint8_t *lights){
    static const uint8_t cols[32]={32,34,36,38,40,42,44,46,48,50,52,54,56,58,60,62,30,28,26,24,22,20,18,16,14,12,10,8,6,4,2,0};
    static const uint8_t row[16]={81,81,81,81,80,80,80,80,1,1,1,1,0,0,0,0};
    for(unsigned y=0;y<16;y++){uint32_t bits=0;for(unsigned x=0;x<32;x++)if(ep_lcd(&c->s,cols[x]+row[y],3-(y&3)))bits|=1u<<x;out[y]=bits;}
    /* P outputs are active high, R outputs are push-pull (from .brick mask options). */
    const ep_state *s=&c->s;
    *lights=(uint8_t)((s->io[0x60]&1)|((s->io[0x61]&1)<<1)|((s->io[0x62]&1)<<2)|((s->io[0x52]&1)<<3)|((s->io[0x51]&1)<<4)|((s->io[0x50]&1)<<5));
}
#endif
