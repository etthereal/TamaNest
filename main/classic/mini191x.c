/* Native GPL191X interpreter for TamaNest, using BrickEmuPy's CC0 GPL191X
 * hardware model as reference (azya52, commit 07fca03ac50ce39e13190de4f058ed65d5b6af22).
 * No ROM changes. Tone-mode audio only; exact DAC reproduction is not implemented. */
#include "mini191x.h"
#include <string.h>
enum { C=1,Z=2,I=4,D=8,B=16,V=64,N=128 };
#define M_TICK 1024u
static uint32_t m_sub=46875u;
static bool dt_profile;
#define M_SUB m_sub
#define M_MAGIC 0x314c5047u
static const uint8_t hm[4]={15,7,3,1};
typedef struct {
 uint32_t magic,div[2]; int64_t phase[5]; uint32_t debt,t64;
 uint16_t pc,tm[2],pre[2]; uint8_t a,x,y,sp,p,bank,enabled,cpudiv,clk32,keys;
 uint8_t dir[3],latch[3],wake,req,irq,irqen,nmi,tbase,tctrl,lcd,audio[2],data[2],fault,bad;
 uint8_t ram[0x340];
} Mini;
static Mini m;
static const uint8_t *rom;
static uint32_t phys(uint16_t a){return (a&0x7fffu)|((uint32_t)m.bank*(a&0x8000u));}
static uint8_t raw(uint16_t a){uint32_t k=phys(a);return k>=0x40u&&k<0x380u?m.ram[k-0x40u]:rom[k];}
static uint8_t port(unsigned p){
 uint8_t in=p==2?(m.keys&0x17):0;
 if(dt_profile&&p==1){in=(m.keys&8)?1:0;if((m.keys&32)&&(m.latch[2]&m.dir[2]&32))in|=2;}
 return (uint8_t)((m.dir[p]&m.latch[p])|((uint8_t)~m.dir[p]&in));
}
static void flag(uint8_t f,bool on){if(on)m.p|=f;else m.p&=(uint8_t)~f;}
static uint8_t nz(uint8_t v){flag(Z,v==0);flag(N,(v&128)!=0);return v;}
static void ov0(void){m.tm[0]=m.pre[0];m.irq|=0x40;m.req|=m.wake&4;}
static void divs(void){
 m.div[1]=(m.tctrl&0x40)?M_SUB:M_TICK;m.div[0]=0;
 if(!(m.tctrl&0x10)){m.div[0]=(m.tctrl&0x20)?m.div[1]*(65536u-m.pre[1]):M_TICK;return;}
 unsigned a=m.tctrl&3,b=m.tctrl&12;uint32_t src=a==3?M_SUB:M_TICK;uint8_t cd=port(1);
 if(a>=2){if(b==4||(b==0&&(cd&2)))m.div[0]=src;else if(b==8)m.div[0]=src*512u*hm[m.tbase&3];else if(b==12)m.div[0]=src*256u;}
 else if(a==1||(cd&1)){if(b==8)m.div[0]=M_TICK*512u*hm[m.tbase&3];else if(b==12)m.div[0]=M_TICK*256u;else if(a==0&&b==4&&!dt_profile){if(++m.tm[0]==0)ov0();}}
}
static void dt_cd_change(uint8_t old){if(dt_profile){uint8_t v=port(1);if((old^v)&2){if((old&2)&&!(v&2))m.irq|=1;divs();}}}
static uint8_t read8(uint16_t a){if(a>=0x40)return raw(a);switch(a){
 case 2:return port(0);case 3:return port(1);case 4:return port(2);case 7:return m.bank;case 8:return m.req;case 10:return (uint8_t)m.t64;case 13:return m.irq;
 case 0x12:return (uint8_t)m.tm[1];case 0x13:return m.tm[1]>>8;case 0x15:return (uint8_t)m.tm[0];case 0x16:return m.tm[0]>>8;case 0x1a:return m.audio[0];case 0x1b:return m.audio[1];default:return 0;}}
