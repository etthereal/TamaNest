/* TamaNest (2026-12-08): Rurounik's classic audio profiles (from his R3k AudioModes06 / Enhanced08 work), copied
 * unchanged below this note. Used by main.c's audio task for the per-game AUDIO setting:
 *   ORIGINAL  = TamaNest's own sound (square wave; Meets/On: the piezo model) - not this file
 *   FILTERED  = cl_audio_sample: a soft tone (fundamental + 3rd/5th harmonics below 7 kHz, 1 ms edges)
 *   ENHANCED  = dt_audio_sample: a brighter band-limited square (up to the 9th harmonic, 0.5 ms edges) */
#ifndef TN_CLASSIC_AUDIO_H
#define TN_CLASSIC_AUDIO_H
#include <stdint.h>
#include <stdbool.h>
/* Host output filter only: no guest buzzer, clock or save changes. */
enum { CL_AUDIO_ORIGINAL=0, CL_AUDIO_FILTERED=1, CL_AUDIO_ENHANCED=2, CL_AUDIO_COUNT=3 };
typedef struct {uint32_t phase,inc,hz;unsigned gain,harmonics,profile;} cl_audio;
/* The audio task owns the synthesizer. Do not reuse cached harmonics or ramps
 * from a different profile even if the first note has the same frequency. */
static inline void cl_audio_select_profile(cl_audio *a,unsigned profile){
    if(a->profile!=profile){*a=(cl_audio){0};a->profile=profile;}
}
static const int16_t cl_audio_sine[128]={
    0,1608,3212,4808,6393,7962,9512,11039,12539,14010,15446,16846,18204,19519,20787,22005,
    23170,24279,25329,26319,27245,28105,28898,29621,30273,30852,31356,31785,32137,32412,32609,32728,
    32767,32728,32609,32412,32137,31785,31356,30852,30273,29621,28898,28105,27245,26319,25329,24279,
    23170,22005,20787,19519,18204,16846,15446,14010,12539,11039,9512,7962,6393,4808,3212,1608,
    0,-1608,-3212,-4808,-6393,-7962,-9512,-11039,-12539,-14010,-15446,-16846,-18204,-19519,-20787,-22005,
    -23170,-24279,-25329,-26319,-27245,-28105,-28898,-29621,-30273,-30852,-31356,-31785,-32137,-32412,-32609,-32728,
    -32767,-32728,-32609,-32412,-32137,-31785,-31356,-30852,-30273,-29621,-28898,-28105,-27245,-26319,-25329,-24279,
    -23170,-22005,-20787,-19519,-18204,-16846,-15446,-14010,-12539,-11039,-9512,-7962,-6393,-4808,-3212,-1608,
};
static inline int32_t cl_audio_sin(uint32_t phase){
    unsigned i=phase>>25,f=(phase>>17)&255u;
    return ((int32_t)cl_audio_sine[i]*(int32_t)(256-f)+(int32_t)cl_audio_sine[(i+1)&127u]*(int32_t)f)/256;
}
static inline int16_t cl_audio_sample(cl_audio *a,uint32_t hz,unsigned rate,int amp){
    cl_audio_select_profile(a,CL_AUDIO_FILTERED);
    unsigned ramp=rate/1000u;
    if(!ramp)ramp=1;
    unsigned step=(32768u+ramp-1)/ramp;
    unsigned cutoff=rate*45u/100u;
    if(cutoff>7000u)cutoff=7000u;
    bool on=hz>40u&&hz<=cutoff;
    if(on&&hz!=a->hz){
        a->hz=hz;a->inc=(uint32_t)(((uint64_t)hz<<32)/rate);
        a->harmonics=1;
        if(hz*3u<=cutoff)a->harmonics=3;
        if(hz*5u<=cutoff)a->harmonics=5;
    }
    if(on){a->gain=a->gain+step<32768u?a->gain+step:32768u;}
    else{a->gain=a->gain>step?a->gain-step:0u;}
    if(!a->gain||!a->hz)return 0;
    a->phase+=a->inc;
    int32_t v=cl_audio_sin(a->phase);
    if(a->harmonics>=3)v+=cl_audio_sin(a->phase*3u)/3;
    if(a->harmonics>=5)v+=cl_audio_sin(a->phase*5u)/5;
    /* Bound peak with headroom; keep the user's existing volume scale. */
    int32_t shaped=(v*7)/8;
    int32_t out=(int32_t)(((int64_t)shaped*amp*a->gain)/(32768LL*32768LL));
    if(out>32767)out=32767;
    if(out<-32767)out=-32767;
    return (int16_t)out;
}
/* D-Tector: GPL191X PWM tone model. Same guest Hz and note timing, a brighter
 * band-limited square wave with mild output compensation for the LCD154 speaker.
 * No EQ or gain changes to the other classic/Colour audio paths. The real toy's
 * piezo transfer function is not measured; this is an acoustic approximation. */
static inline int16_t dt_audio_sample(cl_audio *a,uint32_t hz,unsigned rate,int amp){
    cl_audio_select_profile(a,CL_AUDIO_ENHANCED);
    if(!rate)return 0;
    unsigned ramp=rate/2000u; /* 0.5 ms edges, short enough for the ROM's beeps */
    if(!ramp)ramp=1;
    unsigned step=(32768u+ramp-1u)/ramp;
    unsigned cutoff=rate*45u/100u;
    bool on=hz>40u&&hz<=cutoff;
    if(on&&hz!=a->hz){
        a->hz=hz;a->inc=(uint32_t)(((uint64_t)hz<<32)/rate);
        a->harmonics=1;
        for(unsigned h=3;h<=9;h+=2)if((uint64_t)hz*h<=cutoff)a->harmonics=h;
    }
    if(on)a->gain=a->gain+step<32768u?a->gain+step:32768u;
    else a->gain=a->gain>step?a->gain-step:0u;
    if(!a->gain||!a->hz||amp<=0)return 0;
    a->phase+=a->inc;
    int32_t v=cl_audio_sin(a->phase);
    if(a->harmonics>=3)v+=cl_audio_sin(a->phase*3u)/3;
    if(a->harmonics>=5)v+=cl_audio_sin(a->phase*5u)/5;
    if(a->harmonics>=7)v+=cl_audio_sin(a->phase*7u)/7;
    if(a->harmonics>=9)v+=cl_audio_sin(a->phase*9u)/9;
    /* Fixed-point gain with headroom at the official max amplitude (10000).
     * The 4096 Hz button beep gets a modest extra lift. */
    int32_t shaped=v*(a->hz>=3000u?7:6)/4;
    int32_t out=(int32_t)(((int64_t)shaped*amp*a->gain)/(32768LL*32768LL));
    if(out>32767)out=32767;
    if(out<-32767)out=-32767;
    return (int16_t)out;
}
#endif
