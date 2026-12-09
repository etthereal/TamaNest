#ifndef TN_CLASSIC_DM_LINK_H
#define TN_CLASSIC_DM_LINK_H
/* Digital Monster original: two genuine Epson cores, one virtual P20 bus.
 * The peer is isolated, has no persistent save and never touches player RAM.
 * Timing uses guest ticks, not wall-time delays or injected outcomes. */
#include "epson6200.h"
#include "classic_dm_opponents.h"
typedef struct {
    ep_cpu peer;
    uint8_t *roms[4];
    uint64_t start,peer_start,press_at,release_at,timeout;
    uint16_t edges[2];
    uint8_t choice;
    bool active,success,prev_low[2];
} cl_dm_link;
static inline bool cl_dm_waiting(const ep_state *s){return s->ram[9]==5&&s->ram[10]==2&&!(s->io[0x7d]&4);}
static inline bool cl_dm_battling(const ep_state *s){return s->ram[9]==5&&s->ram[10]>=3;}
static inline bool cl_dm_low(const ep_cpu *c){return (c->s.io[0x7d]&4)&&!(c->s.io[0x62]&1);}
static inline bool cl_dm_start(cl_dm_link *l,ep_cpu *c,uint32_t random){
    if(l->active||!cl_dm_waiting(&c->s)||c->s.keys||c->osc3!=1060000u)return false;
    unsigned options[8],n=0;for(unsigned i=0;i<4;i++)if(l->roms[i]){options[n++]=2*i;options[n++]=2*i+1;}
    if(!n)return false;
    l->choice=options[random%n];ep_reset_profile(&l->peer,l->roms[l->choice/2],EP_ROM_BYTES,1060000u);
    l->peer.s=cl_dm_opponents[l->choice];ep_keys(&l->peer,0);
    l->start=c->s.ticks;l->peer_start=l->peer.s.ticks;
    l->press_at=ep_profile_wall_ticks(100000,1060000u);l->release_at=ep_profile_wall_ticks(200000,1060000u);
    l->timeout=ep_profile_wall_ticks(4000000,1060000u);
    l->edges[0]=l->edges[1]=0;l->prev_low[0]=cl_dm_low(c);l->prev_low[1]=cl_dm_low(&l->peer);
    l->success=false;l->active=true;return true;
}
static inline void cl_dm_edge(cl_dm_link *l,const ep_cpu *c,unsigned i){bool low=cl_dm_low(c);if(low!=l->prev_low[i]){if(l->edges[i]<65535)l->edges[i]++;l->prev_low[i]=low;}}
static inline void cl_dm_end(cl_dm_link *l,ep_cpu *c,bool success){l->active=false;l->success=success;c->p20_low=false;l->peer.p20_low=false;ep_keys(&l->peer,0);}
/* A call advances the player exactly one instruction; the opponent catches up
 * in guest time first. Ties go to the player, matching the host matrix. */
static inline void cl_dm_step(cl_dm_link *l,ep_cpu *c){
    if(!l||!l->active){ep_step(c);return;}
    uint64_t elapsed=c->s.ticks-l->start;
    while(l->peer.s.ticks-l->peer_start<elapsed){
        uint64_t t=l->peer.s.ticks-l->peer_start;
        unsigned k=(t>=l->press_at&&t<l->release_at)?2u:0u;
        if(l->peer.s.keys!=k)ep_keys(&l->peer,k);
        l->peer.p20_low=cl_dm_low(c);ep_step(&l->peer);cl_dm_edge(l,&l->peer,1);
        if(l->peer.s.illegal){cl_dm_end(l,c,false);ep_step(c);return;}
    }
    c->p20_low=cl_dm_low(&l->peer);ep_step(c);cl_dm_edge(l,c,0);
    if(l->edges[0]>=72&&l->edges[1]>=72&&cl_dm_battling(&c->s)&&cl_dm_battling(&l->peer.s))cl_dm_end(l,c,true);
    else if(c->s.illegal||elapsed>=l->timeout||c->s.ram[9]!=5||c->s.ram[10]<2)cl_dm_end(l,c,false);
}
#endif