static void write8(uint16_t a,uint8_t v){
 if(a>=0x40&&a<0x380){m.ram[a-0x40]=v;return;}
 switch(a){case 0:m.dir[1]=v;divs();break;case 1:m.dir[0]=v;break;case 2:m.latch[0]=v;break;case 3:m.latch[1]=v;divs();break;case 4:{uint8_t old=port(1);m.latch[2]=v;dt_cd_change(old);break;}case 6:{uint8_t old=port(1);m.dir[2]=v&0xfe;dt_cd_change(old);break;}case 7:m.bank=v&7;break;case 8:m.wake=v;m.req&=v;break;case 9:m.enabled=0;break;case 10:m.tbase=v;divs();break;case 11:m.tctrl=v;divs();break;case 12:m.clk32=v;break;case 13:m.irqen=v;m.irq=0;break;case 0x10:m.data[0]=v;break;case 0x11:m.data[1]=v;break;
 case 0x12:m.pre[1]=(m.pre[1]&0xff00)|v;break;case 0x13:m.pre[1]=(m.pre[1]&255)|((uint16_t)v<<8);m.tm[1]=m.pre[1];break;case 0x15:m.pre[0]=(m.pre[0]&0xff00)|v;break;case 0x16:m.pre[0]=(m.pre[0]&255)|((uint16_t)v<<8);m.tm[0]=m.pre[0];break;
 case 0x18:m.irq&=(uint8_t)~v;break;case 0x19:m.nmi=v;break;case 0x1a:m.audio[0]=v;break;case 0x1b:m.audio[1]=v;break;case 0x1f:m.cpudiv=2u<<(v&3);break;case 0x20:m.lcd=v;break;default:break;}
}
static uint8_t next(void){return read8(m.pc++);}
static uint16_t word(void){uint16_t l=next();return l|((uint16_t)next()<<8);}
static uint16_t zpword(uint8_t a){uint16_t l=read8(a);return l|((uint16_t)read8((uint8_t)(a+1))<<8);}
static void push(uint8_t v){write8(0x100u|m.sp--,v);}
static uint8_t pop(void){return read8(0x100u|++m.sp);}
static void interrupt(bool nmi){uint16_t a=(uint16_t)((nmi?0x7ffa:0x7ffe)|(m.pc&0x8000u));push(m.pc>>8);push((uint8_t)m.pc);push(m.p);if(!nmi)m.p|=I;m.pc=raw(a)|((uint16_t)raw((uint16_t)(a+1))<<8);}
static void clock_ticks(uint32_t t){
 if(m.tctrl&0x80){if(m.div[0]){m.phase[0]-=t;while(m.phase[0]<=0){m.phase[0]+=m.div[0];if(++m.tm[0]==0)ov0();}}
  if(m.div[1]){m.phase[1]-=t;while(m.phase[1]<=0){m.phase[1]+=m.div[1];if(++m.tm[1]==0){m.tm[1]=m.pre[1];if(!(m.nmi&1)){if(m.enabled)interrupt(true);}else m.irq|=0x20;}}}}
 m.phase[2]-=t;while(m.phase[2]<=0){m.phase[2]+=M_SUB*512u;m.t64++;if(!(m.t64&hm[m.tbase&3])){m.irq|=0x10;m.req|=m.wake&8;}if(!(m.t64&((m.tbase&128)?63:31))){m.irq|=8;m.req|=m.wake&2;}}
 m.phase[3]-=t;while(m.phase[3]<=0){m.phase[3]+=M_SUB*256u;m.irq|=4;}
 m.phase[4]-=t;while(m.phase[4]<=0){m.phase[4]+=M_SUB*16u;m.irq|=2;}
}
static bool cross(uint16_t a,uint16_t b){return ((a^b)&0xff00)!=0;}
static void compare(uint8_t a,uint8_t b){flag(C,a>=b);nz((uint8_t)(a-b));}
static void adc(uint8_t b){int a=m.a,c=(m.p&C)!=0,n=a+b+c;if((m.p&D)&&((a&15)+(b&15)+c>9))n+=6;flag(V,((~(a^b)&(a^n))&128)!=0);flag(N,(n&128)!=0);if((m.p&D)&&n>0x99)n+=0x60;flag(Z,(n&255)==0);flag(C,n>255);m.a=(uint8_t)n;}
static void sbc(uint8_t b){int a=m.a,c=(m.p&C)==0,n=a-b-c;if(m.p&D){if((a&15)-(b&15)-c<0)n-=6;if(n<0)n-=0x60;}flag(V,((a^b)&(a^n)&128)!=0);flag(C,n>=0);m.a=nz((uint8_t)n);}
static unsigned branch(bool take){int8_t r=(int8_t)next();if(!take)return 2;uint16_t old=m.pc;m.pc=(uint16_t)(m.pc+r);return 3+cross(old,m.pc);}
static unsigned op(uint8_t o){
 unsigned mode=(o>>2)&7,group=o>>5;uint16_t a=0,b=0;uint8_t v=0;unsigned cyc=0;bool page=false;
 if((o&3)==1&&o!=0x89){
  switch(mode){case 0:a=zpword((uint8_t)(next()+m.x));cyc=6;break;case 1:a=next();cyc=3;break;case 2:v=next();cyc=2;break;case 3:a=word();cyc=4;break;case 4:b=zpword(next());a=(uint16_t)(b+m.y);page=cross(a,b);cyc=5+page;break;case 5:a=(uint8_t)(next()+m.x);cyc=4;break;case 6:b=word();a=(uint16_t)(b+m.y);page=cross(a,b);cyc=4+page;break;default:b=word();a=(uint16_t)(b+m.x);page=cross(a,b);cyc=4+page;break;}
  if(group==4){write8(a,m.a);return mode==4?6:(mode>=6?5:cyc);}if(mode!=2)v=read8(a);
  switch(group){case 0:m.a=nz(m.a|v);if(mode==5)cyc=3;break;case 1:m.a=nz(m.a&v);if(mode==5)cyc=6;if(mode==6)cyc=4;break;case 2:m.a=nz(m.a^v);if(mode==0)cyc=4;break;case 3:adc(v);if(mode==5)cyc=5;break;case 5:m.a=nz(v);break;case 6:compare(m.a,v);break;case 7:sbc(v);if(mode==4)cyc=4+page;break;}return cyc;
 }
 /* RMW / X-register operations (the unused encodings fall through). */
 if((o&3)==2&&((group<4&&(mode==1||mode==2||mode==3||mode==5||mode==7))||(group==4&&(mode==1||mode==3||mode==5))||(group==5&&(mode==0||mode==1||mode==3||mode==5||mode==7))||(group>=6&&(mode==1||mode==3||mode==5||mode==7)))){
  bool acc=group<4&&mode==2;
  switch(mode){case 0:v=next();cyc=2;break;case 1:a=next();cyc=group==4||group==5?3:5;break;case 2:v=m.a;cyc=2;break;case 3:a=word();cyc=group==4||group==5?4:(group==1||group==6?5:6);break;case 5:a=(uint8_t)(next()+(group==4||group==5?m.y:m.x));cyc=group==4||group==5?4:6;break;case 7:b=word();a=(uint16_t)(b+(group==5?m.y:m.x));cyc=group==5?4+cross(a,b):(group>=6?7:6+cross(a,b));break;default:break;}
  if(group==4){write8(a,m.x);return cyc;}if(!acc&&mode!=0)v=read8(a);if(group==5){m.x=nz(v);return cyc;}
  uint8_t old=v;switch(group){case 0:v<<=1;flag(C,old&128);break;case 1:v=(uint8_t)((v<<1)|((m.p&C)!=0));flag(C,old&128);break;case 2:v>>=1;flag(C,old&1);break;case 3:v=(uint8_t)((v>>1)|((m.p&C)?128:0));flag(C,old&1);if(mode==5)m.pc++;break;case 6:v--;break;case 7:v++;break;default:break;}
  nz(v);if(acc)m.a=v;else write8(a,v);return cyc;
 }
 switch(o){
 case 0x00:m.p|=B;interrupt(false);return 7;case 0x08:push(m.p);return 3;case 0x28:m.p=pop()&0xdf;return 4;case 0x48:push(m.a);return 3;case 0x68:m.a=nz(pop());return 4;
 case 0x20:a=word();b=(uint16_t)(m.pc-1);push(b>>8);push((uint8_t)b);m.pc=a;return 6;case 0x40:m.p=pop()&0xdf;v=pop();m.pc=v|((uint16_t)pop()<<8);return 6;case 0x60:v=pop();m.pc=(uint16_t)((v|((uint16_t)pop()<<8))+1);return 6;
 case 0x4c:m.pc=word();return 3;case 0x6c:a=word();m.pc=read8(a)|((uint16_t)read8((uint16_t)(a+1))<<8);return 6;
 case 0x10:return branch(!(m.p&N));case 0x30:return branch(m.p&N);case 0x50:return branch(!(m.p&V));case 0x70:return branch(m.p&V);case 0x90:return branch(!(m.p&C));case 0xb0:return branch(m.p&C);case 0xd0:return branch(!(m.p&Z));case 0xf0:return branch(m.p&Z);
 case 0x18:m.p&=(uint8_t)~C;return 2;case 0x38:m.p|=C;return 2;case 0x58:m.p&=(uint8_t)~I;return 2;case 0x78:m.p|=I;return 2;case 0xb8:m.p&=(uint8_t)~V;return 2;case 0xd8:m.p&=(uint8_t)~D;return 2;case 0xf8:m.p|=D;return 2;
 case 0x24:case 0x2c:v=read8(o==0x24?next():word());flag(N,v&128);flag(V,v&64);flag(Z,!(m.a&v));return o==0x24?3:4;
 case 0x84:write8(next(),m.y);return 3;case 0x8c:write8(word(),m.y);return 4;case 0x94:write8((uint8_t)(next()+m.x),m.y);return 4;
 case 0xa0:m.y=nz(next());return 2;case 0xa4:m.y=nz(read8(next()));return 3;case 0xac:m.y=nz(read8(word()));return 4;case 0xb4:m.y=nz(read8((uint8_t)(next()+m.x)));return 4;case 0xbc:b=word();a=(uint16_t)(b+m.x);m.y=nz(read8(a));return 4+cross(a,b);
 case 0xc0:compare(m.y,next());return 2;case 0xc4:compare(m.y,read8(next()));return 3;case 0xcc:compare(m.y,read8(word()));return 3;case 0xe0:compare(m.x,next());return 2;case 0xe4:compare(m.x,read8(next()));return 3;case 0xec:compare(m.x,read8(word()));return 4;
 case 0x88:m.y=nz((uint8_t)(m.y-1));return 2;case 0xc8:m.y=nz((uint8_t)(m.y+1));return 2;case 0xca:m.x=nz((uint8_t)(m.x-1));return 2;case 0xe8:m.x=nz((uint8_t)(m.x+1));return 2;
 case 0x8a:m.a=nz(m.x);return 2;case 0x98:m.a=nz(m.y);return 2;case 0xaa:m.x=nz(m.a);return 2;case 0xa8:m.y=nz(m.a);return 2;case 0x9a:m.sp=m.x;return 2;case 0xba:m.x=nz(m.sp);return 2;case 0xea:return 2;
 default:m.fault=1;m.bad=o;return 2;
 }
}
static uint32_t step(void){if(!m.enabled){if(m.wake&m.req){m.enabled=1;m.cpudiv=2;}if(m.clk32)clock_ticks(M_SUB);return M_SUB;}
 uint8_t o=raw(m.pc++);unsigned c=op(o);uint32_t ticks=c*m.cpudiv*M_TICK;clock_ticks(ticks);if(!(m.p&I)&&(m.irq&m.irqen)&&o!=0x58)interrupt(false);return ticks;}
static bool gpl_init(const uint8_t *r,size_t n){if(!r||n!=262144)return false;rom=r;memset(&m,0,sizeof m);m.magic=M_MAGIC;memcpy(m.ram,r+0x40,sizeof m.ram);m.pc=(uint16_t)(r[0x7ffc]|((uint16_t)r[0x7ffd]<<8));m.p=I;m.enabled=1;m.cpudiv=2;m.clk32=128;return true;}
bool mini_init(const uint8_t *r,size_t n){dt_profile=false;m_sub=46875u;return gpl_init(r,n);}
bool dt_init(const uint8_t *r,size_t n){dt_profile=true;m_sub=75000u;return gpl_init(r,n);}
bool mini_run(uint32_t ticks){if(m.fault||!rom)return false;if(ticks<=m.debt){m.debt-=ticks;return true;}uint32_t goal=ticks-m.debt,used=0;while(used<goal&&!m.fault)used+=step();m.debt=used>=goal?used-goal:0;return !m.fault;}
void mini_keys(uint8_t mask){uint8_t old=m.keys,cd=port(1);m.keys=mask&(dt_profile?63:7);if((m.keys&~old)&port(2))m.req|=m.wake&1;
 if(dt_profile&&((old^m.keys)&40)){
    uint8_t v=port(1);
    if((cd&2)&&!(v&2))m.irq|=1;
    /* CD0 is an external clock input, not a level-triggered software counter. */
    if(!(cd&1)&&(v&1)&&(m.tctrl&0x9f)==0x94){if(++m.tm[0]==0)ov0();}
    divs();
 }
}
void mini_display(uint8_t out[256]){for(unsigned y=0;y<16;y++)for(unsigned x=0;x<16;x++){unsigned i=(15-y)*64+x;out[y*16+x]=(m.clk32&&(m.lcd&2)&&((m.ram[0x2c0+(i>>3)]>>(i&7))&1))?3:0;}}
static const uint16_t dt_lcd[960]={
0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,
64,65,66,67,68,69,70,71,72,73,74,75,76,77,78,79,80,81,82,83,84,85,86,87,88,89,90,91,92,93,
128,129,130,131,132,133,134,135,136,137,138,139,140,141,142,143,144,145,146,147,148,149,150,151,152,153,154,155,156,157,
192,193,194,195,196,197,198,199,200,201,202,203,204,205,206,207,208,209,210,211,212,213,214,215,216,217,218,219,220,221,
256,257,258,259,260,261,262,263,264,265,266,267,268,269,270,271,272,273,274,275,276,277,278,279,280,281,282,283,284,285,
320,321,322,323,324,325,326,327,328,329,330,331,332,333,334,335,336,337,338,339,340,341,342,343,344,345,346,347,348,349,
384,385,386,387,388,389,390,391,392,393,394,395,396,397,398,399,400,401,402,403,404,405,406,407,408,409,410,411,412,413,
448,449,450,451,452,453,454,455,456,457,458,459,460,461,462,463,464,465,466,467,468,469,470,471,472,473,474,475,476,477,
960,961,962,963,964,965,966,967,968,969,970,971,972,973,974,975,976,977,978,979,980,981,982,983,984,985,986,987,988,989,
896,897,898,899,900,901,902,903,904,905,906,907,908,909,910,911,912,913,914,915,916,917,918,919,920,921,922,923,924,925,
832,833,834,835,836,837,838,839,840,841,842,843,844,845,846,847,848,849,850,851,852,853,854,855,856,857,858,859,860,861,
768,769,770,771,772,773,774,775,776,777,778,779,780,781,782,783,784,785,786,787,788,789,790,791,792,793,794,795,796,797,
704,705,706,707,708,709,710,711,712,713,714,715,716,717,718,719,720,721,722,723,724,725,726,727,728,729,730,731,732,733,
640,641,642,643,644,645,646,647,648,649,650,651,652,653,654,655,656,657,658,659,660,661,662,663,664,665,666,667,668,669,
576,577,578,579,580,581,582,583,584,585,586,587,588,589,590,591,592,593,594,595,596,597,598,599,600,601,602,603,604,605,
512,513,514,515,516,517,518,519,520,521,522,523,524,525,526,527,528,529,530,531,532,533,534,535,536,537,538,539,540,541,
542,543,544,545,546,547,548,549,550,551,552,553,554,555,556,557,558,559,560,561,562,563,564,565,566,567,568,569,570,571,
606,607,608,609,610,611,612,613,614,615,616,617,618,619,620,621,622,623,624,625,626,627,628,629,630,631,632,633,634,635,
670,671,672,673,674,675,676,677,678,679,680,681,682,683,684,685,686,687,688,689,690,691,692,693,694,695,696,697,698,699,
734,735,736,737,738,739,740,741,742,743,744,745,746,747,748,749,750,751,752,753,754,755,756,757,758,759,760,761,762,763,
798,799,800,801,802,803,804,805,806,807,808,809,810,811,812,813,814,815,816,817,818,819,820,821,822,823,824,825,826,827,
862,863,864,865,866,867,868,869,870,871,872,873,874,875,876,877,878,879,880,881,882,883,884,885,886,887,888,889,890,891,
926,927,928,929,930,931,932,933,934,935,936,937,938,939,940,941,942,943,944,945,946,947,948,949,950,951,952,953,954,955,
990,991,992,993,994,995,996,997,998,999,1000,1001,1002,1003,1004,1005,1006,1007,1008,1009,1010,1011,1012,1013,1014,1015,1016,1017,1018,1019,
478,479,480,481,482,483,484,485,486,487,488,489,490,491,492,493,494,495,496,497,498,499,500,501,502,503,504,505,506,507,
414,415,416,417,418,419,420,421,422,423,424,425,426,427,428,429,430,431,432,433,434,435,436,437,438,439,440,441,442,443,
350,351,352,353,354,355,356,357,358,359,360,361,362,363,364,365,366,367,368,369,370,371,372,373,374,375,376,377,378,379,
286,287,288,289,290,291,292,293,294,295,296,297,298,299,300,301,302,303,304,305,306,307,308,309,310,311,312,313,314,315,
222,223,224,225,226,227,228,229,230,231,232,233,234,235,236,237,238,239,240,241,242,243,244,245,246,247,248,249,250,251,
158,159,160,161,162,163,164,165,166,167,168,169,170,171,172,173,174,175,176,177,178,179,180,181,182,183,184,185,186,187,
94,95,96,97,98,99,100,101,102,103,104,105,106,107,108,109,110,111,112,113,114,115,116,117,118,119,120,121,122,123,
30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,
};
bool dt_lcd_on(void){return m.clk32&&(m.lcd&2);}
uint8_t dt_wave_state(void){return m.ram[0xe0 - 0x40];}
uint8_t dt_wave_elapsed(void){return m.ram[0xe1 - 0x40];}
uint8_t dt_wave_result(void){return m.ram[0xee - 0x40];}
bool dt_wave_pin_enabled(void){return dt_profile&&(m.dir[2]&m.latch[2]&32)&&!(m.dir[1]&2);}
uint16_t dt_step_timer(void){return m.tm[0];}
bool dt_step_input_ready(void){return dt_profile&&!(m.dir[1]&1)&&(m.tctrl&0x9f)==0x94;}
void dt_display(uint8_t out[960]){for(unsigned j=0;j<960;j++){unsigned i=dt_lcd[j];out[j]=(m.clk32&&(m.lcd&2)&&((m.ram[0x2c0+(i>>3)]>>(i&7))&1))?3:0;}}
uint32_t mini_tone(void){if(!(m.tctrl&128))return 0;for(unsigned k=0;k<2;k++)if((m.audio[k]&0xc0)==0xc0&&m.div[k]&&(!dt_profile||m.data[k])){uint64_t d=(uint64_t)m.div[k]*(65536u-m.pre[k])*2u;return (uint32_t)((dt_profile?2457600000ull:1536000000ull)/d);}return 0;}
uint32_t mini_state_size(void){return sizeof m;}
void mini_save(uint8_t *out){memcpy(out,&m,sizeof m);}
bool mini_load(const uint8_t *in,uint32_t n){Mini s;if(n!=sizeof s)return false;memcpy(&s,in,n);if(s.magic!=M_MAGIC||s.bank>7||s.fault||s.debt>M_SUB*4u||(s.cpudiv!=2&&s.cpudiv!=4&&s.cpudiv!=8&&s.cpudiv!=16))return false;m=s;return true;}
uint16_t mini_pc(void){return m.pc;}
uint8_t mini_fault_opcode(void){return m.bad;}
