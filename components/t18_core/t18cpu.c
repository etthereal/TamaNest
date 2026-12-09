/* ARM7TDMI (ARMv4T) interpreter for T18 on the Paradise. Instruction semantics taken unchanged
 * from the T18Emu core (arm7.c); memory goes through the T18 map: guest SRAM 0xF8000000 (128 KB)
 * directly, guest flash 0x20000000 in 64 KB blocks, the rest through the SoC callbacks.
 * Author: mameise */
#include "t18cpu.h"
#include <string.h>
#define memcpy __builtin_memcpy     /* small copies inline (also in freestanding builds) */
/* counters for the Mac (T18_TF_STATS): fast / slow Thumb, ARM, thumb_run entries */
#ifdef T18_TF_STATS
unsigned long long tfs_enter, tfs_slow[32], tfs_slowalu[16], tfs_fast, tfs_arm, tfs_exit[8], tfs_acls[16], tfs_adp[16], tfs_acond, tfs_ashreg, tfs_aimm, tfs_afast, tfs_aslow, tfs_aslowk[8], tfs_leaf, tfs_tram, tfs_trom, tfs_aram, tfs_arom;
#define TFS(x) (x)
/* where interpreted instructions are: pc histogram (4096 slots, pc | 1 = ARM) */
static uint32_t *tfs_hpc, *tfs_hn;   /* (PSRAM: t18_tfs_reset) */
static inline int tfs_pc(uint32_t pc) { if (!tfs_hpc) return 0; uint32_t h = (pc * 2654435761u) >> 20; for (int k = 0; k < 8; k++, h = (h + 1) & 4095) { if (tfs_hpc[h] == pc) { tfs_hn[h]++; return 0; } if (!tfs_hpc[h]) { tfs_hpc[h] = pc; tfs_hn[h] = 1; return 0; } } return 0; }
#else
#define TFS(x) do { } while (0)
#endif
/* TamaNest 2026-11-26: guest memory accesses here are always aligned (a & ~3, a & ~1, aligned blocks), but memcpy from a
 * uint8_t pointer compiles to byte loads/stores on the ESP32 (no unaligned access): word loads instead. */
/* TamaNest profiling (T18_PROF_CC): ESP cycles per part: 0 instructions, 1 native picture fill, 2 idle detection,
 * 3 SoC events (t18soc.c); t18_pn = instructions run */
#ifdef T18_PROF_CC
uint32_t t18_pcc[8], t18_pn, t18_runs[4]; uint64_t t18_armcyc;   /* runs: 0 thumb_run calls, 1 arm_run calls, 2 outer loop rounds */   /* 4: slow paths (exec_*_slow), 5: device reads/writes (io_rd/io_wr) */
static inline uint32_t t18_ccount(void) { uint32_t r; __asm__ volatile("rsr.ccount %0" : "=a"(r)); return r; }
#define T18P_BEGIN uint32_t t18p0_ = t18_ccount()
#define T18P_END(k) (t18_pcc[k] += t18_ccount() - t18p0_)
#define T18P_N (t18_pn++)
#else
#define T18P_BEGIN do { } while (0)
#define T18P_END(k) do { } while (0)
#define T18P_N do { } while (0)
#endif
static inline uint32_t ld32(const uint8_t *p) { return *(const uint32_t *)__builtin_assume_aligned(p, 4); }
static inline uint32_t ld16(const uint8_t *p) { return *(const uint16_t *)__builtin_assume_aligned(p, 2); }
static inline void st32(uint8_t *p, uint32_t v) { *(uint32_t *)__builtin_assume_aligned(p, 4) = v; }
static inline uint32_t ldn(const uint8_t *p, uint32_t n) { return n == 4 ? ld32(p) : n == 2 ? ld16(p) : *p; }   /* aligned n-byte value */
static inline void st16(uint8_t *p, uint32_t v) { *(uint16_t *)__builtin_assume_aligned(p, 2) = (uint16_t)v; }

#define N_BIT 31
#define Z_BIT 30
#define C_BIT 29
#define V_BIT 28
#define FLAG_N (1u<<31)
#define FLAG_Z (1u<<30)
#define FLAG_C (1u<<29)
#define FLAG_V (1u<<28)

#define M_USR 0x10
#define M_FIQ 0x11
#define M_IRQ 0x12
#define M_SVC 0x13
#define M_ABT 0x17
#define M_UND 0x1B
#define M_SYS 0x1F

static uint16_t cond_table[16];
static void build_cond(void) {
    for (int f = 0; f < 16; f++) {
        int n = (f >> 3) & 1, z = (f >> 2) & 1, cc = (f >> 1) & 1, v = f & 1;
        uint16_t m = 0;
        int r[16];
        r[0] = z; r[1] = !z; r[2] = cc; r[3] = !cc; r[4] = n; r[5] = !n; r[6] = v; r[7] = !v;
        r[8] = cc && !z; r[9] = !cc || z; r[10] = n == v; r[11] = n != v;
        r[12] = !z && (n == v); r[13] = z || (n != v); r[14] = 1; r[15] = 0;
        for (int k = 0; k < 16; k++) if (r[k]) m |= 1u << k;
        cond_table[f] = m;
    }
}


void arm7_init(arm7_t *c) {
    memset(c, 0, sizeof(*c));
    c->cyc_mult = 1;
    build_cond();
}

/* ---- memory ---- */
uint8_t *t18_sram;                 /* guest 0xF8000000, 128 KB (see t18cpu.h for the hole) */
#ifdef T18_HOLE_IX
uint8_t t18_hole_ix[T18_HOLE_N + 1];
uint8_t *t18_hole_base;
#define HPG(i) (t18_hole_ix[i] ? t18_hole_base + ((uint32_t)t18_hole_ix[i] << T18_HOLE_SH) : (uint8_t *)0)
#else
uint8_t *t18_hole_pg[T18_HOLE_N + 1];
#define HPG(i) t18_hole_pg[i]
#endif
uint8_t *(*t18_hole_new)(void);
void (*t18_hole_free)(void);
int t18_oom;
const uint8_t *t18_fblk[128];      /* guest flash 0x20000000 in 64 KB blocks, 0 = erased */
const uint32_t t18_zero_pg[T18_HOLE_PG / 4];   /* 1.6.8: also read by j_chk (CHK_HOLE) */
const uint8_t *t18_sram_rp(uint32_t o) {
    if (!t18_hole(o)) return t18_sram + o;
    const uint8_t *p = HPG((o - T18_HOLE_LO) / T18_HOLE_PG);
    return (p ? p : (const uint8_t *)t18_zero_pg) + (o & (T18_HOLE_PG - 1));
}
uint8_t *t18_sram_wp(uint32_t o, int make) {
    if (!t18_hole(o)) return t18_sram + o;
    uint32_t i = (o - T18_HOLE_LO) / T18_HOLE_PG;
    uint8_t *p = HPG(i);
    if (!p && make) {
        p = t18_hole_new ? t18_hole_new() : 0;
        if (!p) t18_oom = 1;
#ifdef T18_HOLE_IX
        else t18_hole_ix[i] = (uint8_t)((uint32_t)(p - t18_hole_base) >> T18_HOLE_SH);
#else
        else t18_hole_pg[i] = p;
#endif
    }
    return p ? p + (o & (T18_HOLE_PG - 1)) : 0;
}
uint32_t t18_sram_rd(uint32_t o, int size) {
    uint32_t v = 0;
    for (int i = 0; i < size; i++) v |= (uint32_t)*t18_sram_rp(o + (uint32_t)i) << (8 * i);
    return v;
}
void t18_sram_wr(uint32_t o, uint32_t v, int size) {
    for (int i = 0; i < size; i++) {
        uint8_t b = (uint8_t)(v >> (8 * i));
        uint8_t *p = t18_sram_wp(o + (uint32_t)i, b != 0);
        if (p) *p = b;
    }
}
void t18_sram_clear(void) {
    if (!T18_HOLE_N) { memset(t18_sram, 0, T18_SRAM_SIZE); return; }
    memset(t18_sram, 0, T18_HOLE_LO);
    memset(t18_sram + T18_HOLE_HI, 0, T18_SRAM_SIZE - T18_HOLE_HI);
#ifdef T18_HOLE_IX
    for (uint32_t i = 0; i < T18_HOLE_N; i++) t18_hole_ix[i] = 0;
#else
    for (uint32_t i = 0; i < T18_HOLE_N; i++) t18_hole_pg[i] = 0;
#endif
    if (t18_hole_free) t18_hole_free();
    t18_oom = 0;
}
static inline __attribute__((always_inline)) const uint8_t *mp_r(uint32_t a, uint32_t n) {
    uint32_t o = a - 0xF8000000u;
    if (o < T18_SRAM_SIZE - (n - 1)) {
        if (!t18_hole_n(o, n)) return t18_sram + o;
        return n <= 4 ? t18_sram_rp(o) : 0;          /* aligned: within one page */
    }
    o = a - 0x20000000u;
    if (o < 0x800000u && (o & 0xFFFFu) <= 0x10000u - n) { const uint8_t *b = t18_fblk[o >> 16]; if (b) return b + (o & 0xFFFFu); }
    return 0;
}
static void watch_log(uint32_t o);
static inline __attribute__((always_inline)) uint8_t *mp_w(arm7_t *c, uint32_t a, uint32_t n) {
    uint32_t o = a - 0xF8000000u;
    if (o >= T18_SRAM_SIZE - (n - 1)) return 0;
    if (t18_hole_n(o, n)) return 0;                  /* the slow path makes the page for a non-zero value */
    if (__builtin_expect(c->watch, 0)) {
#ifdef T18_MEMO
        if (c->watch == 2) { void mm_wlog(uint32_t o, uint32_t n); mm_wlog(o, n); } else
#endif
        watch_log(o);
    }
#ifdef T18_WMAP
    { extern uint8_t t18_wmap[512]; t18_wmap[o >> 8] = 1; }
#endif
    if (a + n > c->note_lo && a < c->note_hi && c->note_fn) c->note_fn(c->ctx, a);
#ifdef T18_JIT
    if (t18_jit_code_line(o)) t18_jit_written(c, a, n);
#endif
    return t18_sram + o;
}
#ifdef T18_ACNT
void t18_acnt(uint32_t a, uint32_t pc, int wr);
#define ACNT(a, w) do { if (((a) - 0xF8000000u >= T18_SRAM_SIZE || (a) - 0xF8000000u >= T18_ACNT_LIM) && (a) != c->last_pc) t18_acnt(a, c->last_pc, w); } while (0)
#else
#define ACNT(a, w) do { } while (0)
#endif
#ifdef T18_IDLE_MEMO
static void w_rlog(uint32_t a, uint32_t n, const uint8_t *m);
static void rm_add(uint32_t a, uint32_t n, uint32_t v);
#ifdef T18_MEMO
void mm_rlog(uint32_t a, uint32_t n, const uint8_t *m);
#define RLOG(c, a, n, m) do { if (__builtin_expect((c)->watch, 0)) { if ((c)->watch == 2) mm_rlog(a, n, m); else w_rlog(a, n, m); } } while (0)
#else
#define RLOG(c, a, n, m) do { if (__builtin_expect((c)->watch, 0)) w_rlog(a, n, m); } while (0)
#endif
#else
#define RLOG(c, a, n, m) do { } while (0)
#endif
static inline __attribute__((always_inline)) uint32_t rd32(arm7_t *c, uint32_t a) {
    ACNT(a, 0);
    const uint8_t *m = mp_r(a & ~3u, 4); uint32_t v;
    if (m) { RLOG(c, a & ~3u, 4, m); v = ld32(m); } else { v = c->rd(c->ctx, a & ~3u, 4); c->attn = c->irq_line | c->fiq_line | c->halted; }
    uint32_t rot = (a & 3) * 8;
    return rot ? (v >> rot) | (v << (32 - rot)) : v;
}
static inline __attribute__((always_inline)) uint32_t rd32a(arm7_t *c, uint32_t a) {
    const uint8_t *m = mp_r(a & ~3u, 4); uint32_t v;
    if (m) { RLOG(c, a & ~3u, 4, m); v = ld32(m); return v; }
    v = c->rd(c->ctx, a & ~3u, 4); c->attn = c->irq_line | c->fiq_line | c->halted; return v;
}
static inline __attribute__((always_inline)) uint32_t rd16(arm7_t *c, uint32_t a) {
    ACNT(a, 0);
    const uint8_t *m = mp_r(a & ~1u, 2);
    if (m) { RLOG(c, a & ~1u, 2, m); return ld16(m); }
    uint32_t v = c->rd(c->ctx, a & ~1u, 2) & 0xFFFF; c->attn = c->irq_line | c->fiq_line | c->halted; return v;
}
static inline __attribute__((always_inline)) uint32_t rd8(arm7_t *c, uint32_t a) {
    ACNT(a, 0);
    const uint8_t *m = mp_r(a, 1);
    if (m) { RLOG(c, a, 1, m); return *m; }
    uint32_t v = c->rd(c->ctx, a, 1) & 0xFF; c->attn = c->irq_line | c->fiq_line | c->halted; return v;
}
static inline __attribute__((always_inline)) void wr32(arm7_t *c, uint32_t a, uint32_t v) {
    ACNT(a, 1);
    a &= ~3u; uint8_t *m = mp_w(c, a, 4);
    if (m) { st32(m, v); return; }
    c->wr(c->ctx, a, v, 4); c->attn = c->irq_line | c->fiq_line | c->halted;
}
static inline __attribute__((always_inline)) void wr16(arm7_t *c, uint32_t a, uint32_t v) {
    ACNT(a, 1);
    a &= ~1u; uint8_t *m = mp_w(c, a, 2);
    if (m) { st16(m, v); return; }
    c->wr(c->ctx, a, v & 0xFFFF, 2); c->attn = c->irq_line | c->fiq_line | c->halted;
}
static inline __attribute__((always_inline)) void wr8(arm7_t *c, uint32_t a, uint32_t v) {
    ACNT(a, 1);
    uint8_t *m = mp_w(c, a, 1);
    if (m) { *m = (uint8_t)v; return; }
    c->wr(c->ctx, a, v & 0xFF, 1); c->attn = c->irq_line | c->fiq_line | c->halted;
}
/* block transfer straight into memory when the whole block is in SRAM or one flash block */
static inline __attribute__((always_inline)) uint8_t *blk_ptr(arm7_t *c, uint32_t a, uint32_t len, int wr) {
    if (a & 3) return 0;
    if (wr) {
        if (c->watch) return 0;
        uint32_t o = a - 0xF8000000u;
        if (o >= T18_SRAM_SIZE || T18_SRAM_SIZE - o < len || t18_hole_n(o, len)) return 0;
        if (c->note_hi > c->note_lo && a + len > c->note_lo && a < c->note_hi) return 0;
#ifdef T18_JIT
        if (t18_jit_code_range(o, len)) return 0;
#endif
        return t18_sram + o;
    }
    if (c->watch == 2) return 0;   /* (memo recording: every read through rd32a, logged) */
    return (uint8_t *)mp_r(a, len);
}
uint32_t arm7_read32(arm7_t *c, uint32_t a) { return rd32a(c, a); }
uint16_t arm7_read16(arm7_t *c, uint32_t a) { return (uint16_t)rd16(c, a); }
uint8_t arm7_read8(arm7_t *c, uint32_t a) { return (uint8_t)rd8(c, a); }
void arm7_write32(arm7_t *c, uint32_t a, uint32_t v) { wr32(c, a, v); }
void arm7_write16(arm7_t *c, uint32_t a, uint32_t v) { wr16(c, a, v); }
void arm7_write8(arm7_t *c, uint32_t a, uint8_t v) { wr8(c, a, v); }

/* ---- modes ---- */
static uint32_t *spsr_ptr(arm7_t *c, uint32_t mode) {
    switch (mode) {
    case M_FIQ: return &c->spsr_fiq;
    case M_IRQ: return &c->spsr_irq;
    case M_SVC: return &c->spsr_svc;
    case M_ABT: return &c->spsr_abt;
    case M_UND: return &c->spsr_und;
    default: return 0;
    }
}
static uint32_t *bank2(arm7_t *c, uint32_t mode) {
    switch (mode) {
    case M_IRQ: return c->bank_irq;
    case M_SVC: return c->bank_svc;
    case M_ABT: return c->bank_abt;
    case M_UND: return c->bank_und;
    default: return 0;
    }
}

void arm7_set_mode(arm7_t *c, uint32_t nm) {
    uint32_t om = c->cpsr & 0x1F;
    nm &= 0x1F;
    if (om == nm) return;
    /* store current */
    uint32_t *sp;
    if (om == M_FIQ) {
        for (int i = 0; i < 7; i++) c->bank_fiq[i] = c->r[8 + i];
    } else {
        for (int i = 0; i < 5; i++) c->bank_usr[i] = c->r[8 + i];
        uint32_t *b = bank2(c, om);
        if (b) { b[0] = c->r[13]; b[1] = c->r[14]; }
        else { c->bank_usr[5] = c->r[13]; c->bank_usr[6] = c->r[14]; }
    }
    if ((sp = spsr_ptr(c, om))) *sp = c->spsr;
    /* load new */
    if (nm == M_FIQ) {
        for (int i = 0; i < 7; i++) c->r[8 + i] = c->bank_fiq[i];
    } else {
        for (int i = 0; i < 5; i++) c->r[8 + i] = c->bank_usr[i];
        uint32_t *b = bank2(c, nm);
        if (b) { c->r[13] = b[0]; c->r[14] = b[1]; }
        else { c->r[13] = c->bank_usr[5]; c->r[14] = c->bank_usr[6]; }
    }
    if ((sp = spsr_ptr(c, nm))) c->spsr = *sp; else c->spsr = c->cpsr;
    c->cpsr = (c->cpsr & ~0x1Fu) | nm;
}

static inline void set_cpsr(arm7_t *c, uint32_t v) {
    arm7_set_mode(c, v & 0x1F);
    c->cpsr = v;
}

void arm7_reset(arm7_t *c, uint32_t pc) {
    c->cpsr = M_SVC | ARM7_I | ARM7_F;
    c->spsr = 0;
    c->r[15] = pc;
    c->halted = 0;
}

#ifdef T18_HLE_CHECK
extern uint32_t t18_exc_n;
#endif
void arm7_exception(arm7_t *c, uint32_t mode, uint32_t vec, uint32_t ret) {
    uint32_t old = c->cpsr;
#ifdef T18_HLE_CHECK
    t18_exc_n++;
#endif
    arm7_set_mode(c, mode);
    c->spsr = old;
    c->r[14] = ret;
    c->cpsr &= ~ARM7_T;
    c->cpsr |= ARM7_I;
    if (mode == M_FIQ) c->cpsr |= ARM7_F;
    c->r[15] = c->vector_base + vec;
}

/* ---- ALU helpers ---- */
#define GETC() ((c->cpsr >> 29) & 1)

static inline __attribute__((always_inline)) uint32_t shift_imm(arm7_t *c, uint32_t v, int type, int amt, int *carry) {
    switch (type) {
    case 0: /* LSL */
        if (amt == 0) { *carry = GETC(); return v; }
        *carry = (v >> (32 - amt)) & 1; return v << amt;
    case 1: /* LSR */
        if (amt == 0) { *carry = v >> 31; return 0; }
        *carry = (v >> (amt - 1)) & 1; return v >> amt;
    case 2: /* ASR */
        if (amt == 0) { *carry = v >> 31; return (uint32_t)((int32_t)v >> 31); }
        *carry = (v >> (amt - 1)) & 1; return (uint32_t)((int32_t)v >> amt);
    default: /* ROR / RRX */
        if (amt == 0) { *carry = v & 1; return (v >> 1) | ((uint32_t)GETC() << 31); }
        *carry = (v >> (amt - 1)) & 1; return (v >> amt) | (v << (32 - amt));
    }
}
static inline __attribute__((always_inline)) uint32_t shift_reg(arm7_t *c, uint32_t v, int type, uint32_t amt, int *carry) {
    amt &= 0xFF;
    if (amt == 0) { *carry = GETC(); return v; }
    switch (type) {
    case 0:
        if (amt < 32) { *carry = (v >> (32 - amt)) & 1; return v << amt; }
        *carry = amt == 32 ? (v & 1) : 0; return 0;
    case 1:
        if (amt < 32) { *carry = (v >> (amt - 1)) & 1; return v >> amt; }
        *carry = amt == 32 ? (v >> 31) : 0; return 0;
    case 2:
        if (amt < 32) { *carry = (v >> (amt - 1)) & 1; return (uint32_t)((int32_t)v >> amt); }
        *carry = v >> 31; return (uint32_t)((int32_t)v >> 31);
    default:
        amt &= 31;
        if (amt == 0) { *carry = v >> 31; return v; }
        *carry = (v >> (amt - 1)) & 1; return (v >> amt) | (v << (32 - amt));
    }
}

static inline __attribute__((always_inline)) void set_nz(arm7_t *c, uint32_t r) {
    c->cpsr = (c->cpsr & 0x3FFFFFFF) | (r & FLAG_N) | (r ? 0 : FLAG_Z);
}
static inline __attribute__((always_inline)) void set_nzc(arm7_t *c, uint32_t r, int carry) {
    c->cpsr = (c->cpsr & 0x1FFFFFFF) | (r & FLAG_N) | (r ? 0 : FLAG_Z) | ((uint32_t)carry << 29);
}
/* TamaNest 2026-11-26: carry without 64-bit sums (slow on the ESP32): a + b + cin carries out exactly when the 32-bit
 * result is below a, or equal to a with a carry in */
static inline __attribute__((always_inline)) uint32_t add_flags(arm7_t *c, uint32_t a, uint32_t b, uint32_t cin) {
    uint32_t res = a + b + cin;
    uint32_t cy = cin ? res <= a : res < a;
    uint32_t v = ((~(a ^ b)) & (a ^ res)) >> 31;
    c->cpsr = (c->cpsr & 0x0FFFFFFF) | (res & FLAG_N) | (res ? 0 : FLAG_Z) | (cy << 29) | (v << 28);
    return res;
}
static inline __attribute__((always_inline)) uint32_t sub_flags(arm7_t *c, uint32_t a, uint32_t b, uint32_t cin) {
    /* a - b - !cin, carry = no borrow */
    uint32_t nb = ~b, res = a + nb + cin;
    uint32_t cy = cin ? res <= a : res < a;
    uint32_t v = ((a ^ b) & (a ^ res)) >> 31;
    c->cpsr = (c->cpsr & 0x0FFFFFFF) | (res & FLAG_N) | (res ? 0 : FLAG_Z) | (cy << 29) | (v << 28);
    return res;
}

static inline __attribute__((always_inline)) void set_pc_arm(arm7_t *c, uint32_t v) { c->r[15] = v & ~3u; }

/* ---- ARM execution ---- */
static inline __attribute__((always_inline)) int exec_arm(arm7_t *c, uint32_t op) {   /* TamaNest: inline (a call costs a register-window spill deep in the stack) */
    uint32_t pc = c->r[15];           /* already advanced by 4: address of next insn */
    /* when reading r15 as operand: current insn + 8 = pc + 4 */
#define RREG(n) ((n) == 15 ? pc + 4 : c->r[n])
    uint32_t cond = op >> 28;
    if (cond != 14) {
        if (!((cond_table[c->cpsr >> 28] >> cond) & 1)) return 1;
    }

    switch ((op >> 25) & 7) {
    case 0:
    case 1: {
        /* BX */
        if ((op & 0x0FFFFFF0) == 0x012FFF10) {
            uint32_t t = c->r[op & 15];
            if (t & 1) { c->cpsr |= ARM7_T; c->r[15] = t & ~1u; }
            else { c->cpsr &= ~ARM7_T; c->r[15] = t & ~3u; }
            return 3;
        }
        if (!(op & (1u << 25)) && (op & 0x90) == 0x90) {
            /* multiply / swap / halfword */
            uint32_t sh = (op >> 5) & 3;
            if (sh == 0) {
                if ((op & 0x0FC000F0) == 0x00000090) { /* MUL/MLA */
                    int rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
                    uint32_t r = c->r[rm] * c->r[rs];
                    if (op & (1u << 21)) r += c->r[rn];
                    c->r[rd] = r;
                    if (op & (1u << 20)) set_nz(c, r);
                    return 3;
                }
                if ((op & 0x0F8000F0) == 0x00800090) { /* long mul */
                    int rdhi = (op >> 16) & 15, rdlo = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
                    uint64_t r;
                    if (op & (1u << 22)) r = (uint64_t)((int64_t)(int32_t)c->r[rm] * (int64_t)(int32_t)c->r[rs]);
                    else r = (uint64_t)c->r[rm] * c->r[rs];
                    if (op & (1u << 21)) r += ((uint64_t)c->r[rdhi] << 32) | c->r[rdlo];
                    c->r[rdlo] = (uint32_t)r; c->r[rdhi] = (uint32_t)(r >> 32);
                    if (op & (1u << 20)) c->cpsr = (c->cpsr & 0x3FFFFFFF) | ((uint32_t)(r >> 32) & FLAG_N) | (r ? 0 : FLAG_Z);
                    return 4;
                }
                if ((op & 0x0FB00FF0) == 0x01000090) { /* SWP */
                    int rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15;
                    uint32_t a = c->r[rn];
                    if (op & (1u << 22)) { uint32_t t = rd8(c, a); wr8(c, a, c->r[rm]); c->r[rd] = t; }
                    else { uint32_t t = rd32(c, a); wr32(c, a, c->r[rm]); c->r[rd] = t; }
                    return 4;
                }
                goto undef;
            }
            /* halfword transfers */
            {
                int p = (op >> 24) & 1, u = (op >> 23) & 1, i = (op >> 22) & 1, w = (op >> 21) & 1, l = (op >> 20) & 1;
                int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
                uint32_t off = i ? (((op >> 4) & 0xF0) | (op & 15)) : c->r[op & 15];
                uint32_t base = RREG(rn);
                uint32_t addr = p ? (u ? base + off : base - off) : base;
                uint32_t val = 0;
                if (l) {
                    if (sh == 1) val = rd16(c, addr);
                    else if (sh == 2) val = (uint32_t)(int32_t)(int8_t)rd8(c, addr);
                    else val = (uint32_t)(int32_t)(int16_t)rd16(c, addr);
                } else {
                    if (sh == 1) wr16(c, addr, rd == 15 ? pc + 8 : c->r[rd]);
                }
                if (!p) { addr = u ? base + off : base - off; c->r[rn] = addr; }
                else if (w) c->r[rn] = addr;
                if (l) { c->r[rd] = val; if (rd == 15) c->r[15] &= ~3u; }
                return l ? 3 : 2;
            }
        }
        /* MRS / MSR */
        if ((op & 0x0FBF0FFF) == 0x010F0000) {
            c->r[(op >> 12) & 15] = (op & (1u << 22)) ? c->spsr : c->cpsr;
            return 1;
        }
        if ((op & 0x0DB0F000) == 0x0120F000) {
            uint32_t v;
            if (op & (1u << 25)) { uint32_t imm = op & 0xFF, rot = ((op >> 8) & 15) * 2; v = rot ? (imm >> rot) | (imm << (32 - rot)) : imm; }
            else v = c->r[op & 15];
            uint32_t mask = 0;
            if (op & (1u << 16)) mask |= 0x000000FF;
            if (op & (1u << 17)) mask |= 0x0000FF00;
            if (op & (1u << 18)) mask |= 0x00FF0000;
            if (op & (1u << 19)) mask |= 0xFF000000;
            if (op & (1u << 22)) {
                if ((c->cpsr & 0x1F) != M_USR && (c->cpsr & 0x1F) != M_SYS)
                    c->spsr = (c->spsr & ~mask) | (v & mask);
            } else {
                if ((c->cpsr & 0x1F) == M_USR) mask &= 0xFF000000;
                set_cpsr(c, (c->cpsr & ~mask) | (v & mask));
            }
            return 1;
        }
        /* data processing */
        {
            int opc = (op >> 21) & 15, s = (op >> 20) & 1;
            int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
            uint32_t op2; int carry = GETC();
            int cyc = 1;
            uint32_t a;
            if (op & (1u << 25)) {
                uint32_t imm = op & 0xFF, rot = ((op >> 8) & 15) * 2;
                if (rot) { op2 = (imm >> rot) | (imm << (32 - rot)); carry = op2 >> 31; }
                else op2 = imm;
                a = RREG(rn);
            } else {
                int rm = op & 15, type = (op >> 5) & 3;
                if (op & 0x10) {
                    /* register shift: pc reads +12 */
                    uint32_t vm = rm == 15 ? pc + 8 : c->r[rm];
                    op2 = shift_reg(c, vm, type, c->r[(op >> 8) & 15], &carry);
                    a = rn == 15 ? pc + 8 : c->r[rn];
                    cyc = 2;
                } else {
                    op2 = shift_imm(c, RREG(rm), type, (op >> 7) & 31, &carry);
                    a = RREG(rn);
                }
            }
            uint32_t res = 0;
            int wb = 1;
            switch (opc) {
            case 0: res = a & op2; if (s) set_nzc(c, res, carry); break;
            case 1: res = a ^ op2; if (s) set_nzc(c, res, carry); break;
            case 2: res = s ? sub_flags(c, a, op2, 1) : a - op2; break;
            case 3: res = s ? sub_flags(c, op2, a, 1) : op2 - a; break;
            case 4: res = s ? add_flags(c, a, op2, 0) : a + op2; break;
            case 5: res = s ? add_flags(c, a, op2, GETC()) : a + op2 + GETC(); break;
            case 6: res = s ? sub_flags(c, a, op2, GETC()) : a - op2 - !GETC(); break;
            case 7: res = s ? sub_flags(c, op2, a, GETC()) : op2 - a - !GETC(); break;
            case 8: res = a & op2; set_nzc(c, res, carry); wb = 0; break;
            case 9: res = a ^ op2; set_nzc(c, res, carry); wb = 0; break;
            case 10: sub_flags(c, a, op2, 1); wb = 0; break;
            case 11: add_flags(c, a, op2, 0); wb = 0; break;
            case 12: res = a | op2; if (s) set_nzc(c, res, carry); break;
            case 13: res = op2; if (s) set_nzc(c, res, carry); break;
            case 14: res = a & ~op2; if (s) set_nzc(c, res, carry); break;
            case 15: res = ~op2; if (s) set_nzc(c, res, carry); break;
            }
            if (wb) {
                c->r[rd] = res;
                if (rd == 15) {
                    if (s) {
                        uint32_t sp = c->spsr;
                        set_cpsr(c, sp);
                        c->r[15] = (c->cpsr & ARM7_T) ? (res & ~1u) : (res & ~3u);
                    } else c->r[15] = res & ~3u;
                    return cyc + 2;
                }
            } else if (rd == 15 && s) {
                /* TSTP etc. (legacy) - restore cpsr */
                set_cpsr(c, c->spsr);
            }
            return cyc;
        }
    }
    case 2:
    case 3: {
        /* single data transfer */
        if ((op & (1u << 25)) && (op & 0x10)) goto undef;
        int p = (op >> 24) & 1, u = (op >> 23) & 1, b = (op >> 22) & 1, w = (op >> 21) & 1, l = (op >> 20) & 1;
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        uint32_t off;
        if (op & (1u << 25)) { int cy; off = shift_imm(c, c->r[op & 15], (op >> 5) & 3, (op >> 7) & 31, &cy); }
        else off = op & 0xFFF;
        uint32_t base = RREG(rn);
        uint32_t addr = p ? (u ? base + off : base - off) : base;
        uint32_t val = 0;
        if (l) val = b ? rd8(c, addr) : rd32(c, addr);
        else {
            uint32_t sv = rd == 15 ? pc + 8 : c->r[rd];
            if (b) wr8(c, addr, sv); else wr32(c, addr, sv);
        }
        if (!p) c->r[rn] = u ? base + off : base - off;
        else if (w) c->r[rn] = addr;
        if (l) {
            c->r[rd] = val;
            if (rd == 15) {
                /* ARMv4T: LDR pc does not interwork; bit0 ignored */
                c->r[15] = val & ~3u;
                return 5;
            }
            return 3;
        }
        return 2;
    }
    case 4: {
        /* block transfer */
        int p = (op >> 24) & 1, u = (op >> 23) & 1, s = (op >> 22) & 1, w = (op >> 21) & 1, l = (op >> 20) & 1;
        int rn = (op >> 16) & 15;
        uint32_t list = op & 0xFFFF;
        int n = __builtin_popcount(list);
        uint32_t base = c->r[rn];
        uint32_t start;
        if (n == 0) { list = 0x8000; n = 16; } /* ARMv4 quirk: transfers r15, base += 0x40 */
        if (u) start = p ? base + 4 : base;
        else start = p ? base - 4 * n : base - 4 * n + 4;
        uint32_t newbase = u ? base + 4 * n : base - 4 * n;
        int usermode = s && !(l && (list & 0x8000));
        uint32_t oldmode = c->cpsr & 0x1F;
        if (usermode) arm7_set_mode(c, M_SYS);
        uint32_t a = start;
        if (l) {
            if (w) c->r[rn] = newbase;
            for (int i = 0; i < 16; i++) if (list & (1u << i)) {
                uint32_t v = rd32a(c, a); a += 4;
                c->r[i] = v;
            }
            if (usermode) { arm7_set_mode(c, oldmode); }
            if (list & 0x8000) {
                if (s) {
                    set_cpsr(c, c->spsr);
                    c->r[15] &= (c->cpsr & ARM7_T) ? ~1u : ~3u;
                } else c->r[15] &= ~3u;
            }
        } else {
            int first = 1;
            for (int i = 0; i < 16; i++) if (list & (1u << i)) {
                uint32_t v = i == 15 ? pc + 8 : c->r[i];
                if (i == rn && !first) v = newbase;
                wr32(c, a, v); a += 4;
                first = 0;
            }
            if (usermode) arm7_set_mode(c, oldmode);
            if (w) c->r[rn] = newbase;
        }
        return n + 2;
    }
    case 5: {
        int32_t off = (int32_t)(op << 8) >> 6;
        if (op & (1u << 24)) c->r[14] = pc;
        c->r[15] = pc + 4 + off;
        return 3;
    }
    case 6:
        goto undef; /* coprocessor transfer */
    case 7:
        if (op & (1u << 24)) {
            arm7_exception(c, M_SVC, 0x08, pc);
            return 3;
        }
        goto undef;
    }
undef:
    arm7_exception(c, M_UND, 0x04, pc);
    c->fault++;
    return 3;
#undef RREG
}

/* ---- Thumb execution ---- */
#ifdef T18_RAW_LABEL
uint32_t t18_raw_pc = 1u;
volatile uint32_t t18_raw_n, t18_raw_lo, t18_raw_hi;
uint16_t t18_raw_v[4];
static __attribute__((noinline)) void raw_note(uint32_t a, uint32_t v)
{
    if (!t18_raw_n || a < t18_raw_lo) t18_raw_lo = a;
    if (!t18_raw_n || a > t18_raw_hi) t18_raw_hi = a;
    v &= 0xFFFFu;
    int k = 0;
    while (k < 4 && t18_raw_v[k] && t18_raw_v[k] != v) k++;
    if (k < 4) t18_raw_v[k] = (uint16_t)v; else t18_raw_v[t18_raw_n & 3u] = (uint16_t)v;
    t18_raw_n++;
}
#endif
static inline __attribute__((always_inline)) int exec_thumb(arm7_t *c, uint32_t op) {
    uint32_t pc = c->r[15]; /* next insn address; reading pc gives pc+2 */
    switch (op >> 11) {
    case 0: case 1: case 2: { /* shift imm */
        int rd = op & 7, rs = (op >> 3) & 7, amt = (op >> 6) & 31, carry;
        uint32_t r = shift_imm(c, c->r[rs], op >> 11, amt, &carry);
        c->r[rd] = r; set_nzc(c, r, carry);
        return 1;
    }
    case 3: { /* add/sub */
        int rd = op & 7, rs = (op >> 3) & 7;
        uint32_t v = (op & (1u << 10)) ? ((op >> 6) & 7) : c->r[(op >> 6) & 7];
        if (op & (1u << 9)) c->r[rd] = sub_flags(c, c->r[rs], v, 1);
        else c->r[rd] = add_flags(c, c->r[rs], v, 0);
        return 1;
    }
    case 4: { int rd = (op >> 8) & 7; c->r[rd] = op & 0xFF; set_nz(c, c->r[rd]); return 1; }
    case 5: { int rd = (op >> 8) & 7; sub_flags(c, c->r[rd], op & 0xFF, 1); return 1; }
    case 6: { int rd = (op >> 8) & 7; c->r[rd] = add_flags(c, c->r[rd], op & 0xFF, 0); return 1; }
    case 7: { int rd = (op >> 8) & 7; c->r[rd] = sub_flags(c, c->r[rd], op & 0xFF, 1); return 1; }
    case 8: {
        if (!(op & (1u << 10))) { /* ALU ops */
            int rd = op & 7, rs = (op >> 3) & 7, carry;
            uint32_t a = c->r[rd], b = c->r[rs], r;
            switch ((op >> 6) & 15) {
            case 0: r = a & b; c->r[rd] = r; set_nz(c, r); break;
            case 1: r = a ^ b; c->r[rd] = r; set_nz(c, r); break;
            case 2: r = shift_reg(c, a, 0, b, &carry); c->r[rd] = r; set_nzc(c, r, carry); return 2;
            case 3: r = shift_reg(c, a, 1, b, &carry); c->r[rd] = r; set_nzc(c, r, carry); return 2;
            case 4: r = shift_reg(c, a, 2, b, &carry); c->r[rd] = r; set_nzc(c, r, carry); return 2;
            case 5: c->r[rd] = add_flags(c, a, b, GETC()); break;
            case 6: c->r[rd] = sub_flags(c, a, b, GETC()); break;
            case 7: r = shift_reg(c, a, 3, b, &carry); c->r[rd] = r; set_nzc(c, r, carry); return 2;
            case 8: set_nz(c, a & b); break;
            case 9: c->r[rd] = sub_flags(c, 0, b, 1); break;
            case 10: sub_flags(c, a, b, 1); break;
            case 11: add_flags(c, a, b, 0); break;
            case 12: r = a | b; c->r[rd] = r; set_nz(c, r); break;
            case 13: r = a * b; c->r[rd] = r; set_nz(c, r); return 3;
            case 14: r = a & ~b; c->r[rd] = r; set_nz(c, r); break;
            case 15: r = ~b; c->r[rd] = r; set_nz(c, r); break;
            }
            return 1;
        }
        if (!(op & (1u << 9)) || 1) {
            int sub = (op >> 8) & 3;
            if (op & (1u << 11)) break;
            if ((op >> 10) == 0x11) {
                /* hi register ops / BX */
                int rd = (op & 7) | ((op >> 4) & 8), rs = ((op >> 3) & 15);
                uint32_t vs = rs == 15 ? pc + 2 : c->r[rs];
                switch (sub) {
                case 0: {
                    uint32_t vd = rd == 15 ? pc + 2 : c->r[rd];
                    c->r[rd] = vd + vs;
                    if (rd == 15) { c->r[15] &= ~1u; return 3; }
                    return 1;
                }
                case 1: { uint32_t vd = rd == 15 ? pc + 2 : c->r[rd]; sub_flags(c, vd, vs, 1); return 1; }
                case 2:
                    c->r[rd] = vs;
                    if (rd == 15) { c->r[15] &= ~1u; return 3; }
                    return 1;
                case 3:
                    if (op & 0x80) c->r[14] = pc | 1; /* BLX (v5) - harmless */
                    if (vs & 1) c->r[15] = vs & ~1u;
                    else { c->cpsr &= ~ARM7_T; c->r[15] = vs & ~3u; }
                    return 3;
                }
            }
        }
        break;
    }
    case 9: { /* ldr pc-relative */
        int rd = (op >> 8) & 7;
        c->r[rd] = rd32a(c, ((pc + 2) & ~3u) + (op & 0xFF) * 4);
        return 3;
    }
    case 10: case 11: {
        int rd = op & 7, rb = (op >> 3) & 7, ro = (op >> 6) & 7;
        uint32_t a = c->r[rb] + c->r[ro];
        switch ((op >> 9) & 7) {
        case 0: wr32(c, a, c->r[rd]); return 2;
        case 1: wr16(c, a, c->r[rd]); return 2;
        case 2: wr8(c, a, c->r[rd]); return 2;
        case 3: c->r[rd] = (uint32_t)(int32_t)(int8_t)rd8(c, a); return 3;
        case 4: c->r[rd] = rd32(c, a); return 3;
        case 5: c->r[rd] = rd16(c, a); return 3;
        case 6: c->r[rd] = rd8(c, a); return 3;
        case 7: c->r[rd] = (uint32_t)(int32_t)(int16_t)rd16(c, a); return 3;
        }
        break;
    }
    case 12: { int rd = op & 7, rb = (op >> 3) & 7; wr32(c, c->r[rb] + ((op >> 6) & 31) * 4, c->r[rd]); return 2; }
    case 13: { int rd = op & 7, rb = (op >> 3) & 7; c->r[rd] = rd32(c, c->r[rb] + ((op >> 6) & 31) * 4); return 3; }
    case 14: { int rd = op & 7, rb = (op >> 3) & 7; wr8(c, c->r[rb] + ((op >> 6) & 31), c->r[rd]); return 2; }
    case 15: { int rd = op & 7, rb = (op >> 3) & 7; c->r[rd] = rd8(c, c->r[rb] + ((op >> 6) & 31)); return 3; }
    case 16: { int rd = op & 7, rb = (op >> 3) & 7;
#ifdef T18_RAW_LABEL
        if (c->r[15] == t18_raw_pc + 2u) raw_note(c->r[rb] + ((op >> 6) & 31) * 2, c->r[rd]);
#endif
        wr16(c, c->r[rb] + ((op >> 6) & 31) * 2, c->r[rd]); return 2; }
    case 17: { int rd = op & 7, rb = (op >> 3) & 7; c->r[rd] = rd16(c, c->r[rb] + ((op >> 6) & 31) * 2); return 3; }
    case 18: { int rd = (op >> 8) & 7; wr32(c, c->r[13] + (op & 0xFF) * 4, c->r[rd]); return 2; }
    case 19: { int rd = (op >> 8) & 7; c->r[rd] = rd32(c, c->r[13] + (op & 0xFF) * 4); return 3; }
    case 20: { int rd = (op >> 8) & 7; c->r[rd] = ((pc + 2) & ~3u) + (op & 0xFF) * 4; return 1; }
    case 21: { int rd = (op >> 8) & 7; c->r[rd] = c->r[13] + (op & 0xFF) * 4; return 1; }
    case 22: case 23: {
        if ((op & 0xFF00) == 0xB000) {
            uint32_t v = (op & 0x7F) * 4;
            if (op & 0x80) c->r[13] -= v; else c->r[13] += v;
            return 1;
        }
        if ((op & 0xF600) == 0xB400) {
            int l = (op >> 11) & 1, rbit = (op >> 8) & 1;
            uint32_t list = op & 0xFF;
            int n = __builtin_popcount(list) + rbit;
            if (!l) {
                uint32_t a = c->r[13] - 4 * n;
                c->r[13] = a;
                uint8_t *m = blk_ptr(c, a, 4u * n, 1);
                if (m) {
                    for (uint32_t b = list; b; b &= b - 1) { st32(m, c->r[__builtin_ctz(b)]); m += 4; }
                    if (rbit) st32(m, c->r[14]);
                } else {
                    for (int i = 0; i < 8; i++) if (list & (1u << i)) { wr32(c, a, c->r[i]); a += 4; }
                    if (rbit) wr32(c, a, c->r[14]);
                }
            } else {
                uint32_t a = c->r[13];
                const uint8_t *m = blk_ptr(c, a, 4u * n, 0);
                if (m) {
                    for (uint32_t b = list; b; b &= b - 1) { c->r[__builtin_ctz(b)] = ld32(m); m += 4; }
                    a += 4u * (n - rbit);
                    if (rbit) { uint32_t v = ld32(m); c->r[15] = v & ~1u; a += 4; }
                } else {
                    for (int i = 0; i < 8; i++) if (list & (1u << i)) { c->r[i] = rd32a(c, a); a += 4; }
                    if (rbit) { c->r[15] = rd32a(c, a) & ~1u; a += 4; }
                }
                c->r[13] = a;
            }
            return n + 2;
        }
        break;
    }
    case 24: case 25: {
        int rb = (op >> 8) & 7, l = (op >> 11) & 1;
        uint32_t list = op & 0xFF;
        uint32_t a = c->r[rb];
        if (!list) { /* v4 quirk */
            if (l) c->r[15] = rd32a(c, a) & ~1u; else wr32(c, a, pc + 4);
            c->r[rb] = a + 0x40; return 3;
        }
        int n = __builtin_popcount(list);
        uint8_t *m;
        if (!(list & (1u << rb)) && (m = blk_ptr(c, a, 4u * n, !l)) != 0) {   /* PiEmu: direkt */
            if (l) for (uint32_t b = list; b; b &= b - 1) { c->r[__builtin_ctz(b)] = ld32(m); m += 4; }
            else for (uint32_t b = list; b; b &= b - 1) { st32(m, c->r[__builtin_ctz(b)]); m += 4; }
            c->r[rb] = a + 4u * n;
            return n + 2;
        }
        if (l) {
            for (int i = 0; i < 8; i++) if (list & (1u << i)) { c->r[i] = rd32a(c, a); a += 4; }
            if (!(list & (1u << rb))) c->r[rb] = a;
        } else {
            uint32_t nb = a + 4 * n; int first = 1;
            for (int i = 0; i < 8; i++) if (list & (1u << i)) {
                wr32(c, a, (i == rb && !first) ? nb : c->r[i]); a += 4; first = 0;
            }
            c->r[rb] = a;
        }
        return n + 2;
    }
    case 26: case 27: {
        uint32_t cond = (op >> 8) & 15;
        if (cond == 15) { arm7_exception(c, M_SVC, 0x08, pc); return 3; }
        if (cond == 14) break;
        if ((cond_table[c->cpsr >> 28] >> cond) & 1) {
            int32_t off = (int32_t)(int8_t)(op & 0xFF) * 2;
            c->r[15] = pc + 2 + off;
            return 3;
        }
        return 1;
    }
    case 28: {
        int32_t off = ((int32_t)(op << 21) >> 20);
        c->r[15] = pc + 2 + off;
        return 3;
    }
    case 29: break;
    case 30: {
        int32_t off = ((int32_t)(op << 21) >> 9);
        c->r[14] = pc + 2 + off;
        return 1;
    }
    case 31: {
        uint32_t t = c->r[14] + ((op & 0x7FF) << 1);
        c->r[14] = pc | 1;
        c->r[15] = t & ~1u;
        return 3;
    }
    }
    arm7_exception(c, M_UND, 0x04, pc);
    c->fault++;
    return 3;
}



#ifdef T18_LEAF
/* TamaNest 2026-11-29: two small Thumb routines the firmware's main loop calls ~30,000 / ~13,000 times a second while it
 * polls (half of all instructions then), done natively with exactly the firmware's results, registers, flags, stack
 * words and cycles. Found by their code (all TG18 firmwares seen have them); 0 = not found.
 *   getbit(n): byte[base + off + n / 8] >> (n & 7) & 1 for n <= 29, else 0
 *   cmp4(p):   0 when the 4 bytes at p equal the 4 at base + off, else 1 */
uint32_t t18_lf_gb, t18_lf_gb_base, t18_lf_gb_off, t18_lf_c4, t18_lf_c4_base, t18_lf_c4_off;
static const uint16_t LF_GB[23] = { 0xb510, 0x0002, 0x2000, 0x2a1d, 0xd80e, 0x17d3, 0x2407, 0x4023, 0x189b, 0x10db, 0x4900, 0x18cb,
                                    0x4900, 0x468c, 0x4463, 0x781b, 0x4022, 0x4113, 0x3001, 0x4018, 0xbc10, 0xbc02, 0x4708 };
static const uint16_t LF_C4[22] = { 0xb510, 0x7802, 0x4b00, 0x4900, 0x5ccb, 0x429a, 0xd10f, 0x2300, 0x000c, 0x18c2, 0x7851, 0x4a00,
                                    0x189a, 0x5ca2, 0x4291, 0xd108, 0x3301, 0x2b03, 0xd1f5, 0x2000, 0xbc10, 0xbc02 };
static int lf_match(const uint8_t *p, const uint16_t *pat, int n)
{
    for (int i = 0; i < n; i++) {
        uint32_t h = (uint32_t)p[2 * i] | (uint32_t)p[2 * i + 1] << 8, q = pat[i];
        if ((q & 0xF800u) == 0x4800u ? (h & 0xFF00u) != q : h != q) return 0;   /* ldr rd,[pc,#x]: any x */
    }
    return 1;
}
static uint32_t lf_lit(const uint8_t *blk, uint32_t o)   /* the literal an "ldr rd,[pc,#x]" at block offset o loads */
{
    uint32_t h = (uint32_t)blk[o] | (uint32_t)blk[o + 1] << 8, a = ((o + 4u) & ~3u) + (h & 0xFFu) * 4u;
    return a + 4u <= 0x10000u ? (uint32_t)blk[a] | (uint32_t)blk[a + 1] << 8 | (uint32_t)blk[a + 2] << 16 | (uint32_t)blk[a + 3] << 24 : 0;
}
uint32_t t18_ah_dis, t18_ah_res;   /* the ARM interrupt-off / interrupt-restore helpers (ah_native) */
void t18_leaf_find(void)
{
    t18_lf_gb = t18_lf_c4 = 0;
    {   /* mrs r0,cpsr; orr r1,r0,#0xc0; msr cpsr_c,r1; mrs r1,cpsr; and r1,r1,#0xc0; cmp r1,#0xc0; bne -8; bx lr;
         * msr cpsr_c,r0; bx lr (Magic EN 0x201a89b8 / 0x201a89d8); only when exactly one place matches */
        static const uint32_t A[10] = { 0xe10f0000, 0xe38010c0, 0xe121f001, 0xe10f1000, 0xe20110c0, 0xe35100c0, 0x1afffff8, 0xe12fff1e, 0xe121f000, 0xe12fff1e };
        uint32_t found = 0; int n = 0;
        for (uint32_t b = 0; b < 128 && n < 2; b++) {
            const uint8_t *k = t18_fblk[b];
            if (!k) continue;
            for (uint32_t o = 0; o + 40u <= 0x10000u && n < 2; o += 4) {
                if (ld32(k + o) != A[0]) continue;
                int ok = 1; for (int i = 1; i < 10 && ok; i++) if (ld32(k + o + 4u * i) != A[i]) ok = 0;
                if (ok) { found = 0x20000000u + (b << 16) + o; n++; }
            }
        }
        t18_ah_dis = n == 1 ? found : 0; t18_ah_res = n == 1 ? found + 0x20u : 0;
    }
#ifdef T18_MEMO
    {   /* the game's polling routine (see PASS MEMO): push {r4,lr}; bl ..; ldr r3,=..; ldrb r3,[r3]; cmp r3,#3; beq;
         * movs r0,#0; cmp r3,#0; beq; pop {r4}; pop {r1}; bx r1; movs r0,#2 (Magic EN 0x2012cf14, Fairy 0x2012b504,
         * Wondergarden 0x2012d320); only when exactly one place matches */
        extern uint32_t t18_memo_pc; extern void t18_memo_reset(void);
        static const uint16_t P[10] = { 0x781b, 0x2b03, 0xd005, 0x2000, 0x2b00, 0xd010, 0xbc10, 0xbc02, 0x4708, 0x2002 };
        uint32_t found = 0; int n = 0;
        for (uint32_t b = 0; b < 128 && n < 2; b++) {
            const uint8_t *k = t18_fblk[b];
            if (!k) continue;
            for (uint32_t o = 0; o + 32u <= 0x10000u && n < 2; o += 2) {
                if (k[o] != 0x10 || k[o + 1] != 0xb5) continue;
                uint16_t h1 = ld16(k + o + 2), h2 = ld16(k + o + 4), h3 = ld16(k + o + 6);
                if (h1 < 0xf000 || h1 >= 0xf800 || h2 < 0xf800 || (h3 >> 8) != 0x4b) continue;
                int ok = 1; for (int i = 0; i < 10 && ok; i++) if (ld16(k + o + 8 + 2 * i) != P[i]) ok = 0;
                if (ok) { found = 0x20000000u + (b << 16) + o; n++; }
            }
        }
        { extern int t18_memo_off; t18_memo_pc = n == 1 && !t18_memo_off ? found : 0; } t18_memo_reset();
    }
#endif
    for (uint32_t b = 0; b < 128; b++) {
        const uint8_t *k = t18_fblk[b];
        if (!k) continue;
        for (uint32_t o = 0; o + 64u <= 0x10000u; o += 2) {
            if (k[o] != 0x10 || k[o + 1] != 0xb5) continue;   /* push {r4,lr} */
            if (!t18_lf_gb && lf_match(k + o, LF_GB, 23)) {
                uint32_t base = lf_lit(k, o + 20), off = lf_lit(k, o + 24);
                if (base - 0xF8000000u < T18_SRAM_SIZE - 0x1000u && off < 0x1000u) { t18_lf_gb = 0x20000000u + (b << 16) + o; t18_lf_gb_base = base; t18_lf_gb_off = off; }
            }
            if (!t18_lf_c4 && lf_match(k + o, LF_C4, 22)) {
                uint32_t off = lf_lit(k, o + 4), base = lf_lit(k, o + 6), off1 = lf_lit(k, o + 22);
                if (base - 0xF8000000u < T18_SRAM_SIZE - 0x1000u && off < 0x1000u && off1 == off + 1u) { t18_lf_c4 = 0x20000000u + (b << 16) + o; t18_lf_c4_base = base; t18_lf_c4_off = off; }
            }
        }
    }
}
#endif
#ifdef T18_THUMB_FAST
/* TamaNest 2026-11-26: Thumb instructions back to back with the state in host registers (pc, flags, cycles), the
 * code fetched through a pointer to the current code area, guest memory reached directly for RAM and flash. The
 * semantics and cycle counts are exec_thumb's, instruction by instruction; anything unusual (I/O, multiple
 * transfers, software interrupts, pc as an operand) goes to exec_thumb itself with the state written back first.
 * Returns when the cycles reach lim, a device asked for attention, the pc reaches hpc / ipc / ppc, or the CPU left
 * Thumb state (the same stops as the loop in arm7_run). At least one instruction runs. */
static inline __attribute__((always_inline)) const uint8_t *tf_rd(uint32_t a, uint32_t n)
{
    uint32_t o = a - 0xF8000000u;
    if (o < T18_SRAM_SIZE - (n - 1)) return t18_sram + o;
    o = a - 0x20000000u;
    if (o < 0x800000u && (o & 0xFFFFu) <= 0x10000u - n) { const uint8_t *b = t18_fblk[o >> 16]; if (b) return b + (o & 0xFFFFu); }
    return 0;
}
static inline __attribute__((always_inline)) uint8_t *tf_wr(arm7_t *c, uint32_t a, uint32_t n)
{
    uint32_t o = a - 0xF8000000u;
    if (o >= T18_SRAM_SIZE - (n - 1)) return 0;
    if (a + n > c->note_lo && a < c->note_hi && c->note_fn) c->note_fn(c->ctx, a);
    return t18_sram + o;
}
#define TF_NZ(r) (cpsr = (cpsr & 0x3FFFFFFFu) | ((r) & FLAG_N) | ((r) ? 0u : FLAG_Z))
#define TF_NZC(r, cy) (cpsr = (cpsr & 0x1FFFFFFFu) | ((r) & FLAG_N) | ((r) ? 0u : FLAG_Z) | ((uint32_t)(cy) << 29))
#define TF_C() ((cpsr >> 29) & 1u)
static inline __attribute__((always_inline)) uint32_t tf_add(uint32_t *ps, uint32_t a, uint32_t b, uint32_t cin)
{
    uint32_t res = a + b + cin, cy = cin ? res <= a : res < a, v = ((~(a ^ b)) & (a ^ res)) >> 31;
    *ps = (*ps & 0x0FFFFFFFu) | (res & FLAG_N) | (res ? 0u : FLAG_Z) | (cy << 29) | (v << 28);
    return res;
}
static inline __attribute__((always_inline)) uint32_t tf_sub(uint32_t *ps, uint32_t a, uint32_t b, uint32_t cin)
{
    uint32_t nb = ~b, res = a + nb + cin, cy = cin ? res <= a : res < a, v = ((a ^ b) & (a ^ res)) >> 31;
    *ps = (*ps & 0x0FFFFFFFu) | (res & FLAG_N) | (res ? 0u : FLAG_Z) | (cy << 29) | (v << 28);
    return res;
}
/* the next of the stop addresses (hpc, ipc, ppc) the straight-line code would reach from pc (none: 0xFFFFFFFF) */
static inline __attribute__((always_inline)) uint32_t tf_next_stop(uint32_t pc, uint32_t hpc, uint32_t ipc, uint32_t ppc)
{
    uint32_t s = 0xFFFFFFFFu;
    if (hpc > pc && hpc < s) s = hpc;
    if (ipc > pc && ipc < s) s = ipc;
    if (ppc > pc && ppc < s) s = ppc;
    return s;
}
/* v3 (2026-11-26): lazy flags and few live values (Xtensa: 16 visible registers, spills cost every pass).
 * Flags: fnz holds a value whose sign is N and which is 0 when Z (N and Z both set cannot be held: then exec_thumb
 * runs until they change), fc = C, fv = V. Time counts guest cycles (the cycle multiplier only changes in the slow
 * paths). The code area is one 64 KB page (pc >> 16) of RAM or flash. */
typedef struct { uint64_t lim, base; uint32_t hpc, ipc, ppc, mult; int32_t left0; uint32_t nlo, nhi; } tf_st;
#define TF_NOTE(a, sz) ((a) + (sz) > st.nlo && (a) < st.nhi)   /* the store touches the picture notice range */
static inline __attribute__((always_inline)) uint32_t tf_nib(uint32_t fnz, uint32_t fc, uint32_t fv)
{
    return ((fnz >> 28) & 8u) | (fnz ? 0u : 4u) | (fc << 1) | fv;
}
/* 2026-12-03: the game's ARM "interrupts off" / "interrupts back" helpers called from Thumb through "bx r3" (~8000 times a
 * second each; every call left the Thumb loop twice and ran msr in the interpreter). Done here without leaving Thumb:
 * exactly what the 8 / 2 ARM instructions do (cycles 10 / 4, measured), back at lr. Not here: lr not Thumb, too few
 * cycles left, a stop address inside, "back" changing the mode or unmasking a pending interrupt (the interpreter takes it
 * right after the msr). t = the ARM address; flags lazy (fnz/fc/fv). */
#ifdef T18_LEAF
extern uint32_t t18_ah_dis, t18_ah_res;
#else
uint32_t t18_ah_dis, t18_ah_res;   /* (found with the leaf routines) */
#endif
static inline int ah_native(arm7_t *c, uint32_t t, int32_t left, uint32_t s0, uint32_t s1, uint32_t s2,
                            uint32_t *fnz, uint32_t *fc, uint32_t *fv, uint32_t *npc, uint32_t *cyc)
{
    uint32_t *R = c->r;
    if (!t || (t != t18_ah_dis && t != t18_ah_res) || !(R[14] & 1u)) return 0;
    if (s0 - t18_ah_dis < 0x28u || s1 - t18_ah_dis < 0x28u || s2 - t18_ah_dis < 0x28u) return 0;
    if (t == t18_ah_dis) {
        if (left < 10) return 0;
        uint32_t nz = *fnz, nib = (nz == 0 ? 4u : 0u) | ((nz & 0x80000000u) ? 8u : 0u) | ((*fc & 1u) << 1) | (*fv & 1u);
        R[0] = (c->cpsr & 0x0FFFFFFFu & ~(uint32_t)ARM7_T) | (nib << 28);
        R[1] = 0xC0u;
        c->cpsr |= 0xC0u;                                  /* I, F (T: back in Thumb after bx lr) */
        *fnz = 0; *fc = 1; *fv = 0;                         /* cmp r1,#0xc0: Z, C */
        *npc = R[14] & ~1u; *cyc = 10; return 1;
    }
    if (left < 4) return 0;
    uint32_t nc = R[0] & 0xFFu;
    if ((nc & 0x1Fu) != (c->cpsr & 0x1Fu)) return 0;
    if ((!(nc & 0x80u) && c->irq_line) || (!(nc & 0x40u) && c->fiq_line)) return 0;
    c->cpsr = (c->cpsr & ~0xC0u) | (nc & 0xC0u);
    *npc = R[14] & ~1u; *cyc = 4; return 1;
}
#ifdef T18_MEMO
/* 2026-12-03: PASS MEMO. The game's polling routine (t18_memo_pc, Magic EN 0x2012cf14: ~3500 instructions, ~1000 times a
 * second, 57% of everything the owner's pet scenes run) normally changes nothing new: same inputs, same writes. One pass is
 * recorded (single steps, every value read, every byte written, the code ranges run, the result registers and cycles);
 * at the next entry with the same registers and flags, the same values to read, no interrupt pending, enough cycles before
 * the next event and no stop address inside, the recorded result is applied instead of running it. Exact by construction
 * (reads are checked against memory before the pass: stricter than needed, never wrong). */
int arm7_step(arm7_t *c);
extern uint32_t t18_flash_gen;
#define MEMO_NOT(pc) ((pc) != t18_memo_pc)   /* (no links / dispatch into the polling routine: C checks the memo there) */
#define MM_R 768
#define MM_W 1024
#define MM_PR 96
int t18_memo_off;
uint32_t t18_memo_pc, t18_mm_hit, t18_mm_miss[8], t18_mm_rec, t18_mm_recfail[8];
static int mm_valid, mm_want, mm_cool, mm_over, mm_bad;
static uint32_t mm_r_in[15], mm_cpsr_in, mm_mult, mm_fgen, mm_ret;
static uint32_t *mm_ra, *mm_rv; static uint8_t *mm_rn; static int mm_nr;   /* (PSRAM: the internal RAM is for translated code) */
static uint32_t *mm_wo; static uint8_t *mm_wv; static int mm_nw;
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define MM_ALLOC(n) heap_caps_malloc(n, MALLOC_CAP_SPIRAM)
#else
#include <stdlib.h>
#define MM_ALLOC(n) malloc(n)
#endif
static uint32_t mm_r_out[15], mm_cpsr_out, mm_gcyc;
static uint32_t mm_plo[MM_PR], mm_phi[MM_PR]; static int mm_np;
static arm7_rd_fn mm_rd0; static arm7_wr_fn mm_wr0; static arm7_t *mm_c;
void t18_memo_reset(void)
{
    mm_valid = mm_want = mm_cool = 0;
    if (!mm_ra) { mm_ra = MM_ALLOC(MM_R * 4); mm_rv = MM_ALLOC(MM_R * 4); mm_rn = MM_ALLOC(MM_R); mm_wo = MM_ALLOC(MM_W * 4); mm_wv = MM_ALLOC(MM_W); }
    if (!mm_ra || !mm_rv || !mm_rn || !mm_wo || !mm_wv) t18_memo_pc = 0;
}
void t18_memo_release(void)   /* (game end: PSRAM back in one piece) */
{
    free(mm_ra); free(mm_rv); free(mm_rn); free(mm_wo); free(mm_wv);
    mm_ra = mm_rv = 0; mm_rn = 0; mm_wo = 0; mm_wv = 0; mm_valid = mm_want = 0;
}
void mm_rlog(uint32_t a, uint32_t n, const uint8_t *m) {
    if (mm_over || a - 0x20000000u < 0x800000u) return;   /* the flash: checked as a whole (t18_flash_gen) */
    {   /* bytes the pass wrote itself before reading them (its stack frames) are no input: not checked (all of them
         * written; a partly written value is still checked against memory before the pass - stricter, never wrong) */
        uint32_t o = a - 0xF8000000u, k, all = 1;
        if (o < T18_SRAM_SIZE) {
            for (k = 0; k < n && all; k++) { int i; for (i = mm_nw - 1; i >= 0; i--) if (mm_wo[i] == o + k) break; if (i < 0) all = 0; }
            if (all) return;
        }
    }
    for (int i = mm_nr - 1; i >= 0; i--) if (mm_ra[i] == a && mm_rn[i] == n) return;
    if (mm_nr == MM_R) { mm_over = 1; return; }
    mm_ra[mm_nr] = a; mm_rn[mm_nr] = (uint8_t)n; mm_rv[mm_nr] = ldn(m, n); mm_nr++;
}
void mm_wlog(uint32_t o, uint32_t n) {
    for (uint32_t k = 0; k < n && !mm_over; k++) {
        uint32_t b = o + k; int i;
        for (i = mm_nw - 1; i >= 0; i--) if (mm_wo[i] == b) break;
        if (i >= 0) continue;
        if (mm_nw == MM_W) { mm_over = 1; return; }
        mm_wo[mm_nw++] = b;
    }
}
static uint32_t mm_rd(void *ctx, uint32_t a, int size) {
    if (!mm_c->io_stable || !mm_c->io_stable(ctx, a)) mm_bad = 1;
    uint32_t v = mm_rd0(ctx, a, size);
    if (!mm_over) { if (mm_nr == MM_R) mm_over = 1; else { mm_ra[mm_nr] = a; mm_rn[mm_nr] = (uint8_t)(size | 0x10); mm_rv[mm_nr] = v; mm_nr++; } }
    return v;
}
static void mm_wr(void *ctx, uint32_t a, uint32_t v, int size) { mm_bad = 1; mm_wr0(ctx, a, v, size); }
static void mm_prange(uint32_t pc) {
    for (int i = mm_np - 1; i >= 0; i--) {
        if (pc >= mm_plo[i] && pc <= mm_phi[i]) return;
        if (pc == mm_phi[i] + 2u || pc == mm_phi[i] + 4u) { mm_phi[i] = pc; return; }
    }
    if (mm_np == MM_PR) { mm_over = 1; return; }
    mm_plo[mm_np] = mm_phi[mm_np] = pc; mm_np++;
}
/* step one pass at t18_memo_pc (Thumb) through to its return, logging; the pass really runs (nothing is skipped) */
static void mm_record(arm7_t *c, uint64_t target) {
    memcpy(mm_r_in, c->r, sizeof mm_r_in); mm_cpsr_in = c->cpsr; mm_ret = c->r[14] & ~1u;
    uint32_t sp0 = c->r[13]; uint64_t start = c->cycles; mm_mult = c->cyc_mult; mm_fgen = t18_flash_gen;
    mm_nr = mm_nw = mm_np = 0; mm_over = mm_bad = 0; mm_c = c; mm_rd0 = c->rd; mm_wr0 = c->wr;
    c->rd = mm_rd; c->wr = mm_wr; c->watch = 2;
    int ok = 0, why = 0;
    for (int n = 0; n < 30000; n++) {
        if (c->attn) { why = 1; break; }
        if (c->cycles >= target) { why = 2; break; }
        if (mm_bad) { why = 3; break; }
        if (mm_over) { why = 4; break; }
        if (c->cyc_mult != mm_mult) { why = 5; break; }
        mm_prange(c->r[15]);
        arm7_step(c);
        if (c->r[15] == mm_ret && c->r[13] == sp0 && (c->cpsr & ARM7_T)) { ok = 1; break; }
    }
    c->rd = mm_rd0; c->wr = mm_wr0; c->watch = 0;
    mm_want = 0;
    if (ok && !mm_bad && !mm_over && ((c->cpsr ^ mm_cpsr_in) & 0x0FFFFFFFu) == 0 && (c->cycles - start) % mm_mult == 0) {
        memcpy(mm_r_out, c->r, sizeof mm_r_out); mm_cpsr_out = c->cpsr; mm_gcyc = (uint32_t)((c->cycles - start) / mm_mult);
        for (int i = 0; i < mm_nw; i++) mm_wv[i] = t18_sram[mm_wo[i]];
        mm_valid = 1; t18_mm_rec++;
    } else { mm_valid = 0; mm_cool = 32; t18_mm_recfail[ok ? 6 : why]++; }
#ifdef T18_MEMO_DBG
    fprintf(stderr, "MMDBG record %s why %d cyc %llu reads %d writes %d ranges %d gcyc %u\n", mm_valid ? "OK" : "FAIL", why, (unsigned long long)c->cycles, mm_nr, mm_nw, mm_np, mm_gcyc);
#endif
}
/* at an entry: 1 = done (c->r[0..14] set, *pc the return, *nzcv the flags, *cyc the guest cycles), 0 = run it */
static int mm_try(arm7_t *c, uint32_t nzcv, int32_t left, uint32_t s0, uint32_t s1, uint32_t s2, uint32_t *pc, uint32_t *onzcv, uint32_t *cyc) {
#ifdef T18_MEMO_DBG
    { static int k; if (k < 60 && !mm_valid) { k++; fprintf(stderr, "MMDBG none: cyc %llu cool %d want %d valid %d attn %d\n", (unsigned long long)c->cycles, mm_cool, mm_want, mm_valid, c->attn); } }
#endif
    if (!mm_valid) { if (mm_cool) mm_cool--; else mm_want = 1; t18_mm_miss[0]++; return 0; }
    if (c->attn) { t18_mm_miss[1]++; return 0; }
    if (c->cyc_mult != mm_mult || t18_flash_gen != mm_fgen) { t18_mm_miss[2]++; mm_valid = 0; return 0; }
    if (((c->cpsr & 0x0FFFFFFFu) | (nzcv << 28)) != mm_cpsr_in || memcmp(c->r, mm_r_in, sizeof mm_r_in)) { t18_mm_miss[3]++; if (mm_cool) mm_cool--; else mm_want = 1; return 0; }
    if (left < (int32_t)mm_gcyc) { t18_mm_miss[4]++; return 0; }
    for (int i = 0; i < mm_np; i++) if (s0 - mm_plo[i] <= mm_phi[i] - mm_plo[i] || s1 - mm_plo[i] <= mm_phi[i] - mm_plo[i] || s2 - mm_plo[i] <= mm_phi[i] - mm_plo[i]) { t18_mm_miss[5]++; return 0; }
    for (int i = 0; i < mm_nr; i++) {
        uint32_t v, n = mm_rn[i] & 7u;
        if (mm_rn[i] & 0x10u) v = c->rd(c->ctx, mm_ra[i], (int)n);
        else { const uint8_t *m = mp_r(mm_ra[i], n); if (!m) { t18_mm_miss[6]++; return 0; } v = ldn(m, n); }
        if (v != mm_rv[i]) {
#ifdef T18_MEMO_DBG
            { extern void t18_mm_dbg(uint32_t a, uint32_t n, uint32_t old, uint32_t now, int idx, int nr); t18_mm_dbg(mm_ra[i], mm_rn[i], mm_rv[i], v, i, mm_nr); }
#endif
            t18_mm_miss[7]++; if (mm_cool) mm_cool--; else mm_want = 1; return 0; }
    }
    for (int i = 0; i < mm_nw; i++) if (t18_hole_n(mm_wo[i], 1)) { t18_mm_miss[6]++; return 0; }
    if (c->note_fn && c->note_hi > c->note_lo) for (int i = 0; i < mm_nw; i++) { uint32_t a = 0xF8000000u + mm_wo[i]; if (a >= c->note_lo && a < c->note_hi) { t18_mm_miss[6]++; return 0; } }
    for (int i = 0; i < mm_nw; i++) t18_sram[mm_wo[i]] = mm_wv[i];
    memcpy(c->r, mm_r_out, sizeof mm_r_out);
    *pc = mm_ret; *onzcv = mm_cpsr_out >> 28; *cyc = mm_gcyc; t18_mm_hit++;
    return 1;
}
#endif
#ifndef MEMO_NOT
#define MEMO_NOT(pc) 1
#endif
#ifdef T18_XJIT
#include "t18xjit.c"
#define XJ_ATTN(c) (!xjok || xj_attn_takes(c))
#else
#define XJ_ATTN(c) 1
#endif
/* the slow path outside the loop: inlined, its size spoiled the register allocation of the fast path */
static __attribute__((noinline)) int exec_thumb_slow(arm7_t *c, uint32_t op) { return exec_thumb(c, op); }
static __attribute__((noinline)) uint32_t rd16_slow(arm7_t *c, uint32_t a) { return rd16(c, a); }
static void thumb_run(arm7_t *c, uint64_t lim, uint32_t hpc, uint32_t ipc, uint32_t ppc)
{
    uint32_t *const R = c->r;
    tf_st st;
    TFS(tfs_enter++);
    st.lim = lim; st.hpc = hpc; st.ipc = ipc; st.ppc = ppc;
    uint32_t pc = R[15], fnz, fc, fv, fpage = 0xFFFFFFFFu, seq, op, p2 = pc + 2, n, npc;
#ifdef T18_XJIT
    xj_ctx xc;
    uint32_t xjr = 0;                                 /* after a block left at an instruction it does not do: look again here */
    int xjok = t18_xjit_on && xj_init();
    if (xjok) { xc.kG = 0xF8000000u; xc.kHost = (uint32_t)(uintptr_t)t18_sram; xc.kF = 0x20000000u; xc.kF8M = 0x800000u;
                xc.kFblk = (uint32_t)(uintptr_t)t18_fblk; xc.kCond = (uint32_t)(uintptr_t)cond_table; xc.kSizeM3 = T18_SRAM_SIZE - 3u; }
#endif
    uintptr_t fhb = 0;
    int32_t left;
/* (re)start the fast part from the CPU state: c->cycles, c->cpsr, c->cyc_mult */
#define TF_ENTER() do { \
        st.base = c->cycles; st.mult = c->cyc_mult ? c->cyc_mult : 1u; \
        uint64_t sp_ = st.lim > st.base ? st.lim - st.base : 1u, g_; \
        if (sp_ < 0x80000000u) g_ = ((uint32_t)sp_ + st.mult - 1u) / st.mult; else g_ = (sp_ + st.mult - 1u) / st.mult; \
        st.left0 = g_ > 0x20000000u ? 0x20000000 : (int32_t)g_; left = st.left0; \
        uint32_t f_ = c->cpsr >> 28; fc = (f_ >> 1) & 1u; fv = f_ & 1u; \
        fnz = (f_ & 4u) ? 0u : (f_ & 8u) ? 0x80000000u : 1u; \
        if (c->note_fn && c->note_hi > c->note_lo) { st.nlo = c->note_lo; st.nhi = c->note_hi; } else { st.nlo = 0xFFFFFFFFu; st.nhi = 0; } \
        seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc); fpage = 0xFFFFFFFFu; } while (0)
#define TF_CYC() (st.base + (uint64_t)(uint32_t)(st.left0 - left) * st.mult)
#define TF_FLAGS() (c->cpsr = (c->cpsr & 0x0FFFFFFFu) | (tf_nib(fnz, fc, fv) << 28))
#define TF_SYNC() do { R[15] = p2; TF_FLAGS(); c->cycles = TF_CYC(); c->last_pc = pc; } while (0)
#define TF_NZ1(r) (fnz = (r))
#define TF_NZC1(r, cy) (fnz = (r), fc = (cy))
#define TF_ADD(res, a, b) do { uint32_t a_ = (a), b_ = (b); res = a_ + b_; fnz = res; fc = res < a_; fv = ((a_ ^ res) & (b_ ^ res)) >> 31; } while (0)
#define TF_SUB(res, a, b) do { uint32_t a_ = (a), b_ = (b); res = a_ - b_; fnz = res; fc = a_ >= b_; fv = ((a_ ^ b_) & (a_ ^ res)) >> 31; } while (0)
    TF_ENTER();
    if ((c->cpsr >> 30) == 3u) goto slow;            /* N and Z both set: exec_thumb until that changes */
#ifdef T18_XJIT
    /* a translated block right here (the run may start on a loop head, an interrupt routine, ...) */
    /* (the first instruction runs even when the run starts on a stop: the outer loop already handled it there) */
    if (xjok && left > 0) goto xjent;   /* (2026-12-03: also where a mode switch lands - counted, so it gets translated; was: only when a block existed) */
#endif
    for (;;) {
        if ((pc >> 16) != fpage) {
            uint32_t sr = pc - 0xF8000000u;
            if (sr < T18_SRAM_SIZE) { fpage = pc >> 16; fhb = (uintptr_t)t18_sram - 0xF8000000u; }
            else {
                sr = pc - 0x20000000u;
                const uint8_t *b = sr < 0x800000u ? t18_fblk[sr >> 16] : 0;
                if (!b) { p2 = pc + 2; TF_SYNC(); op = rd16_slow(c, pc); goto slow_fetched; }   /* as arm7_run, then exec_thumb */
                fpage = pc >> 16; fhb = (uintptr_t)b - (pc & ~0xFFFFu);
            }
        }
        op = *(const uint16_t *)(fhb + pc);
        p2 = pc + 2;                                  /* exec_thumb's "pc" (next instruction; r15 reads p2 + 2) */
        T18P_N;
        TFS((pc - 0xF8000000u < T18_SRAM_SIZE) ? tfs_tram++ : tfs_trom++); TFS(tfs_pc(pc));
        npc = p2;
        switch (op >> 11) {
        case 0: { uint32_t v = R[(op >> 3) & 7], amt = (op >> 6) & 31;
                  if (amt) { fc = (v >> (32 - amt)) & 1u; v <<= amt; }
                  R[op & 7] = v; fnz = v; n = 1; break; }
        case 1: { uint32_t v = R[(op >> 3) & 7], amt = (op >> 6) & 31, r;
                  if (!amt) { fc = v >> 31; r = 0; } else { fc = (v >> (amt - 1)) & 1u; r = v >> amt; }
                  R[op & 7] = r; fnz = r; n = 1; break; }
        case 2: { uint32_t v = R[(op >> 3) & 7], amt = (op >> 6) & 31, r;
                  if (!amt) { fc = v >> 31; r = (uint32_t)((int32_t)v >> 31); } else { fc = (v >> (amt - 1)) & 1u; r = (uint32_t)((int32_t)v >> amt); }
                  R[op & 7] = r; fnz = r; n = 1; break; }
        case 3: { uint32_t a = R[(op >> 3) & 7], v = (op & (1u << 10)) ? ((op >> 6) & 7) : R[(op >> 6) & 7], r;
                  if (op & (1u << 9)) TF_SUB(r, a, v); else TF_ADD(r, a, v);
                  R[op & 7] = r; n = 1; break; }
        case 4: { uint32_t v = op & 0xFF; R[(op >> 8) & 7] = v; fnz = v; n = 1; break; }
        case 5: { uint32_t r; TF_SUB(r, R[(op >> 8) & 7], op & 0xFF); (void)r; n = 1; break; }
        case 6: { uint32_t *d = &R[(op >> 8) & 7], r; TF_ADD(r, *d, op & 0xFF); *d = r; n = 1; break; }
        case 7: { uint32_t *d = &R[(op >> 8) & 7], r; TF_SUB(r, *d, op & 0xFF); *d = r; n = 1; break; }
        case 8:
            if (!(op & (1u << 10))) {
                uint32_t rd = op & 7, a = R[rd], b = R[(op >> 3) & 7], r;
                n = 1;
                switch ((op >> 6) & 15) {
                case 0: r = a & b; R[rd] = r; fnz = r; break;
                case 1: r = a ^ b; R[rd] = r; fnz = r; break;
                case 8: fnz = a & b; break;
                case 9: TF_SUB(r, 0u, b); R[rd] = r; break;
                case 10: TF_SUB(r, a, b); (void)r; break;
                case 11: TF_ADD(r, a, b); (void)r; break;
                case 12: r = a | b; R[rd] = r; fnz = r; break;
                case 13: r = a * b; R[rd] = r; fnz = r; n = 3; break;
                case 14: r = a & ~b; R[rd] = r; fnz = r; break;
                case 15: r = ~b; R[rd] = r; fnz = r; break;
                default: goto slow;                  /* shifts by register, adc, sbc */
                }
                break;
            }
            if ((op >> 10) == 0x11) {
                uint32_t rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 15, sub = (op >> 8) & 3;
                if (rd == 15 || rs == 15) goto slow;
                if (sub == 0) { R[rd] += R[rs]; n = 1; break; }
                if (sub == 1) { uint32_t r; TF_SUB(r, R[rd], R[rs]); (void)r; n = 1; break; }
                if (sub == 2) { R[rd] = R[rs]; n = 1; break; }
                {   uint32_t vs = R[rs];                 /* BX (BLX: harmless, as exec_thumb) */
                    if (op & 0x80) R[14] = p2 | 1u;
                    n = 3;
                    if (vs & 1u) { npc = vs & ~1u; break; }
                    {   uint32_t an, ac;   /* (the interrupt helpers natively, staying in Thumb) */
                        if (ah_native(c, vs & ~3u, left - (int32_t)n, st.hpc, st.ipc, st.ppc, &fnz, &fc, &fv, &an, &ac)) { n += ac; npc = an; break; } }
                    /* to ARM state: finish here (exec_thumb's state: T clear, pc word aligned) */
                    left -= (int32_t)n; TFS(tfs_fast++);
                    R[15] = vs & ~3u; TF_FLAGS(); c->cpsr &= ~ARM7_T; c->cycles = TF_CYC(); c->last_pc = pc;
                    return; }
            }
            goto slow;                               /* the rest */
        case 9: {
            const uint8_t *m = tf_rd(((p2 + 2) & ~3u) + (op & 0xFF) * 4, 4);
            if (!m) goto slow;
            R[(op >> 8) & 7] = ld32(m); n = 3; break;
        }
        case 10: case 11: {
            uint32_t a = R[(op >> 3) & 7] + R[(op >> 6) & 7], k = (op >> 9) & 7;
            if (k < 3) {
                uint32_t sz = k == 0 ? 4u : k == 1 ? 2u : 1u, aa = a & ~(sz - 1u), o2 = aa - 0xF8000000u;
                if (o2 >= T18_SRAM_SIZE - (sz - 1u) || TF_NOTE(aa, sz)) goto slow;
                uint8_t *m = t18_sram + o2;
                if (k == 0) st32(m, R[op & 7]); else if (k == 1) st16(m, R[op & 7]); else *m = (uint8_t)R[op & 7];
                n = 2; break;
            }
            uint32_t sz = (k == 4) ? 4u : (k == 5 || k == 7) ? 2u : 1u;
            const uint8_t *m = tf_rd(a & ~(sz - 1u), sz);
            if (!m) goto slow;
            uint32_t v;
            if (k == 3) v = (uint32_t)(int32_t)(int8_t)*m;
            else if (k == 4) { v = ld32(m); uint32_t rot = (a & 3u) * 8u; if (rot) v = (v >> rot) | (v << (32 - rot)); }
            else if (k == 5) v = ld16(m);
            else if (k == 6) v = *m;
            else v = (uint32_t)(int32_t)(int16_t)ld16(m);
            R[op & 7] = v; n = 3; break;
        }
        case 12: { uint32_t aa = (R[(op >> 3) & 7] + ((op >> 6) & 31) * 4) & ~3u, o2 = aa - 0xF8000000u;
                   if (o2 >= T18_SRAM_SIZE - 3u || TF_NOTE(aa, 4u)) goto slow; st32(t18_sram + o2, R[op & 7]); n = 2; break; }
        case 13: { uint32_t a = R[(op >> 3) & 7] + ((op >> 6) & 31) * 4; const uint8_t *m = tf_rd(a & ~3u, 4); if (!m) goto slow;
                   uint32_t v = ld32(m), rot = (a & 3u) * 8u; if (rot) v = (v >> rot) | (v << (32 - rot)); R[op & 7] = v; n = 3; break; }
        case 14: { uint32_t aa = R[(op >> 3) & 7] + ((op >> 6) & 31), o2 = aa - 0xF8000000u;
                   if (o2 >= T18_SRAM_SIZE || TF_NOTE(aa, 1u)) goto slow; t18_sram[o2] = (uint8_t)R[op & 7]; n = 2; break; }
        case 15: { const uint8_t *m = tf_rd(R[(op >> 3) & 7] + ((op >> 6) & 31), 1); if (!m) goto slow; R[op & 7] = *m; n = 3; break; }
        case 16: {
#ifdef T18_RAW_LABEL
            if (p2 == t18_raw_pc + 2u) goto slow;
#endif
            uint32_t aa = (R[(op >> 3) & 7] + ((op >> 6) & 31) * 2) & ~1u, o2 = aa - 0xF8000000u;
            if (o2 >= T18_SRAM_SIZE - 1u || TF_NOTE(aa, 2u)) goto slow; st16(t18_sram + o2, R[op & 7]); n = 2; break; }
        case 17: { const uint8_t *m = tf_rd((R[(op >> 3) & 7] + ((op >> 6) & 31) * 2) & ~1u, 2); if (!m) goto slow; R[op & 7] = ld16(m); n = 3; break; }
        case 18: { uint32_t aa = (R[13] + (op & 0xFF) * 4) & ~3u, o2 = aa - 0xF8000000u;
                   if (o2 >= T18_SRAM_SIZE - 3u || TF_NOTE(aa, 4u)) goto slow; st32(t18_sram + o2, R[(op >> 8) & 7]); n = 2; break; }
        case 19: { uint32_t a = R[13] + (op & 0xFF) * 4; const uint8_t *m = tf_rd(a & ~3u, 4); if (!m) goto slow;
                   uint32_t v = ld32(m), rot = (a & 3u) * 8u; if (rot) v = (v >> rot) | (v << (32 - rot)); R[(op >> 8) & 7] = v; n = 3; break; }
        case 20: R[(op >> 8) & 7] = ((p2 + 2) & ~3u) + (op & 0xFF) * 4; n = 1; break;
        case 21: R[(op >> 8) & 7] = R[13] + (op & 0xFF) * 4; n = 1; break;
        case 22: case 23:
            if ((op & 0xFF00) == 0xB000) { uint32_t v = (op & 0x7F) * 4; if (op & 0x80) R[13] -= v; else R[13] += v; n = 1; break; }
            if ((op & 0xF600) == 0xB400) {
                uint32_t l = (op >> 11) & 1, rbit = (op >> 8) & 1, list = op & 0xFF, cnt = (uint32_t)__builtin_popcount(list) + rbit;
                uint32_t a = l ? R[13] : R[13] - 4 * cnt, o2 = a - 0xF8000000u;
                if ((a & 3u) || o2 >= T18_SRAM_SIZE || T18_SRAM_SIZE - o2 < 4u * cnt || (!l && TF_NOTE(a, 4u * cnt))) goto slow;
                uint8_t *m = t18_sram + o2;
                if (!l) {
                    R[13] = a;
                    for (uint32_t b = list; b; b &= b - 1) { st32(m, R[__builtin_ctz(b)]); m += 4; }
                    if (rbit) st32(m, R[14]);
                } else {
                    for (uint32_t b = list; b; b &= b - 1) { R[__builtin_ctz(b)] = ld32(m); m += 4; }
                    a += 4u * (cnt - rbit);
                    if (rbit) { npc = ld32(m) & ~1u; a += 4; }
                    R[13] = a;
                }
                n = cnt + 2; break;
            }
            goto slow;
        case 26: case 27: {
            uint32_t cond = (op >> 8) & 15;
            if (cond >= 14) goto slow;
            if ((cond_table[tf_nib(fnz, fc, fv)] >> cond) & 1) { npc = p2 + 2 + (uint32_t)((int32_t)(int8_t)(op & 0xFF) * 2); n = 3; }
            else n = 1;
            break;
        }
        case 28: npc = p2 + 2 + (uint32_t)((int32_t)(op << 21) >> 20); n = 3; break;
        case 30: R[14] = p2 + 2 + (uint32_t)((int32_t)(op << 21) >> 9); n = 1; break;
        case 31: { uint32_t t = R[14] + ((op & 0x7FF) << 1); R[14] = p2 | 1u; npc = t & ~1u; n = 3; break; }
        default: goto slow;
        }
        TFS(tfs_fast++);
        left -= (int32_t)n;
        if (npc == p2) {                              /* straight on */
            pc = p2;
            if (__builtin_expect(pc == seq, 0)) {
#ifdef T18_XJIT
                if (pc == xjr) { xjr = 0; goto leafcheck; }
#endif
                break;
            }
            if (left <= 0) break;
            continue;
        }
        pc = npc;                                     /* a jump */
#ifdef T18_LEAF
    leafcheck:
        if (__builtin_expect(pc == t18_lf_gb || pc == t18_lf_c4, 0) && pc && (R[14] & 1u)) {
            /* the whole routine must fit before the run's end and contain no stop address (as interpreted) */
            uint32_t len = pc == t18_lf_gb ? 0x2Eu : 0x46u;
            if (st.hpc - pc < len || st.ipc - pc < len || st.ppc - pc < len) goto leafno;
            uint32_t sp = R[13], so = sp - 8u - 0xF8000000u;
            if ((sp & 3u) || so >= T18_SRAM_SIZE - 7u || TF_NOTE(sp - 8u, 8u)) goto leafno;
            if (pc == t18_lf_gb) {
                uint32_t nn = R[0], cyc;
                if (nn <= 0x1Du) {
                    if (left < 39) goto leafno;
                    const uint8_t *m = tf_rd(t18_lf_gb_base + t18_lf_gb_off + (nn >> 3), 1);
                    if (!m) goto leafno;
                    uint32_t v = (uint32_t)*m >> (nn & 7u);
                    R[3] = v; R[2] = nn & 7u; R[0] = v & 1u; R[12] = t18_lf_gb_off;
                    fnz = R[0]; fc = 0; fv = 0; cyc = 39;
                } else {
                    if (left < 19) goto leafno;
                    uint32_t r;
                    R[2] = nn; R[0] = 0; TF_SUB(r, nn, 0x1Du); (void)r; cyc = 19;
                }
                st32(t18_sram + so, R[4]); st32(t18_sram + so + 4u, R[14]);
                R[1] = R[14]; npc = R[14] & ~1u; left -= (int32_t)cyc;
            } else {
                uint32_t p = R[0], ref = t18_lf_c4_base + t18_lf_c4_off, cyc, r;
                if (left < 84) goto leafno;
                const uint8_t *d = tf_rd(p, 1), *d1 = tf_rd(p + 1u, 1), *d2 = tf_rd(p + 2u, 1), *d3 = tf_rd(p + 3u, 1);
                const uint8_t *f = tf_rd(ref, 1), *f1 = tf_rd(ref + 1u, 1), *f2 = tf_rd(ref + 2u, 1), *f3 = tf_rd(ref + 3u, 1);
                if (!d || !d1 || !d2 || !d3 || !f || !f1 || !f2 || !f3) goto leafno;
                const uint8_t *dd[3] = { d1, d2, d3 }, *ff[3] = { f1, f2, f3 };
                if (*d != *f) {                       /* first byte differs */
                    R[2] = *d; R[3] = *f; TF_SUB(r, *d, *f); (void)r; fnz = 1; R[0] = 1; cyc = 33;
                } else {
                    uint32_t i = 0;
                    for (; i < 3; i++) if (*dd[i] != *ff[i]) break;
                    if (i < 3) { R[2] = *ff[i]; R[3] = i; TF_SUB(r, *dd[i], *ff[i]); (void)r; fnz = 1; R[0] = 1; cyc = 48u + 18u * i; }
                    else { R[2] = *ff[2]; R[3] = 3; fnz = 0; fc = 1; fv = 0; R[0] = 0; cyc = 82; }
                }
                st32(t18_sram + so, R[4]); st32(t18_sram + so + 4u, R[14]);
                R[1] = R[14]; npc = R[14] & ~1u; left -= (int32_t)cyc;
            }
            TFS(tfs_leaf++);
            pc = npc;
            goto leafcheck;                           /* (the return address: stops, or another call) */
        }
#ifdef T18_MEMO
        if (__builtin_expect(pc == t18_memo_pc, 0) && pc) {
            uint32_t mpc, mnz, mcyc;
            if (mm_try(c, tf_nib(fnz, fc, fv), left, st.hpc, st.ipc, st.ppc, &mpc, &mnz, &mcyc)) {
                fnz = (mnz & 4u) ? 0u : (mnz & 8u) ? 0x80000000u : 1u; fc = (mnz >> 1) & 1u; fv = mnz & 1u;
                left -= (int32_t)mcyc; pc = mpc;
                goto leafcheck;
            }
        }
#endif
    leafno:
#endif
#ifdef T18_MEMO
        if (pc == t18_memo_pc && mm_want) break;      /* (the outer loop records the pass) */
#endif
        if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) break;
#ifdef T18_XJIT
        /* a translated block from here: only when its maximum cycles fit and no stop lies inside it */
    xjent:
        if (xjok && st.nhi == 0) {
            if (__builtin_expect(st.hpc != xj_stops[0] || st.ipc != xj_stops[1] || st.ppc != xj_stops[2], 0)) {
                /* other stop addresses: links made for the old ones could skip a stop now */
                xj_unlink_all(); xj_stops[0] = st.hpc; xj_stops[1] = st.ipc; xj_stops[2] = st.ppc; t18_xj_stopflush++;
            }
            xj_ent *xb = xj_get(pc);
            if (xb && (st.hpc - pc - 1u < xb->len - 1u || st.ipc - pc - 1u < xb->len - 1u || st.ppc - pc - 1u < xb->len - 1u)) xb = xj_redo(pc);
            if (!xb) t18_xj_rej[0]++; else if (left < (int32_t)xb->maxcyc) t18_xj_rej[1]++;
            if (xb && left >= (int32_t)xb->maxcyc && st.hpc - pc - 1u >= xb->len - 1u && st.ipc - pc - 1u >= xb->len - 1u && st.ppc - pc - 1u >= xb->len - 1u) {
                xc.fnz = fnz; xc.fc = fc; xc.fv = fv; xc.cyc = 0; xc.left = left;
                xc.base = st.base; xc.left0 = st.left0; xc.mult = st.mult; xc.stop = 0;
                if (pc != t18_lf_gb && pc != t18_lf_c4 && MEMO_NOT(pc) && pc != st.hpc && pc != st.ipc && pc != st.ppc) xj_dispadd(pc, xb);
#ifdef T18_XJIT_VERIFY
                /* debugging: the block, then the same stretch through exec_thumb from the same state; compare */
                static uint8_t *vram, *vram2; static uint32_t vr[16], vbad;
                if (!vram) { vram = heap_caps_malloc(T18_SRAM_SIZE, MALLOC_CAP_SPIRAM); vram2 = heap_caps_malloc(T18_SRAM_SIZE, MALLOC_CAP_SPIRAM); }
                memcpy(vram, t18_sram, T18_SRAM_SIZE); memcpy(vr, R, sizeof vr);
                uint32_t vf = tf_nib(fnz, fc, fv), vcpsr = c->cpsr;
#endif
                {
                #ifdef T18_PROF_CC
                uint32_t xc0_ = t18_ccount();
                #endif
                xb->fn(c, &xc, xb->body);
                #ifdef T18_PROF_CC
                t18_xj_excyc += t18_ccount() - xc0_;
                #endif
                }
#ifdef T18_XJIT_VERIFY
                if (vbad < 3) {
                    uint32_t br[16]; memcpy(br, R, sizeof br); memcpy(vram2, t18_sram, T18_SRAM_SIZE);
                    uint32_t bf = tf_nib(xc.fnz, xc.fc, xc.fv);
                    memcpy(t18_sram, vram, T18_SRAM_SIZE); memcpy(R, vr, sizeof vr);
                    c->cpsr = (vcpsr & 0x0FFFFFFFu) | (vf << 28);
                    uint32_t ip = pc, used = 0, steps = 0;
                    while (used < xc.cyc && steps < 64) {
                        uint32_t iop = rd16(c, ip); R[15] = ip + 2; used += (uint32_t)exec_thumb(c, iop); ip = R[15]; steps++;
                        if (!(c->cpsr & ARM7_T)) break;
                    }
                    int d = ip != xc.npc || used != xc.cyc || (c->cpsr >> 28) != bf || memcmp(vram2, t18_sram, T18_SRAM_SIZE);
                    for (int r = 0; r < 15; r++) d |= br[r] != R[r];
                    if (d) {
                        vbad++;
                        printf("XJVERIFY block %08lx (len %u, max %u): npc %08lx/%08lx cyc %lu/%lu flags %lx/%lx ram %s\n", (unsigned long)pc, xb->len, xb->maxcyc,
                               (unsigned long)ip, (unsigned long)xc.npc, (unsigned long)used, (unsigned long)xc.cyc, (unsigned long)(c->cpsr >> 28), (unsigned long)bf,
                               memcmp(vram2, t18_sram, T18_SRAM_SIZE) ? "DIFF" : "ok");
                        for (int r = 0; r < 15; r++) if (br[r] != R[r]) printf("   r%d interp %08lx block %08lx (before %08lx)\n", r, (unsigned long)R[r], (unsigned long)br[r], (unsigned long)vr[r]);
                        printf("   code:"); for (uint32_t q = pc; q < pc + xb->len + 2u; q += 2) printf(" %04lx", (unsigned long)rd16(c, q)); printf("\n");
                        for (uint32_t q = 0; q < T18_SRAM_SIZE && vbad < 4; q++) if (vram2[q] != t18_sram[q]) { printf("   ram %05lx interp %02x block %02x\n", (unsigned long)q, t18_sram[q], vram2[q]); break; }
                    }
                    /* go on with the interpreter's result */
                    xc.npc = ip; xc.cyc = used; uint32_t f2 = c->cpsr >> 28;
                    xc.fc = (f2 >> 1) & 1u; xc.fv = f2 & 1u; xc.fnz = (f2 & 4u) ? 0u : (f2 & 8u) ? 0x80000000u : 1u;
                    c->cpsr = vcpsr;
                }
#endif
                fnz = xc.fnz; fc = xc.fc; fv = xc.fv;
                t18_xj_runs++;
                if (__builtin_expect(!(c->cpsr & ARM7_T), 0)) {
                    /* (2026-12-03) the chain switched to ARM through the dispatch table and ended in an ARM block: its exit
                     * means what an ARM block's exit means (odd = back to Thumb) */
                    left -= (int32_t)xc.cyc;
                    if (xc.slot == 1u) xj_stale(xc.npc | 1u);
                    if (xc.slot == 2u) xj_setio(xc.npc | 1u);
                    if (xc.slot != 3u && (xc.npc & 1u)) { c->cpsr |= ARM7_T; pc = xc.npc & ~1u; p2 = pc + 2; goto leafcheck; }
                    R[15] = xc.npc & ~1u; TF_FLAGS(); c->cycles = TF_CYC(); c->last_pc = xc.npc;
                    return;
                }
#ifdef T18_PROF_CC
                {   /* (2026-12-03 study) why the block came back to C */
                    extern uint32_t t18_xj_why[8]; extern uint8_t *xj_i2d_pub(uint32_t);
                    uint32_t sl = xc.slot;
                    if (xc.npc == t18_lf_gb || xc.npc == t18_lf_c4) { t18_xj_why[5]++; extern uint32_t t18_xj_lfrom[8]; extern uint32_t t18_xj_lfpc[8];
                        /* which block exits went to a leaf (most frequent sources) */
                        int q; for (q = 0; q < 8 && t18_xj_lfpc[q] && t18_xj_lfpc[q] != pc; q++);
                        if (q < 8) { if (!t18_xj_lfpc[q]) t18_xj_lfpc[q] = pc; if (t18_xj_lfpc[q] == pc) t18_xj_lfrom[q]++; } }
                    else if (sl == 0) t18_xj_why[0]++; else if (sl == 1 || sl == 2) t18_xj_why[1]++; else if (sl == 3) t18_xj_why[2]++;
                    else if ((xj_i2d_pub(sl)[0] & 0xFu) == 1u) t18_xj_why[3]++; else t18_xj_why[4]++;
                    if (xc.npc & 1u) t18_xj_why[6]++;
                }
#endif
                if (xc.slot == 1u) { xj_stale(xc.npc); xc.slot = 0; }   /* a RAM block whose code changed: nothing of it ran */
                if (xc.slot == 2u) { xc.slot = 0; xjr = xc.npc + 2u; xj_setio(xc.npc); }  /* the interpreter runs that one, then look again */
                if (xc.cyc == 0 && xc.npc == pc) {   /* left at its first instruction: thumb_run runs it */
                    seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc);
                    if (xjr - pc - 1u < seq - pc - 1u) seq = xjr;
                    continue;
                }
                left -= (int32_t)xc.cyc;
                if (xc.slot == 3u) {                  /* a device access wants the outer loop: as thumb_run's slow path */
                    R[15] = xc.npc; TF_FLAGS(); c->cycles = TF_CYC(); c->last_pc = xc.npc - 2u;
                    return;
                }
                if (xc.npc & 1u) {                    /* BX to ARM: finish here, as thumb_run does */
                    uint32_t an, ac;
                    xj_dynmark(xc.slot);              /* (its next misses: the dispatch table, which can switch modes) */
                    if (ah_native(c, xc.npc & ~3u, left, st.hpc, st.ipc, st.ppc, &fnz, &fc, &fv, &an, &ac)) {
                        left -= (int32_t)ac; pc = an; p2 = pc + 2; goto leafcheck;   /* (the interrupt helpers natively) */
                    }
                    R[15] = xc.npc & ~1u; TF_FLAGS(); c->cpsr &= ~ARM7_T; c->cycles = TF_CYC(); c->last_pc = pc;
                    return;
                }
                pc = xc.npc; p2 = pc + 2;
                if (xc.slot) {
                    /* link that exit straight to the next block when the C path here would always take it: a ROM block, not a
                     * native routine or a stop, no stop inside (the stub checks the budget) */
                    xj_ent *tb = xj_find(pc);
                    if (tb && tb->fn && pc != t18_lf_gb && pc != t18_lf_c4 && MEMO_NOT(pc) && pc != st.hpc && pc != st.ipc && pc != st.ppc
                        && st.hpc - pc - 1u >= tb->len - 1u && st.ipc - pc - 1u >= tb->len - 1u && st.ppc - pc - 1u >= tb->len - 1u)
                        xj_link(xc.slot, tb);
                    else xj_dynmark(xc.slot);
                }
                goto leafcheck;
            }
        }
#endif
        seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc);
#ifdef T18_XJIT
        if (xjr - pc - 1u < seq - pc - 1u) seq = xjr;     /* (xjr after pc and before the next stop) */
#endif
        continue;
    slow:                                             /* exec_thumb with the state written back */
        p2 = pc + 2;
        TF_SYNC();
        if (!(fpage == (pc >> 16))) op = rd16_slow(c, pc); /* (entry with N+Z both set: not fetched yet) */
    slow_fetched:
        TFS(tfs_slow[op >> 11]++);
#ifdef T18_TF_STATS
        if ((op >> 11) == 8 && !(op & (1u << 10))) tfs_slowalu[(op >> 6) & 15]++;
#endif
        { T18P_BEGIN; n = (uint32_t)exec_thumb_slow(c, op); T18P_END(4); }
        c->cycles += (uint64_t)(n * c->cyc_mult);
        pc = R[15];
        if ((__builtin_expect(c->attn, 0) && XJ_ATTN(c)) || !(c->cpsr & ARM7_T) || pc == st.hpc || pc == st.ipc || pc == st.ppc || c->cycles >= st.lim) { c->last_pc = p2 - 2; return; }
        TF_ENTER();
        if ((c->cpsr >> 30) == 3u) goto slow;
#ifdef T18_XJIT
        if (pc == xjr || (xjok && pc != p2)) { xjr = 0; goto leafcheck; }   /* (also after a jump done by exec_thumb) */
        if (xjr - pc - 1u < seq - pc - 1u) seq = xjr;
#endif
    }
    R[15] = pc; TF_FLAGS(); c->cycles = TF_CYC(); c->last_pc = p2 - 2;   /* (the last instruction run) */
#undef TF_ENTER
#undef TF_CYC
#undef TF_FLAGS
#undef TF_SYNC
#undef TF_NZ1
#undef TF_NZC1
#undef TF_ADD
#undef TF_SUB
}
#endif


#ifdef T18_THUMB_FAST
/* 2026-12-05: the flash driver's "program" call (ARM, RAM; Magic EN 0xF8003180: r0 = flash address, r1 = data, r2 = length;
 * splits at 256-byte pages and calls the page program routine). The game writes its flash 2 bytes at a time through it
 * (~266,000 calls when the On sets itself up the first time, each ~1,500 instructions and ~60 device accesses: wait for
 * ready, write enable, the command, the data, wait for ready). For 2 bytes inside one page it is done here at once:
 * the same commands reach the flash model (tg18_sf_prog_native), 2895 cycles are charged (measured: every
 * uninterrupted 2-byte call takes 2895), r0 = 0, r1-r3/r12 and the flags as the driver leaves them, back at lr (Thumb when
 * odd). It may run past the end of the time slice (by < 2895 cycles; an interrupt due meanwhile waits until after it,
 * ~1% of calls). Not done (interpreted as before): other lengths, a stop address in the driver, recording. */
uint32_t t18_fp_pc, t18_fp_calls;
static const uint32_t FP_HEAD[12] = { 0xe92d47f0u, 0xe1a07000u, 0xe1a08001u, 0xe20040ffu, 0xe0843002u, 0xe28350ffu,
    0xe1a05425u, 0xe2644c01u, 0xe1540002u, 0x21a04002u, 0xe3540c01u, 0x0a000040u };
#define FP_CYC 2895
void t18_fp_find(void)
{
    t18_fp_pc = 0; int n = 0; uint32_t f = 0;
    for (uint32_t o = 0; o + sizeof FP_HEAD <= T18_SRAM_SIZE; o += 4)
        if (ld32(t18_sram + o) == FP_HEAD[0] && !memcmp(t18_sram + o, FP_HEAD, sizeof FP_HEAD)) { f = 0xF8000000u + o; n++; }
    if (n == 1) t18_fp_pc = f;
}
int tg18_sf_prog_native(void *ctx, uint32_t a, const uint8_t *d, uint32_t n);
static inline int fp_stop_in(uint32_t s) { return s - (t18_fp_pc - 0x1C00u) < 0x1E00u; }   /* (the driver's code around it) */
static int fp_native(arm7_t *c, uint32_t pc, int32_t left, uint32_t hpc, uint32_t ipc, uint32_t ppc)
{
    uint32_t *R = c->r, a = R[0];
    if (c->watch || R[2] != 2u || (a & 0xFFu) > 0xFEu || left <= 0 || fp_stop_in(hpc) || fp_stop_in(ipc) || fp_stop_in(ppc)) return 0;
    if (memcmp(t18_sram + (pc - 0xF8000000u), FP_HEAD, sizeof FP_HEAD)) return 0;
    const uint8_t *d = tf_rd(R[1], 1), *d1 = tf_rd(R[1] + 1u, 1);
    if (!d || !d1) return 0;
    uint8_t b[2] = { *d, *d1 };
    if (!tg18_sf_prog_native(c->ctx, a & 0xFFFFFFu, b, 2)) return 0;
    R[0] = 0; R[1] = 0xD0000000u; R[2] = 1u; R[3] = 0; R[12] = 0xC0150000u;   /* (as the driver leaves them: checked on every call) */
    t18_fp_calls++;
    return 1;
}
#endif
#if defined(T18_FP_TEST) && defined(T18_THUMB_FAST)
#include <stdio.h>
uint8_t t18_flash_rd(uint32_t a);
static uint32_t vf_ok, vf_irq, vf_bad, vf_flag, vf_reg[16];
static void fp_vf_report(void)
{
    fprintf(stderr, "FPVF calls ok (2895 cycles) %u, interrupted %u, WRONG %u | flags not ZC %u | r1-r3,r12 not D0000000/1/0/C0150000: %u %u %u %u | r4-r11 changed:", vf_ok, vf_irq, vf_bad, vf_flag, vf_reg[1], vf_reg[2], vf_reg[3], vf_reg[12]);
    for (int i = 4; i < 12; i++) fprintf(stderr, " %u", vf_reg[i]);
    fprintf(stderr, "\n");
}
#endif
#ifdef T18_ARM_FAST
/* TamaNest 2026-11-26: ARM instructions back to back, as thumb_run (same stops, same lazy flags, same countdown).
 * Fast: data processing with an immediate or an immediate-shifted register (not writing r15), LDR/STR with an
 * immediate or immediate-shifted register offset (not r15 as the data register or a written-back base), LDM/STM
 * without the S bit inside the RAM (LDM may load r15: an ARM return, no interworking on ARMv4T), B, BL, BX.
 * Everything else, and every device access: exec_arm with the state written back. Cycle counts are exec_arm's. */

#ifdef T18_XJIT
/* TamaNest 2026-12-03: the firmware's SPI-flash byte loop natively (the idea and the loop's location come from
 * Rurounik's R13h LCD 1.54 port). The loop (ARM, in RAM; position-independent, found by its 19 words) sends one byte
 * per round to the flash chip: wait on D0000064 bit 0, read C015000C, count, compare, wait, ldrb the next byte,
 * str it to C0150008, wait, read C0150004 bit 3. Run here instruction by instruction with exec_arm's semantics and
 * cycles, the same device reads and writes in the same order at the same cycle counts, stopping where arm_run would
 * (cycles used up, an interrupt it would take). Only with the translator (so the device replay checks it). */
/* the flash and port registers the native loops use, straight (the same as io_rd / io_wr for them; t18soc.c) */
uint32_t *tg18_sf_regp(void *ctx); uint8_t *tg18_sf_outp(void *ctx); void tg18_sf_put(void *ctx, uint32_t v);
#define NAT_RD64() 0u                                            /* D0000064: io_rd answers 0 */
#define NAT_RD0C() ((uint32_t)*tg18_sf_outp(c->ctx))             /* C015000C */
#define NAT_RD04() (*tg18_sf_regp(c->ctx) & ~8u)                  /* C0150004 */
#define NAT_WR08(v) tg18_sf_put(c->ctx, (v))                      /* C0150008 */
static const uint32_t SPI_LOOP[19] = {
    0xe5923064u, 0xe3130001u, 0x1afffffcu, 0xe59c300cu, 0xe2844001u, 0xe1510004u, 0x0a000011u,
    0xe5923064u, 0xe3130001u, 0x1afffffcu, 0xe5f53001u, 0xe58c3008u, 0xe1a00006u,
    0xe5923064u, 0xe3130001u, 0x1afffffcu, 0xe59c3004u, 0xe3130008u, 0x0affffecu };
uint32_t t18_spi_pc, t18_spi_bytes;
uint32_t t18_xj_aslot[8]; uint64_t t18_natcyc[4];   /* (diagnostics) ESP cycles in the native loops: 0 copy, 1 sx, 2 spi, 3 delay */   /* (diagnostics) ARM block exits by slot: 0 dynamic/none, 1 stale, 2 one, 3 stop, 4 const, 5 const at first instr */
/* 2026-12-03 (MyMeets: the game polls its Bluetooth module with ARM delay loops - idea and loops from Rurounik's
 * lcd154_radio_delay.h, TamaNest's own version): "nop x3; sub r3,#1; ands r3,#255; bne" (8 cycles a round, the last 6) and
 * "nop x9; add r0,#1; and r0,#255; cmp r2,r0; bne" (15 / 13), measured with the interpreter (tools/t18host/cyc4.c). Whole
 * rounds at once, as many as the budget allows; the same registers, flags, cycles. Found by their code (t18_dl_find). */
uint32_t t18_dl_a, t18_dl_b, t18_dl_rounds;
static const uint32_t DL_A[6] = { 0xe1a00000u, 0xe1a00000u, 0xe1a00000u, 0xe2433001u, 0xe21330ffu, 0x1afffff9u };
static const uint32_t DL_B[13] = { 0xe1a00000u, 0xe1a00000u, 0xe1a00000u, 0xe1a00000u, 0xe1a00000u, 0xe1a00000u, 0xe1a00000u, 0xe1a00000u, 0xe1a00000u,
                                    0xe2800001u, 0xe20000ffu, 0xe1520000u, 0x1afffff2u };
void t18_dl_find(void)
{
    t18_dl_a = t18_dl_b = 0;
    int na = 0, nb = 0; uint32_t fa = 0, fb = 0;
    for (uint32_t b = 0; b < 128; b++) {
        const uint8_t *k = t18_fblk[b];
        if (!k) continue;
        for (uint32_t o = 0; o + 52u <= 0x10000u; o += 4) {
            if (ld32(k + o) != 0xe1a00000u) continue;
            if (!memcmp(k + o, DL_A, sizeof DL_A)) { fa = 0x20000000u + (b << 16) + o; na++; }
            if (!memcmp(k + o, DL_B, sizeof DL_B)) { fb = 0x20000000u + (b << 16) + o; nb++; }
        }
    }
    if (na == 1) t18_dl_a = fa;
    if (nb == 1) t18_dl_b = fb;
}
/* 2026-12-03: the firmware's byte copy (ARM, RAM; "ldrb r3,[r1,#1]!; strb r3,[r0],#1; cmp r0,r2; bne") - the flash driver
 * copies a 32-byte command block with it before every flash command (~6 million bytes for one MyMeets item). Whole rounds
 * (9 cycles, the last 7) while the budget lasts at least a round; memory through mp_r / mp_w as the interpreter. */
uint32_t t18_mc_pc, t18_mc_bytes;
static const uint32_t MC_LOOP[4] = { 0xe5f13001u, 0xe4c03001u, 0xe1500002u, 0x1afffffbu };
static inline int mc_native(arm7_t *c, uint32_t *pc, int32_t *left, uint32_t *fnz, uint32_t *fc, uint32_t *fv)
{
    uint32_t *R = c->r; int ran = 0;
    if (c->watch || *left < 9) return 0;
    { uint32_t o = *pc - 0xF8000000u; if (o > T18_SRAM_SIZE - 16u || memcmp(t18_sram + o, MC_LOOP, 16)) return 0; }
    {   /* whole rounds at once when source and destination are plain memory and do not overlap forwards */
        uint32_t n = R[2] - R[0], k = (uint32_t)*left / 9u; if (k > n) k = n;
        uint32_t src = R[1] + 1u, dst = R[0];
        if (k >= 2u && !(c->note_fn && dst + k > c->note_lo && dst < c->note_hi) && !(dst - src - 1u < k - 1u)) {
            const uint8_t *s = mp_r(src, k); uint8_t *d = s ? mp_w(c, dst, k) : 0;
            if (d) {
                memmove(d, s, k);
                R[1] += k; R[0] += k; R[3] = d[k - 1u];
                uint32_t a = R[0], b = R[2], r = a - b; *fnz = r; *fc = a >= b; *fv = ((a ^ b) & (a ^ r)) >> 31;
                t18_mc_bytes += k;
                if (!r) { *left -= (int32_t)(9u * k - 2u); *pc += 16u; return 1; }
                *left -= (int32_t)(9u * k); return 1;
            }
        }
    }
    while (*left >= 9) {
        const uint8_t *s = mp_r(R[1] + 1u, 1); if (!s) break;
        uint8_t *d = mp_w(c, R[0], 1); if (!d) break;
        R[1] += 1u; R[3] = *s; *d = (uint8_t)R[3]; R[0] += 1u;
        uint32_t a = R[0], b = R[2], r = a - b; *fnz = r; *fc = a >= b; *fv = ((a ^ b) & (a ^ r)) >> 31;
        ran = 1; t18_mc_bytes++;
        if (!r) { *left -= 7; *pc += 16u; return 1; }
        *left -= 9;
    }
    return ran;
}
void t18_mc_find(void)
{
    t18_mc_pc = 0; int n = 0; uint32_t f = 0;
    for (uint32_t o = 0; o + sizeof MC_LOOP <= T18_SRAM_SIZE; o += 4)
        if (ld32(t18_sram + o) == MC_LOOP[0] && !memcmp(t18_sram + o, MC_LOOP, sizeof MC_LOOP)) { f = 0xF8000000u + o; n++; }
    if (n == 1) t18_mc_pc = f;
}
/* at pc (ARM, lazy flags): 1 = rounds done (pc, registers, flags, *left updated) */
static inline int dl_native(arm7_t *c, uint32_t *pc, int32_t *left, uint32_t *fnz, uint32_t *fc, uint32_t *fv)
{
    uint32_t *R = c->r, p = *pc;
    if (p == t18_dl_a) {
        uint32_t n = R[3] & 255u; if (!n) n = 256u;
        uint32_t k = *left > 0 ? (uint32_t)*left / 8u : 0u; if (k > n) k = n;
        if (!k) return 0;
        if (k == n) { R[3] = 0; *fnz = 0; *left -= (int32_t)(8u * k - 2u); *pc = p + 24u; }
        else { R[3] = (n - k) & 255u; *fnz = R[3]; *left -= (int32_t)(8u * k); }
        t18_dl_rounds += k; return 1;
    }
    if (p == t18_dl_b) {
        if (R[2] > 255u) return 0;                   /* (never equal: runs until something else happens) */
        uint32_t r0 = R[0] & 255u, n = (R[2] - r0) & 255u; if (!n) n = 256u;
        uint32_t k = *left > 0 ? (uint32_t)*left / 15u : 0u; if (k > n) k = n;
        if (!k) return 0;
        if (k == n) { R[0] = R[2]; *fnz = 0; *fc = 1; *fv = 0; *left -= (int32_t)(15u * k - 2u); *pc = p + 52u; }
        else {
            uint32_t a = R[2], b = (r0 + k) & 255u, res = a - b;
            R[0] = b; *fnz = res; *fc = a >= b; *fv = ((a ^ b) & (a ^ res)) >> 31; *left -= (int32_t)(15u * k);
        }
        t18_dl_rounds += k; return 1;
    }
    return 0;
}
void t18_spi_find(void)
{
    t18_spi_pc = 0;
    for (uint32_t o = 0; o + sizeof SPI_LOOP <= T18_SRAM_SIZE; o += 4)
        if (ld32(t18_sram + o) == SPI_LOOP[0] && !memcmp(t18_sram + o, SPI_LOOP, sizeof SPI_LOOP)) { t18_spi_pc = 0xF8000000u + o; return; }
}
/* run from the loop top (*ppc == t18_spi_pc); 0 = not here (nothing done), 1 = ran: *ppc / *last = the next and the
 * last instruction, *stop = 1 when arm_run would return now (an interrupt it takes after a device access) */
static int spi_native(arm7_t *c, uint32_t *ppc, uint32_t *last, int32_t *left, uint32_t *fnz, uint32_t *fc, uint32_t *fv,
                      uint64_t base, int32_t left0, uint32_t mult, int *stop)
{
    uint32_t *R = c->r, L = *ppc, pc = L, lp = L;
    *stop = 0;
    if (c->watch || R[2] != 0xD0000000u || R[12] != 0xC0150000u || L - 0xF8000000u > T18_SRAM_SIZE - sizeof SPI_LOOP
        || memcmp(t18_sram + (L - 0xF8000000u), SPI_LOOP, sizeof SPI_LOOP)) return 0;
#define SPI_CYC() (base + (uint64_t)(uint32_t)(left0 - *left) * mult)
    int ran = 0;
    for (;;) {
        uint32_t i = (pc - L) >> 2, n = 1, npc = pc + 4, io = 0;
        if (ran && *left <= 0) break;                 /* arm_run stops after an instruction that used the cycles up */
        switch (i) {
        case 0: case 7: case 13: R[3] = NAT_RD64(); n = 3; io = 1; break;
        case 1: case 8: case 14: *fnz = R[3] & 1u; break;
        case 2: case 9: case 15: if (*fnz) { npc = pc - 8u; n = 3; } break;      /* bne: busy, read again */
        case 3: R[3] = NAT_RD0C(); n = 3; io = 1; break;
        case 4: R[4] += 1u; break;
        case 5: { uint32_t a = R[1], b = R[4], r = a - b; *fnz = r; *fc = a >= b; *fv = ((a ^ b) & (a ^ r)) >> 31; break; }
        case 6: if (!*fnz) { npc = pc + 8u + 0x44u; n = 3; } break;              /* beq: all bytes sent */
        case 10: { uint32_t a = R[5] + 1u; const uint8_t *m = tf_rd(a, 1);
                   if (!m) goto out;                                           /* not RAM: arm_run does it */
                   R[5] = a; R[3] = *m; n = 3; break; }
        case 11: NAT_WR08(R[3]); n = 2; io = 1; break;
        case 12: R[0] = R[6]; break;
        case 16: R[3] = NAT_RD04(); n = 3; io = 1; break;
        case 17: *fnz = R[3] & 8u; break;
        case 18: if (!*fnz) { npc = L; n = 3; t18_spi_bytes++; } break;          /* beq: next byte */
        default: goto out;
        }
        *left -= (int32_t)n; lp = pc; pc = npc; ran = 1;
        if (io) c->attn = c->irq_line | c->fiq_line | c->halted;   /* (as after rd32a / wr32) */
        if (io && (c->cyc_mult != mult || (c->attn && xj_attn_takes(c)))) { *stop = 1; break; }   /* (as arm_run's slow path) */
        if (pc - L >= sizeof SPI_LOOP) break;         /* left the loop (done, or the error path) */
    }
out:
#undef SPI_CYC
    if (!ran) return 0;
    *ppc = pc; *last = lp;
    return 1;
}
/* TamaNest 2026-12-03: the firmware's other SPI-flash byte loop (send one byte, keep the byte that comes back: reading
 * and copying flash, e.g. when the game saves an item it received through MyMeets), natively like spi_native. 25 words
 * (Magic EN at f8001f34): r2 = D0000000 (wait on +64 bit 0), r12 = C0150000, r4 = source - 1, r5 = destination - 1,
 * r0 = count, r6 = length, r7 / lr: the wait-for-answer counter and its limit. It is entered in the middle (f8001f54),
 * so any instruction of the loop is a start. Same device reads/writes in the same order at the same cycles. */
static const uint32_t SX_LOOP[25] = {
    0xe5923064u, 0xe3130001u, 0x1afffffcu, 0xe59c300cu, 0xe5e53001u, 0xe2800001u, 0xe1500006u, 0x0a000011u,
    0xe5923064u, 0xe3130001u, 0x1afffffcu, 0xe5f43001u, 0xe58c3008u, 0xe1a01007u,
    0xe5923064u, 0xe3130001u, 0x1afffffcu, 0xe59c3004u, 0xe3130008u, 0x0affffebu,
    0xe2813001u, 0xe151000eu, 0x8a000010u, 0xe1a01003u, 0xeafffff4u };
uint32_t t18_sx_pc, t18_sx_bytes;
void t18_sx_find(void)
{
    t18_sx_pc = 0;
    for (uint32_t o = 0; o + sizeof SX_LOOP <= T18_SRAM_SIZE; o += 4)
        if (ld32(t18_sram + o) == SX_LOOP[0] && !memcmp(t18_sram + o, SX_LOOP, sizeof SX_LOOP)) { t18_sx_pc = 0xF8000000u + o; return; }
}
static inline int sx_in(uint32_t pc) { return t18_sx_pc && pc - t18_sx_pc < sizeof SX_LOOP; }
/* run from *ppc (inside the loop); as spi_native */
static int sx_native(arm7_t *c, uint32_t *ppc, uint32_t *last, int32_t *left, uint32_t *fnz, uint32_t *fc, uint32_t *fv,
                     uint64_t base, int32_t left0, uint32_t mult, int *stop)
{
    uint32_t *R = c->r, L = t18_sx_pc, pc = *ppc, lp = pc;
    *stop = 0;
    if (c->watch || R[2] != 0xD0000000u || R[12] != 0xC0150000u || ((pc - L) & 3u) || L - 0xF8000000u > T18_SRAM_SIZE - sizeof SX_LOOP
        || memcmp(t18_sram + (L - 0xF8000000u), SX_LOOP, sizeof SX_LOOP)) return 0;
#define SX_CYC() (base + (uint64_t)(uint32_t)(left0 - *left) * mult)
    int ran = 0;
    for (;;) {
        uint32_t i = (pc - L) >> 2, n = 1, npc = pc + 4, io = 0;
        if (ran && *left <= 0) break;                 /* arm_run stops after an instruction that used the cycles up */
        switch (i) {
        case 0: case 8: case 14: R[3] = NAT_RD64(); n = 3; io = 1; break;
        case 1: case 9: case 15: *fnz = R[3] & 1u; break;
        case 2: case 10: case 16: if (*fnz) { npc = pc - 8u; n = 3; } break;     /* bne: busy, read again */
        case 3: R[3] = NAT_RD0C(); n = 3; io = 1; break;
        case 4: { uint32_t a = R[5] + 1u; uint8_t *m = mp_w(c, a, 1);             /* strb r3, [r5, #1]! */
                  if (!m) goto out;
                  *m = (uint8_t)R[3]; R[5] = a; n = 2; t18_sx_bytes++; break; }
        case 5: R[0] += 1u; break;
        case 6: { uint32_t a = R[0], b = R[6], r = a - b; *fnz = r; *fc = a >= b; *fv = ((a ^ b) & (a ^ r)) >> 31; break; }
        case 7: if (!*fnz) { npc = pc + 8u + 0x44u; n = 3; } break;              /* beq: all bytes done */
        case 11: { uint32_t a = R[4] + 1u; const uint8_t *m = tf_rd(a, 1);      /* ldrb r3, [r4, #1]! */
                   if (!m) goto out;
                   R[4] = a; R[3] = *m; n = 3; break; }
        case 12: NAT_WR08(R[3]); n = 2; io = 1; break;
        case 13: R[1] = R[7]; break;
        case 17: R[3] = NAT_RD04(); n = 3; io = 1; break;
        case 18: *fnz = R[3] & 8u; break;
        case 19: if (!*fnz) { npc = L; n = 3; } break;                           /* beq: answer there */
        case 20: R[3] = R[1] + 1u; break;
        case 21: { uint32_t a = R[1], b = R[14], r = a - b; *fnz = r; *fc = a >= b; *fv = ((a ^ b) & (a ^ r)) >> 31; break; }
        case 22: if (*fc && *fnz) { npc = pc + 8u + 0x40u; n = 3; } break;      /* bhi: gave up waiting */
        case 23: R[1] = R[3]; break;
        case 24: npc = L + 14u * 4u; n = 3; break;                               /* b: wait again */
        default: goto out;
        }
        *left -= (int32_t)n; lp = pc; pc = npc; ran = 1;
        if (io) c->attn = c->irq_line | c->fiq_line | c->halted;   /* (as after rd32a / wr32) */
        if (io && (c->cyc_mult != mult || (c->attn && xj_attn_takes(c)))) { *stop = 1; break; }   /* (as arm_run's slow path) */
        if (pc - L >= sizeof SX_LOOP) break;          /* left the loop */
    }
out:
#undef SX_CYC
    if (!ran) return 0;
    *ppc = pc; *last = lp;
    return 1;
}
#endif
#ifdef T18_PROF_CC
#define NATT(k, e) ({ uint32_t n0_ = t18_ccount(); int r_ = (e); t18_natcyc[k] += t18_ccount() - n0_; r_; })
#else
#define NATT(k, e) (e)
#endif
static __attribute__((noinline)) int exec_arm_slow(arm7_t *c, uint32_t op) { return exec_arm(c, op); }
static __attribute__((noinline)) uint32_t rd32a_slow(arm7_t *c, uint32_t a) { return rd32a(c, a); }
static void arm_run(arm7_t *c, uint64_t lim, uint32_t hpc, uint32_t ipc, uint32_t ppc)
{
    uint32_t *const R = c->r;
    tf_st st;
    st.lim = lim; st.hpc = hpc; st.ipc = ipc; st.ppc = ppc;
    uint32_t pc = R[15], fnz, fc, fv, fpage = 0xFFFFFFFFu, seq, op, p4 = pc + 4, n, npc;
#ifdef T18_XJIT
    xj_ctx xc;
    uint32_t xjr = 0;
    int xjok = t18_xjit_on && xj_init();
    if (xjok) { xc.kG = 0xF8000000u; xc.kHost = (uint32_t)(uintptr_t)t18_sram; xc.kF = 0x20000000u; xc.kF8M = 0x800000u;
                xc.kFblk = (uint32_t)(uintptr_t)t18_fblk; xc.kCond = (uint32_t)(uintptr_t)cond_table; xc.kSizeM3 = T18_SRAM_SIZE - 3u; }
#endif
    uintptr_t fhb = 0;
    int32_t left;
#define AF_ENTER() do { \
        st.base = c->cycles; st.mult = c->cyc_mult ? c->cyc_mult : 1u; \
        uint64_t sp_ = st.lim > st.base ? st.lim - st.base : 1u, g_; \
        if (sp_ < 0x80000000u) g_ = ((uint32_t)sp_ + st.mult - 1u) / st.mult; else g_ = (sp_ + st.mult - 1u) / st.mult; \
        st.left0 = g_ > 0x20000000u ? 0x20000000 : (int32_t)g_; left = st.left0; \
        uint32_t f_ = c->cpsr >> 28; fc = (f_ >> 1) & 1u; fv = f_ & 1u; \
        fnz = (f_ & 4u) ? 0u : (f_ & 8u) ? 0x80000000u : 1u; \
        if (c->note_fn && c->note_hi > c->note_lo) { st.nlo = c->note_lo; st.nhi = c->note_hi; } else { st.nlo = 0xFFFFFFFFu; st.nhi = 0; } \
        seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc); fpage = 0xFFFFFFFFu; } while (0)
#define AF_CYC() (st.base + (uint64_t)(uint32_t)(st.left0 - left) * st.mult)
#define AF_FLAGS() (c->cpsr = (c->cpsr & 0x0FFFFFFFu) | (tf_nib(fnz, fc, fv) << 28))
#define AF_SYNC() do { R[15] = p4; AF_FLAGS(); c->cycles = AF_CYC(); c->last_pc = pc; } while (0)
#define AF_RREG(x) ((x) == 15u ? p4 + 4u : R[x])
#define AF_ADDC(res, a, b, cin) do { uint32_t a_ = (a), b_ = (b), ci_ = (cin); res = a_ + b_ + ci_; fnz = res; fc = ci_ ? res <= a_ : res < a_; fv = ((a_ ^ res) & (b_ ^ res)) >> 31; } while (0)
#define AF_SUBC(res, a, b, cin) do { uint32_t a_ = (a), b_ = (b), ci_ = (cin); res = a_ + ~b_ + ci_; fnz = res; fc = ci_ ? res <= a_ : res < a_; fv = ((a_ ^ b_) & (a_ ^ res)) >> 31; } while (0)
    AF_ENTER();
    if ((c->cpsr >> 30) == 3u) goto slow;
#ifdef T18_XJIT
    if (xjok && left > 0) goto axjent;   /* (2026-12-03: as thumb_run) */
#endif
    for (;;) {
        if ((pc >> 16) != fpage) {
            uint32_t sr = pc - 0xF8000000u;
            if (sr < T18_SRAM_SIZE) { fpage = pc >> 16; fhb = (uintptr_t)t18_sram - 0xF8000000u; }
            else {
                sr = pc - 0x20000000u;
                const uint8_t *b = sr < 0x800000u ? t18_fblk[sr >> 16] : 0;
                if (!b) { p4 = pc + 4; AF_SYNC(); op = rd32a_slow(c, pc); goto slow_fetched; }
                fpage = pc >> 16; fhb = (uintptr_t)b - (pc & ~0xFFFFu);
            }
        }
        op = *(const uint32_t *)(fhb + (pc & ~3u));
        p4 = pc + 4;                                  /* exec_arm's "pc" (r15 reads p4 + 4) */
        T18P_N;
        TFS((pc - 0xF8000000u < T18_SRAM_SIZE) ? tfs_aram++ : tfs_arom++); TFS(tfs_pc(pc | 1u));
        npc = p4;
        {   uint32_t cond = op >> 28;
            if (cond != 14u && !((cond_table[tf_nib(fnz, fc, fv)] >> cond) & 1)) { n = 1; goto done; } }
        switch ((op >> 25) & 7) {
        case 0: case 1: {
            if ((op & 0x0FFFFFF0u) == 0x012FFF10u) {   /* BX */
                if ((op & 15u) == 15u) goto slow;
                uint32_t t = R[op & 15];
                n = 3;
                if (!(t & 1u)) { npc = t & ~3u; break; }
                /* to Thumb: finish here */
                left -= (int32_t)n;
                R[15] = t & ~1u; AF_FLAGS(); c->cpsr |= ARM7_T; c->cycles = AF_CYC(); c->last_pc = pc;
                return;
            }
            if (!(op & (1u << 25)) && ((op & 0x90u) == 0x90u || (op & 0x10u))) goto slow;   /* mul/swp/halfword, register shifts */
            uint32_t opc = (op >> 21) & 15, s = (op >> 20) & 1, rd = (op >> 12) & 15;
            if (rd == 15u || (opc >= 8u && opc <= 11u && !s)) goto slow;   /* writes pc, MRS/MSR */
            uint32_t op2, carry = fc, a;
            if (op & (1u << 25)) {
                uint32_t imm = op & 0xFF, rot = ((op >> 8) & 15) * 2;
                if (rot) { op2 = (imm >> rot) | (imm << (32 - rot)); carry = op2 >> 31; } else op2 = imm;
            } else {
                uint32_t v = AF_RREG(op & 15u), amt = (op >> 7) & 31;
                switch ((op >> 5) & 3) {
                case 0: if (amt) { carry = (v >> (32 - amt)) & 1u; v <<= amt; } op2 = v; break;
                case 1: if (!amt) { carry = v >> 31; op2 = 0; } else { carry = (v >> (amt - 1)) & 1u; op2 = v >> amt; } break;
                case 2: if (!amt) { carry = v >> 31; op2 = (uint32_t)((int32_t)v >> 31); } else { carry = (v >> (amt - 1)) & 1u; op2 = (uint32_t)((int32_t)v >> amt); } break;
                default: if (!amt) { carry = v & 1u; op2 = (v >> 1) | (fc << 31); } else { carry = (v >> (amt - 1)) & 1u; op2 = (v >> amt) | (v << (32 - amt)); } break;
                }
            }
            a = AF_RREG((op >> 16) & 15u);
            uint32_t res;
            switch (opc) {
            case 0: res = a & op2; if (s) { fnz = res; fc = carry; } R[rd] = res; break;
            case 1: res = a ^ op2; if (s) { fnz = res; fc = carry; } R[rd] = res; break;
            case 2: if (s) AF_SUBC(res, a, op2, 1u); else res = a - op2; R[rd] = res; break;
            case 3: if (s) AF_SUBC(res, op2, a, 1u); else res = op2 - a; R[rd] = res; break;
            case 4: if (s) AF_ADDC(res, a, op2, 0u); else res = a + op2; R[rd] = res; break;
            case 5: if (s) AF_ADDC(res, a, op2, fc); else res = a + op2 + fc; R[rd] = res; break;
            case 6: if (s) AF_SUBC(res, a, op2, fc); else res = a - op2 - !fc; R[rd] = res; break;
            case 7: if (s) AF_SUBC(res, op2, a, fc); else res = op2 - a - !fc; R[rd] = res; break;
            case 8: fnz = a & op2; fc = carry; break;
            case 9: fnz = a ^ op2; fc = carry; break;
            case 10: AF_SUBC(res, a, op2, 1u); (void)res; break;
            case 11: AF_ADDC(res, a, op2, 0u); (void)res; break;
            case 12: res = a | op2; if (s) { fnz = res; fc = carry; } R[rd] = res; break;
            case 13: res = op2; if (s) { fnz = res; fc = carry; } R[rd] = res; break;
            case 14: res = a & ~op2; if (s) { fnz = res; fc = carry; } R[rd] = res; break;
            default: res = ~op2; if (s) { fnz = res; fc = carry; } R[rd] = res; break;
            }
            n = 1; break;
        }
        case 2: case 3: {
            if ((op & (1u << 25)) && (op & 0x10u)) goto slow;
            uint32_t pre = (op >> 24) & 1, up = (op >> 23) & 1, byte = (op >> 22) & 1, w = (op >> 21) & 1, l = (op >> 20) & 1;
            uint32_t rn = (op >> 16) & 15, rd = (op >> 12) & 15, off;
            if (rd == 15u || (rn == 15u && (!pre || w))) goto slow;
            if (op & (1u << 25)) {
                uint32_t v = R[op & 15], amt = (op >> 7) & 31;
                if ((op & 15) == 15u) goto slow;
                switch ((op >> 5) & 3) {
                case 0: off = v << amt; break;
                case 1: off = amt ? v >> amt : 0; break;
                case 2: off = (uint32_t)((int32_t)v >> (amt ? amt : 31)); break;
                default: off = amt ? (v >> amt) | (v << (32 - amt)) : (v >> 1) | (fc << 31); break;
                }
            } else off = op & 0xFFF;
            uint32_t base = AF_RREG(rn), addr = pre ? (up ? base + off : base - off) : base;
            if (l) {
                uint32_t v;
                if (byte) { const uint8_t *m = tf_rd(addr, 1); if (!m) goto slow; v = *m; }
                else { const uint8_t *m = tf_rd(addr & ~3u, 4); if (!m) goto slow; v = ld32(m); uint32_t rot = (addr & 3u) * 8u; if (rot) v = (v >> rot) | (v << (32 - rot)); }
                if (!pre) R[rn] = up ? base + off : base - off; else if (w) R[rn] = addr;
                R[rd] = v; n = 3;
            } else {
                uint32_t aa = byte ? addr : addr & ~3u, sz = byte ? 1u : 4u, o2 = aa - 0xF8000000u;
                if (o2 >= T18_SRAM_SIZE - (sz - 1u) || TF_NOTE(aa, sz)) goto slow;
                if (byte) t18_sram[o2] = (uint8_t)R[rd]; else st32(t18_sram + o2, R[rd]);
                if (!pre) R[rn] = up ? base + off : base - off; else if (w) R[rn] = addr;
                n = 2;
            }
            break;
        }
        case 4: {
            uint32_t pre = (op >> 24) & 1, up = (op >> 23) & 1, sb = (op >> 22) & 1, w = (op >> 21) & 1, l = (op >> 20) & 1;
            uint32_t rn = (op >> 16) & 15, list = op & 0xFFFF;
            if (sb || rn == 15u || !list || (!l && (list & 0x8000u))) goto slow;
            uint32_t cnt = (uint32_t)__builtin_popcount(list), base = R[rn];
            uint32_t start = up ? (pre ? base + 4 : base) : (pre ? base - 4 * cnt : base - 4 * cnt + 4);
            uint32_t newbase = up ? base + 4 * cnt : base - 4 * cnt, o2 = start - 0xF8000000u;
            if ((start & 3u) || o2 >= T18_SRAM_SIZE || T18_SRAM_SIZE - o2 < 4u * cnt || (!l && TF_NOTE(start, 4u * cnt))) goto slow;
            uint8_t *m = t18_sram + o2;
            if (l) {
                if (w) R[rn] = newbase;
                for (uint32_t b = list & 0x7FFFu; b; b &= b - 1) { R[__builtin_ctz(b)] = ld32(m); m += 4; }
                if (list & 0x8000u) npc = ld32(m) & ~3u;
            } else {
                int first = 1;
                for (uint32_t b = list; b; b &= b - 1) {
                    uint32_t i = (uint32_t)__builtin_ctz(b), v = R[i];
                    if (i == rn && !first) v = newbase;
                    st32(m, v); m += 4; first = 0;
                }
                if (w) R[rn] = newbase;
            }
            n = cnt + 2; break;
        }
        case 5: {
            int32_t off = (int32_t)(op << 8) >> 6;
            if (op & (1u << 24)) R[14] = p4;
            npc = p4 + 4 + (uint32_t)off; n = 3; break;
        }
        default: goto slow;
        }
    done:
        TFS(tfs_afast++);
        left -= (int32_t)n;
        if (npc == p4) {
            pc = p4;
            if (__builtin_expect(pc == seq, 0)) {
#ifdef T18_XJIT
                if (pc == xjr) { xjr = 0; goto adisp; }
#endif
                break;
            }
            if (left <= 0) break;
            continue;
        }
        pc = npc;
#ifdef T18_XJIT
    adisp:
#endif
        if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) break;
#ifdef T18_XJIT
        /* a translated ARM block from here (as in thumb_run) */
    axjent:
        while (xjok && st.nhi == 0) {
            if (__builtin_expect(pc == t18_mc_pc, 0) && pc
                && st.hpc - pc >= 0x10u && st.ipc - pc >= 0x10u && st.ppc - pc >= 0x10u && NATT(0, mc_native(c, &pc, &left, &fnz, &fc, &fv))) {
                p4 = pc + 4;                              /* (the byte copy natively) */
                if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) goto af_out;
                seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc);
                continue;
            }
            if (__builtin_expect(pc == t18_dl_a || pc == t18_dl_b, 0) && pc
                && st.hpc - pc >= 0x40u && st.ipc - pc >= 0x40u && st.ppc - pc >= 0x40u && dl_native(c, &pc, &left, &fnz, &fc, &fv)) {
                p4 = pc + 4;                              /* (the Bluetooth module's delay loops natively) */
                if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) goto af_out;
                seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc);
                continue;
            }
            if (__builtin_expect(pc == t18_fp_pc, 0) && pc && fp_native(c, pc, left, st.hpc, st.ipc, st.ppc)) {
                left -= FP_CYC; fnz = 0; fc = 1; fv = 0;  /* (flags of its last "cmp r9, #0") */
                pc = R[14];
                if (pc & 1u) { R[15] = pc & ~1u; AF_FLAGS(); c->cpsr |= ARM7_T; c->cycles = AF_CYC(); c->last_pc = t18_fp_pc; return; }
                pc &= ~3u; p4 = pc + 4;
                if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) goto af_out;
                seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc);
                continue;
            }
            if (sx_in(pc) && st.hpc - t18_sx_pc >= sizeof SX_LOOP && st.ipc - t18_sx_pc >= sizeof SX_LOOP && st.ppc - t18_sx_pc >= sizeof SX_LOOP) {                              /* the flash send-and-receive loop natively */
                uint32_t lastpc; int stop;
                if (NATT(1, sx_native(c, &pc, &lastpc, &left, &fnz, &fc, &fv, st.base, st.left0, st.mult, &stop))) {
                    p4 = pc + 4;
                    if (stop) { R[15] = pc; AF_FLAGS(); c->cycles = AF_CYC(); c->last_pc = lastpc; return; }
                    if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) { p4 = lastpc + 4; goto af_out_pc; }
                    seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc);
                    continue;
                }
            }
            if (pc == t18_spi_pc) {                       /* the flash byte loop natively */
                uint32_t lastpc; int stop;
                if (NATT(2, spi_native(c, &pc, &lastpc, &left, &fnz, &fc, &fv, st.base, st.left0, st.mult, &stop))) {
                    p4 = pc + 4;
                    if (stop) { R[15] = pc; AF_FLAGS(); c->cycles = AF_CYC(); c->last_pc = lastpc; return; }
                    if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) { p4 = lastpc + 4; goto af_out_pc; }
                    seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc);
                    continue;
                }
            }
            if (__builtin_expect(st.hpc != xj_stops[0] || st.ipc != xj_stops[1] || st.ppc != xj_stops[2], 0)) {
                xj_unlink_all(); xj_stops[0] = st.hpc; xj_stops[1] = st.ipc; xj_stops[2] = st.ppc; t18_xj_stopflush++;
            }
            xj_ent *xb = xj_get(pc | 1u);
            if (xb && (st.hpc - pc - 1u < xb->len - 1u || st.ipc - pc - 1u < xb->len - 1u || st.ppc - pc - 1u < xb->len - 1u)) xb = xj_redo(pc | 1u);
            if (!xb) t18_xj_rej[0]++; else if (left < (int32_t)xb->maxcyc) t18_xj_rej[1]++;
            if (!xb || left < (int32_t)xb->maxcyc || st.hpc - pc - 1u < xb->len - 1u || st.ipc - pc - 1u < xb->len - 1u || st.ppc - pc - 1u < xb->len - 1u) break;
            xc.fnz = fnz; xc.fc = fc; xc.fv = fv; xc.cyc = 0; xc.left = left;
            xc.base = st.base; xc.left0 = st.left0; xc.mult = st.mult; xc.stop = 0;
            if (pc != t18_spi_pc && !sx_in(pc) && pc != t18_mc_pc && pc != t18_fp_pc && pc != t18_dl_a && pc != t18_dl_b && pc != st.hpc && pc != st.ipc && pc != st.ppc) xj_dispadd(pc | 1u, xb);
            {
            #ifdef T18_PROF_CC
            uint32_t xc0_ = t18_ccount();
            #endif
            xb->fn(c, &xc, xb->body);
            #ifdef T18_PROF_CC
            t18_xj_excyc += t18_ccount() - xc0_;
            #endif
            }
            fnz = xc.fnz; fc = xc.fc; fv = xc.fv;
            t18_xj_runs++;
            if (__builtin_expect((c->cpsr & ARM7_T) != 0, 0)) {
                /* (2026-12-03) the chain switched to Thumb and ended in a Thumb block (odd = back to ARM) */
                left -= (int32_t)xc.cyc;
                if (xc.slot == 1u) xj_stale(xc.npc & ~1u);
                if (xc.slot == 2u) xj_setio(xc.npc & ~1u);
                if (xc.slot != 3u && (xc.npc & 1u)) { c->cpsr &= ~ARM7_T; pc = xc.npc & ~3u; p4 = pc + 4; if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) goto af_out; continue; }
                R[15] = xc.npc & ~1u; AF_FLAGS(); c->cycles = AF_CYC(); c->last_pc = xc.npc;
                return;
            }
#ifdef T18_PROF_CC
            {   extern uint32_t t18_xj_why[8]; t18_xj_why[7]++; extern uint32_t t18_xj_aslot[8]; t18_xj_aslot[xc.slot > 3u ? (xc.cyc == 0 && xc.npc == pc ? 5 : 4) : xc.slot]++; }
#endif
            if (xc.slot == 1u) { xj_stale(xc.npc | 1u); xc.slot = 0; }
            if (xc.slot == 2u) { xc.slot = 0; xjr = xc.npc + 4u; xj_setio(xc.npc | 1u); }
            if (xc.cyc == 0 && xc.npc == pc) break;           /* left at its first instruction: arm_run runs it */
            left -= (int32_t)xc.cyc;
            if (xc.slot == 3u) { R[15] = xc.npc; AF_FLAGS(); c->cycles = AF_CYC(); c->last_pc = xc.npc - 4u; return; }
            if (xc.npc & 1u) {                                /* BX to Thumb: finish here, as arm_run does */
                xj_dynmark(xc.slot);
                R[15] = xc.npc & ~1u; AF_FLAGS(); c->cpsr |= ARM7_T; c->cycles = AF_CYC(); c->last_pc = pc;
                return;
            }
            pc = xc.npc; p4 = pc + 4;
            if (xc.slot) {
                xj_ent *tb = xj_find(pc | 1u);
                if (tb && tb->fn && pc != t18_spi_pc && !sx_in(pc) && pc != t18_mc_pc && pc != t18_fp_pc && pc != t18_dl_a && pc != t18_dl_b && pc != st.hpc && pc != st.ipc && pc != st.ppc
                    && st.hpc - pc - 1u >= tb->len - 1u && st.ipc - pc - 1u >= tb->len - 1u && st.ppc - pc - 1u >= tb->len - 1u)
                    xj_link(xc.slot, tb);
                else xj_dynmark(xc.slot);
            }
            if (pc == st.hpc || pc == st.ipc || pc == st.ppc || left <= 0) goto af_out;
        }
        if (xjr - pc - 1u < tf_next_stop(pc, st.hpc, st.ipc, st.ppc) - pc - 1u) { seq = xjr; continue; }
#endif
        seq = tf_next_stop(pc, st.hpc, st.ipc, st.ppc);
        continue;
    slow:
        p4 = pc + 4;
        AF_SYNC();
        if (!(fpage == (pc >> 16))) op = rd32a_slow(c, pc);
    slow_fetched:
        TFS(tfs_aslow++); TFS(tfs_aslowk[(op >> 25) & 7]++);
        { T18P_BEGIN; n = (uint32_t)exec_arm_slow(c, op); T18P_END(4); }
        c->cycles += (uint64_t)(n * c->cyc_mult);
        pc = R[15];
        if ((__builtin_expect(c->attn, 0) && XJ_ATTN(c)) || (c->cpsr & ARM7_T) || pc == st.hpc || pc == st.ipc || pc == st.ppc || c->cycles >= st.lim) { c->last_pc = p4 - 4; return; }
        AF_ENTER();
        if ((c->cpsr >> 30) == 3u) goto slow;
#ifdef T18_XJIT
        if (pc == xjr || (xjok && pc != p4)) { xjr = 0; goto adisp; }
        if (xjr - pc - 1u < seq - pc - 1u) seq = xjr;
#endif
    }
#ifdef T18_XJIT
af_out:
    if (0) { af_out_pc: R[15] = pc; AF_FLAGS(); c->cycles = AF_CYC(); c->last_pc = p4 - 4; return; }
#endif
    R[15] = pc; AF_FLAGS(); c->cycles = AF_CYC(); c->last_pc = p4 - 4;
#undef AF_ENTER
#undef AF_CYC
#undef AF_FLAGS
#undef AF_SYNC
#undef AF_RREG
#undef AF_ADDC
#undef AF_SUBC
}
#endif

#ifdef T18_PROF
void t18_prof(uint32_t pc, uint32_t thumb);
#endif
#ifdef T18_JIT
uint32_t t18_interp[2];              /* interpreted instructions: Thumb, ARM */
#endif
/* ---- idle loops ----
 * The firmware polls in a tight main loop. Now and then one round is run watched: from the
 * current pc until the same pc comes back. If the round ends with the same registers, leaves
 * SRAM as it was, writes no device and reads only registers that hold still until the next
 * event, every further round does exactly the same. Whole rounds up to the target are then
 * skipped (only the cycles move on); the rest runs normally, so interrupts come at the same
 * instruction as without skipping. */
#ifndef T18_IDLE_DEFAULT
#define T18_IDLE_DEFAULT 1
#endif
int t18_idle_on = T18_IDLE_DEFAULT;
#ifdef T18_IDLE_CNT
uint32_t t18_idle_cnt[4];   /* tries at the idle pc / elsewhere, master cycles stepped in them */
#endif
int t18_jit_off;                     /* 1: interpreter only (for tests) */
#ifdef T18_IDLE_PASS
uint64_t t18_run_tgt;               /* target of the current run (t18_jit_link: idle pc tried in this run) */
#endif
#ifndef W_LOG
#define W_LOG 32   /* test43 fix: 64 did not fit the hole any more; 32 measured the same */
#endif
#ifdef T18_IDLE_DEEP
/* 1.6.8 test: also longer loops (the main loop of the pet screens, about 1200 instructions a round, calls
 * included); the round ends at the first return to the start pc with the same registers */
#define W_MAXI T18_IDLE_DEEP
#else
#define W_MAXI 600
#endif
static uint32_t w_off[W_LOG], w_old[W_LOG]; static int w_n, w_bad;
uint32_t t18_w_bad_addr;
static arm7_rd_fn w_rd0; static arm7_wr_fn w_wr0; static arm7_t *w_c;
static void watch_log(uint32_t o) {
    o &= ~3u;
    for (int i = 0; i < w_n; i++) if (w_off[i] == o) return;
    if (w_n == W_LOG) { w_bad = 1; t18_w_bad_addr = 0xEEEEEEEE; return; }
    w_off[w_n] = o; w_old[w_n] = ld32(t18_sram_rp(o)); w_n++;
}
static uint32_t w_rd(void *ctx, uint32_t a, int size) {
    if (!w_c->io_stable || !w_c->io_stable(ctx, a)) { w_bad = 1; t18_w_bad_addr = a; }
#ifdef T18_IDLE_MEMO
    { uint32_t v = w_rd0(ctx, a, size); rm_add(a, (uint32_t)size | 0x10u, v); return v; }
#else
    return w_rd0(ctx, a, size);
#endif
}
static void w_wr(void *ctx, uint32_t a, uint32_t v, int size) { w_bad = 1; t18_w_bad_addr = a | 1; w_wr0(ctx, a, v, size); }
#ifdef T18_IDLE_MEMO
/* 1.6.8 (test43): the last idle round that could be skipped, with every value it read (memory and the
 * registers that hold still). In the living room the round was stepped through again ~900 times a second
 * (single steps, a quarter of the time). Same start (pc, registers) and the same values to read now means
 * the same round: it is skipped without stepping. Reads of what the round wrote itself do not match and
 * only cost the memo. */
#ifndef RM_N
#define RM_N 48
#endif
static uint32_t rm_a[RM_N], rm_v[RM_N]; static uint8_t rm_n8[RM_N]; static int rm_n, rm_over;   /* rm_over also: not logging in this try */
static uint32_t rm_pc, rm_cpsr, rm_r[16], rm_round, rm_ok, rm_mult, rm_fgen;
extern uint32_t t18_flash_gen;
static void rm_add(uint32_t a, uint32_t n, uint32_t v) {
    if (rm_over) return;
    for (int i = 0; i < rm_n; i++) if (rm_a[i] == a && rm_n8[i] == n) return;
    if (rm_n == RM_N) { rm_over = 1; return; }
    rm_a[rm_n] = a; rm_n8[rm_n] = (uint8_t)n; rm_v[rm_n] = v; rm_n++;
}
static void w_rlog(uint32_t a, uint32_t n, const uint8_t *m) {
    if (rm_over || a - 0x20000000u < 0x800000u) return;  /* the flash: checked as a whole (t18_flash_gen) */
    uint32_t v = ldn(m, n); rm_add(a, n, v);
}
#endif
#ifdef T18_JIT
void t18_jit_idle_pc(arm7_t *c, uint32_t pc);
#endif
uint32_t t18_ipc_skip, t18_ipc_fail;   /* (reset with t18_idle_reset at a game start) */
void t18_idle_reset(void) { t18_ipc_skip = t18_ipc_fail = 0; }
static void idle_try(arm7_t *c, uint64_t target) {
    uint32_t r0[16], cpsr0 = c->cpsr, p0 = c->r[15];
    uint64_t start = c->cycles;
    int ok = 0, at_pc = p0 == c->idle_pc;
#ifdef T18_IDLE_CNT
    extern uint32_t t18_idle_cnt[4]; t18_idle_cnt[at_pc ? 0 : 1]++; uint64_t ic_c0 = c->cycles;
#endif
    memcpy(r0, c->r, sizeof r0);
#ifdef T18_IDLE_MEMO
    if (rm_ok && rm_pc == p0 && rm_cpsr == cpsr0 && rm_mult == c->cyc_mult && rm_fgen == t18_flash_gen
        && !memcmp(rm_r, r0, sizeof r0) && c->cycles < target
        && (target - c->cycles) / rm_round >= 1u) {
        int same = 1;
        for (int i = 0; i < rm_n && same; i++) {
            uint32_t v = 0, n = rm_n8[i] & 7u;
            if (rm_n8[i] & 0x10u) v = c->rd(c->ctx, rm_a[i], (int)n);      /* a register that holds still */
            else { const uint8_t *m = mp_r(rm_a[i], n); if (!m) { same = 0; break; } v = ldn(m, n); }
            if (v != rm_v[i]) same = 0;
        }
        if (same && !c->attn) {
            uint64_t k = (target - c->cycles) / rm_round;
            c->cycles += k * rm_round; c->idle_cycles += k * rm_round; c->idle_skipped += k * rm_round;
            c->idle_win = target; c->idle_fail = 0; c->idle_next = c->cycles + 400000u;
            return;
        }
    }
    rm_n = 0; rm_over = !at_pc;                         /* only rounds at the known idle pc are kept */
#endif
    w_n = 0; w_bad = 0; w_c = c; w_rd0 = c->rd; w_wr0 = c->wr;
    c->rd = w_rd; c->wr = w_wr; c->watch = 1;
#ifdef T18_IDLE_CAP
    /* 1.6.8: a try away from the known idle pc stops after T18_IDLE_CAP instructions (every idle round found in
     * the test scripts had fewer than 128; the egg and call scenes tried 600 single steps about 50 times a second
     * without ever finding one) */
    extern int t18_new_off;
    int wmax = at_pc || t18_new_off ? W_MAXI : T18_IDLE_CAP;
#else
    int wmax = W_MAXI;
#endif
    for (int n = 0; n < wmax && !c->attn && c->cycles < target && !w_bad; n++) {
#ifdef T18_HLE_FILL
        if (c->r[15] == t18_hle_pc) break;              /* the fill: not idle, arm7_run does it natively */
#endif
#ifdef T18_IDLE_RUN
        /* test14: one instruction through arm7_run (in the PRAM) instead of arm7_step (in the flash window:
         * on the device a quarter of the time while the pet calls) */
        arm7_run(c, c->cycles + 1u);
#else
        arm7_step(c);
#endif
#ifdef T18_IDLE_DBG
        { extern unsigned long long t18_idle_steps; t18_idle_steps++; }
#endif
#ifdef T18_IDLE_DEEP
        if (c->r[15] == p0 && c->cpsr == cpsr0 && !memcmp(c->r, r0, sizeof r0)) { ok = 1; break; }
#else
        if (c->r[15] == p0) { ok = 1; break; }
#endif
    }
    c->rd = w_rd0; c->wr = w_wr0; c->watch = 0;
    if (ok && !w_bad && c->cpsr == cpsr0 && !memcmp(c->r, r0, sizeof r0) && c->cycles > start) {
        for (int i = 0; i < w_n; i++) if (memcmp(&w_old[i], t18_sram_rp(w_off[i]), 4)) { ok = 0;
#ifdef T18_IDLE_DBG
            t18_w_bad_addr = 0xF8000000u + w_off[i];
#endif
            break; }
    } else ok = 0;
#ifdef T18_IDLE_DBG
    { extern void t18_idle_dbg(int why, uint32_t p0, arm7_t *c, const uint32_t *r0);
      t18_idle_dbg(ok ? 0 : w_bad ? 2 : c->attn ? 5 : c->cycles >= target ? 6 : c->r[15] != p0 ? 1 : c->cpsr != cpsr0 ? 3 : memcmp(c->r, r0, sizeof r0) ? 4 : 7, p0, c, r0); }
#endif
#ifdef T18_IDLE_CNT
    t18_idle_cnt[at_pc ? 2 : 3] += (uint32_t)(c->cycles - ic_c0);
#endif
    c->idle_win = target;                               /* idle_pc: once per run */
#if defined(T18_IDLE_DISARM) && defined(T18_JIT)
    /* 1.6.8: the known idle pc stays a stop for the translated code (no links into it), also while the
     * firmware is busy there (the pet calling: 7000 trips through the dispatcher a second). After
     * T18_IDLE_DISARM failed tries in a row it is given up; the tries elsewhere find it again when it is idle. */
    { static uint32_t pcfail;
      if (ok) pcfail = 0;
      else if (at_pc && !c->attn && c->cycles < target && ++pcfail >= T18_IDLE_DISARM && !t18_new_off) { pcfail = 0; c->idle_pc = 0; t18_jit_idle_pc(c, 0); } }
#endif
#ifdef T18_IDLE_MEMO
    rm_ok = 0;
    if (ok && !rm_over && c->cycles - start < 0x7FFFFFFFu) { rm_ok = 1; rm_pc = p0; rm_cpsr = cpsr0; memcpy(rm_r, r0, sizeof r0); rm_round = (uint32_t)(c->cycles - start);
        rm_mult = c->cyc_mult; rm_fgen = t18_flash_gen; }
#endif
    if (ok) {
        uint64_t round = c->cycles - start, k = c->cycles < target ? (target - c->cycles) / round : 0;
        c->cycles += k * round; c->idle_cycles += k * round; c->idle_skipped += k * round;
        c->idle_fail = 0; c->idle_next = c->cycles + 400000u; t18_ipc_fail = 0; t18_ipc_skip = 0;
        if (p0 != c->idle_pc) {
            c->idle_pc = p0;
#ifdef T18_JIT
            t18_jit_idle_pc(c, p0);
#endif
        }
    } else if (at_pc) {
        if (c->cycles < target && !c->attn) { if (t18_ipc_fail < 5) t18_ipc_fail++; t18_ipc_skip = (1u << t18_ipc_fail) - 1u; }
    } else if (!at_pc) {
        if (c->cycles >= target || c->attn) c->idle_next = c->cycles + 1000u;   /* cut short: try again soon */
        else {
#ifdef T18_IDLE_BACKOFF
            /* test14: a loop that is not idle (the pet's sprite loop while it calls) was tried every 5 ms, each
             * time up to 600 single steps (on the device from the flash window: a quarter of the time). Now up to
             * every 85 ms; a known idle loop is still tried every time (idle_pc). */
            if (c->idle_fail < T18_IDLE_BACKOFF) c->idle_fail++;
#else
            if (c->idle_fail < 8) c->idle_fail++;
#endif
            c->idle_next = c->cycles + (2000u << c->idle_fail);
        }
    }
}
#ifdef T18_PROF_GPC
/* test: the interpreter's code lies between these (exec_arm, arm7_run with exec_thumb; checked in the map) */
const uintptr_t t18_interp_lo = (uintptr_t)exec_arm, t18_interp_hi = (uintptr_t)idle_try;
#endif
#ifdef T18_KEY_NOIDLE
/* 1.6.13 test11: after a key changed, no idle loops are skipped for a while (t18soc.c sets it): skipped, the game saw
 * a key pressed in the second half of its half-second step only one step later (about 1 s instead of 0.2 s) */
uint64_t t18_idle_hold;
#endif
static inline int idle_due(arm7_t *c, uint64_t target) {
    if (!t18_idle_on || c->attn) return 0;
#ifdef T18_KEY_NOIDLE
    if (c->cycles < t18_idle_hold) return 0;
#endif
#ifdef T18_IDLE_RUN
    if (c->watch) return 0;                             /* stepping inside idle_try */
#endif
    if (c->r[15] == c->idle_pc) {
        if (c->idle_win == target) return 0;
        /* (2026-12-03) after failed tries at the known idle pc, skip some runs before trying again (the owner's pet scene:
         * the main loop there is busy nearly always, each try single-steps a whole round: ~14% of the ESP) */
        if (t18_ipc_skip) { t18_ipc_skip--; c->idle_win = target; return 0; }
        return 1;
    }
    return c->cycles >= c->idle_next;
}

#ifdef T18_HLE_FILL
#include "t18hle.c"
#endif
/* Run until cycles >= target. Interrupts are taken before each instruction. */
int64_t arm7_run(arm7_t *c, uint64_t target) {
    uint64_t start = c->cycles;
    /* the clock (cyc_mult) may change inside the run: read it per instruction */
    c->attn = c->irq_line | c->fiq_line | c->halted;
#ifdef T18_JIT
    uint64_t jt_until = 0;
#endif

    while (c->cycles < target) {
        if (__builtin_expect(c->attn, 0)) {
            if (c->fiq_line && !(c->cpsr & ARM7_F)) {
                c->halted = 0;
                arm7_exception(c, M_FIQ, 0x1C, c->r[15] + 4);
            } else if (c->irq_line && !(c->cpsr & ARM7_I)) {
                c->halted = 0;
                arm7_exception(c, M_IRQ, 0x18, c->r[15] + 4);   /* lr_irq = next instruction + 4 */
            }
            if (c->halted) { c->idle_cycles += target - c->cycles; c->cycles = target; break; }
            c->attn = c->irq_line | c->fiq_line;
        }
#if defined(T18_HLE_FILL) && defined(T18_HLE_CHECK)
        t18_hle_chk(c);
#elif defined(T18_HLE_FILL)
        /* before the idle check: idle_try would step the routine's own code from here */
        if (c->r[15] == t18_hle_pc && (c->cpsr & ARM7_T)) { T18P_BEGIN; int hf = t18_hle_fill(c, target); T18P_END(1); if (hf) continue; }
        if (c->r[15] == t18_pix_pc && (c->cpsr & ARM7_T)) { T18P_BEGIN; int hp = t18_hle_pix(c); T18P_END(1); if (hp) continue; }
#endif
#ifdef T18_MEMO
        if (c->r[15] == t18_memo_pc && t18_memo_pc && (c->cpsr & ARM7_T) && !c->watch) {
            uint32_t mpc, mnz, mcyc;
            uint64_t left_ = target > c->cycles ? (target - c->cycles) / c->cyc_mult : 0;
            if (!c->attn && mm_try(c, c->cpsr >> 28, left_ > 0x7FFFFFFFu ? 0x7FFFFFFF : (int32_t)left_, c->idle_pc, t18_hle_pc, t18_pix_pc, &mpc, &mnz, &mcyc)) {
                c->r[15] = mpc; c->cpsr = (c->cpsr & 0x0FFFFFFFu) | (mnz << 28); c->cycles += (uint64_t)mcyc * c->cyc_mult; continue;
            }
            if (mm_want && !c->attn) { mm_record(c, target); continue; }
        }
#endif
        if (idle_due(c, target)) { T18P_BEGIN; idle_try(c, target); T18P_END(2); continue; }
#ifdef T18_JIT
        /* stop at the next idle check, so a chained loop comes back to it */
#ifdef T18_IDLE_RUN
        if (!t18_jit_off && c->cycles >= jt_until && !c->watch) {
#else
        if (!t18_jit_off && c->cycles >= jt_until) {
#endif
            uint64_t t = !t18_idle_on || c->idle_next <= c->cycles || target < c->idle_next ? target : c->idle_next;
#ifdef T18_SEQ_FAST
            extern uint32_t t18_jseq, t18_jstuck;
            uint32_t pcs = c->r[15];
            if (pcs == t18_jseq && pcs != t18_jstuck) t18_jseq = pcs + ((c->cpsr & ARM7_T) ? 2u : 4u);
            else
#endif
            {
#ifdef T18_IDLE_PASS
            { extern uint64_t t18_run_tgt; t18_run_tgt = target; }
#endif
            int r = t18_jit_try(c, t);
            if (r == 1) continue;
            if (r == 2) jt_until = t;                   /* too little left for a block: interpret up to there */
            }
        }
#endif
#ifdef T18_FAST_LOOP
        /* TamaNest 2026-11-26: the checks above only need to run again when something they look at can have changed:
         * a device access (attn), the pc reaching the picture fill or the known idle loop, or the time of the next idle
         * check / the end of the run. Until then instructions run back to back. Same results as the loop below. */
        {
            /* (2026-12-05) not while an interrupt waits (attn): idle_due does not run then, so a passed idle_next stayed in the
             * past and every instruction came back here (the On saves with interrupts off and the timer's waiting: ~35
             * trips through this loop per 2 flash bytes, nothing translated ran) */
            uint64_t lim = t18_idle_on && !c->attn && c->idle_next < target ? c->idle_next : target;
            uint32_t hpc = 1u, ppc = 1u;
#ifdef T18_HLE_FILL
            hpc = t18_hle_pc; ppc = t18_pix_pc;
#endif
            uint32_t ipc = c->idle_pc;
            int cyc;
            T18P_BEGIN;
#ifdef T18_PROF_CC
            { extern uint32_t t18_runs[4]; t18_runs[2]++; }
#endif
            do {
                T18P_N;
                uint32_t pc = c->r[15];
                c->last_pc = pc;
#ifdef T18_THUMB_FAST
                if (c->cpsr & ARM7_T) {
#ifdef T18_PROF_CC
                    extern uint32_t t18_runs[4]; t18_runs[0]++;
#endif
                    thumb_run(c, lim, hpc, ipc, ppc); }
                else
#else
                if (c->cpsr & ARM7_T) { c->r[15] = pc + 2; cyc = exec_thumb(c, rd16(c, pc)); c->cycles += (uint32_t)cyc * c->cyc_mult; }
                else
#endif
#ifdef T18_ARM_FAST
                if (1) { TFS(tfs_arm++);
#ifdef T18_PROF_CC
                    extern uint32_t t18_runs[4]; extern uint64_t t18_armcyc; t18_runs[1]++; uint32_t a0_ = t18_ccount();
#endif
                    arm_run(c, lim, hpc, ipc, ppc);
#ifdef T18_PROF_CC
                    t18_armcyc += t18_ccount() - a0_;
#endif
                }
                else
#endif
                { TFS(tfs_arm++); c->r[15] = pc + 4; uint32_t aop_ = rd32a(c, pc);
#ifdef T18_TF_STATS
                  { uint32_t k_ = (aop_ >> 25) & 7; if (k_ < 2 && (aop_ & 0x90) == 0x90 && !(aop_ & (1u << 25))) k_ = 8; else if ((aop_ & 0x0FFFFFF0) == 0x012FFF10) k_ = 9;
                    tfs_acls[k_]++; if (k_ < 2) { tfs_adp[(aop_ >> 21) & 15]++; if (!(aop_ & (1u << 25)) && (aop_ & 0x10)) tfs_ashreg++; }
                    if ((aop_ >> 28) != 14) tfs_acond++; }
#endif
                  cyc = exec_arm(c, aop_); c->cycles += (uint32_t)cyc * c->cyc_mult; }
                if (__builtin_expect(c->attn, 0)) break;
                pc = c->r[15];
                if (pc == hpc || pc == ipc || pc == ppc) break;
#ifdef T18_MEMO
                if (pc == t18_memo_pc && mm_want) break;   /* (the checks above record the pass) */
#endif
            } while (c->cycles < lim);
            T18P_END(0);
            continue;
        }
#endif
        uint32_t pc = c->r[15];
        c->last_pc = pc;
        int cyc;
#if defined(T18_JIT) && !defined(T18_NO_INTERP_CNT)
        t18_interp[(c->cpsr & ARM7_T) ? 0 : 1]++;
#endif
#ifdef T18_IPC_HIST   /* test only: which guest pcs the interpreter runs (pc, count) x 1024 at 0x20008000 */
        { volatile uint32_t *h = (volatile uint32_t *)0x20008000u + 2u * ((pc >> 1) & 1023u);
          if (h[0] == pc) h[1]++; else if (!h[1] || --h[1] == 0) { h[0] = pc; h[1] = 1; } }
#endif
#ifdef T18_PROF
        t18_prof(pc, c->cpsr & ARM7_T);
#endif
#if defined(T18_FP_TEST) && defined(T18_THUMB_FAST)
        /* (Mac test only: VERIFY=1 runs every eligible call interpreted and checks what fp_native would have done) */
        {
            static int vf_on = -1, act; static uint32_t r0[16], cp0, a0, d0[2], o0[2], ret0, sp0, mult0; static uint64_t cy0;
            static uint32_t n_ok, n_irq, n_bad, n_regdiff[16], n_flagdiff;
            extern uint32_t g_progs; static uint32_t pg0;
            if (vf_on < 0) { vf_on = getenv("VERIFY") != NULL; if (vf_on) atexit(fp_vf_report); }
            if (vf_on) {
                if (act && pc == (ret0 & ~1u) && c->r[13] == sp0 && (((c->cpsr & ARM7_T) != 0) == ((ret0 & 1u) != 0))) {
                    act = 0; int bad = 0;
                    uint64_t used = (c->cycles - cy0) / (mult0 ? mult0 : 1u);
                    uint8_t f0 = t18_flash_rd(a0 & 0x7FFFFFu), f1 = t18_flash_rd((a0 + 1u) & 0x7FFFFFu);
                    if (f0 != (uint8_t)(o0[0] & d0[0]) || f1 != (uint8_t)(o0[1] & d0[1]) || g_progs - pg0 != 2u) bad = 1;
                    if (c->r[0] != 0) bad = 1;
                    for (int i = 4; i < 12; i++) if (c->r[i] != r0[i]) { n_regdiff[i]++; bad = 1; }
                    if (c->r[1] != 0xD0000000u) n_regdiff[1]++;
                    if (c->r[2] != 1u) n_regdiff[2]++;
                    if (c->r[3] != 0u) n_regdiff[3]++;
                    if (c->r[12] != 0xC0150000u) n_regdiff[12]++;
                    if ((c->cpsr >> 28) != 6u) n_flagdiff++;
                    if (bad) { if (n_bad++ < 5) fprintf(stderr, "FPVF bad at %06x: flash %02x %02x (want %02x %02x) progs %u r0 %08x used %llu\n", a0, f0, f1, (uint8_t)(o0[0] & d0[0]), (uint8_t)(o0[1] & d0[1]), g_progs - pg0, c->r[0], (unsigned long long)used); }
                    else if (used == FP_CYC) n_ok++; else { n_irq++; if (n_irq < 4) fprintf(stderr, "FPVF interrupted call: %llu cycles\n", (unsigned long long)used); }
                }
                if (!act && pc == t18_fp_pc && pc && !(c->cpsr & ARM7_T) && !c->watch && c->r[2] == 2u && (c->r[0] & 0xFFu) <= 0xFEu
                    && !memcmp(t18_sram + (pc - 0xF8000000u), FP_HEAD, sizeof FP_HEAD)) {
                    const uint8_t *d = tf_rd(c->r[1], 1), *d1 = tf_rd(c->r[1] + 1u, 1);
                    if (d && d1) {
                        act = 1; memcpy(r0, c->r, sizeof r0); cp0 = c->cpsr; a0 = c->r[0] & 0xFFFFFFu; d0[0] = *d; d0[1] = *d1;
                        o0[0] = t18_flash_rd(a0 & 0x7FFFFFu); o0[1] = t18_flash_rd((a0 + 1u) & 0x7FFFFFu);
                        ret0 = c->r[14]; sp0 = c->r[13]; cy0 = c->cycles; mult0 = c->cyc_mult; pg0 = g_progs;
                    }
                }
                vf_ok = n_ok; vf_irq = n_irq; vf_bad = n_bad; vf_flag = n_flagdiff; memcpy(vf_reg, n_regdiff, sizeof vf_reg);
            }
        }
#endif
#if defined(T18_FP_TEST) && defined(T18_THUMB_FAST)
        /* (Mac test only: fp_native in the plain interpreter loop; on the device it runs in arm_run) */
        if (pc == t18_fp_pc && pc && !(c->cpsr & ARM7_T) && !getenv("NOFP")) {
            uint64_t sp_ = target > c->cycles ? (target - c->cycles) / (c->cyc_mult ? c->cyc_mult : 1u) : 0;
            if (fp_native(c, pc, sp_ > 0x1000000u ? 0x1000000 : (int32_t)sp_, 1u, 1u, 1u)) {
                c->cycles += (uint64_t)FP_CYC * c->cyc_mult; c->cpsr = (c->cpsr & 0x0FFFFFFFu) | 0x60000000u;
                uint32_t l = c->r[14]; if (l & 1u) { c->cpsr |= ARM7_T; c->r[15] = l & ~1u; } else c->r[15] = l & ~3u;
                continue;
            }
        }
#endif
        if (c->cpsr & ARM7_T) { c->r[15] = pc + 2; cyc = exec_thumb(c, rd16(c, pc)); }
        else { c->r[15] = pc + 4; cyc = exec_arm(c, rd32a(c, pc)); }
#if defined(T18_HLE_FILL) && defined(T18_HLE_CHECK)
        if (hle_own(pc)) t18_hle_own += (uint32_t)cyc;
#endif
#ifdef T18_CYC32
        c->cycles += (uint32_t)cyc * c->cyc_mult;      /* 1.6.8: 32-bit product (cyc is small) */
#else
        c->cycles += (uint64_t)cyc * c->cyc_mult;
#endif
    }
    return (int64_t)(c->cycles - start);
}
/* one instruction (the JIT uses it for what it does not translate) */
int arm7_step(arm7_t *c) {
    uint32_t pc = c->r[15];
    c->last_pc = pc;
    int cyc;
    if (c->cpsr & ARM7_T) { c->r[15] = pc + 2; cyc = exec_thumb(c, rd16(c, pc)); }
    else { c->r[15] = pc + 4; cyc = exec_arm(c, rd32a(c, pc)); }
    c->cycles += (uint64_t)cyc * c->cyc_mult;
    return cyc;
}

void arm7_save(arm7_t *c, arm7_state_t *s) {
    memset(s, 0, sizeof(*s));
    memcpy(s->r, c->r, sizeof(s->r)); s->cpsr = c->cpsr; s->spsr = c->spsr;
    memcpy(s->bank_usr, c->bank_usr, sizeof(s->bank_usr)); memcpy(s->bank_fiq, c->bank_fiq, sizeof(s->bank_fiq));
    memcpy(s->bank_irq, c->bank_irq, 8); memcpy(s->bank_svc, c->bank_svc, 8); memcpy(s->bank_abt, c->bank_abt, 8); memcpy(s->bank_und, c->bank_und, 8);
    s->spsr_fiq = c->spsr_fiq; s->spsr_irq = c->spsr_irq; s->spsr_svc = c->spsr_svc; s->spsr_abt = c->spsr_abt; s->spsr_und = c->spsr_und;
    s->cycles = c->cycles; s->halted = c->halted;
}
void arm7_load(arm7_t *c, const arm7_state_t *s) {
    memcpy(c->r, s->r, sizeof(s->r)); c->cpsr = s->cpsr; c->spsr = s->spsr;
    memcpy(c->bank_usr, s->bank_usr, sizeof(s->bank_usr)); memcpy(c->bank_fiq, s->bank_fiq, sizeof(s->bank_fiq));
    memcpy(c->bank_irq, s->bank_irq, 8); memcpy(c->bank_svc, s->bank_svc, 8); memcpy(c->bank_abt, s->bank_abt, 8); memcpy(c->bank_und, s->bank_und, 8);
    c->spsr_fiq = s->spsr_fiq; c->spsr_irq = s->spsr_irq; c->spsr_svc = s->spsr_svc; c->spsr_abt = s->spsr_abt; c->spsr_und = s->spsr_und;
    c->cycles = s->cycles; c->halted = s->halted;
}

#if defined(T18_TF_STATS) && defined(ESP_PLATFORM)   /* (device bench; the Mac has tools/t18host/tfs.c) */
#include <stdio.h>
#include "esp_heap_caps.h"
void t18_tfs_reset(void)
{
    tfs_enter = tfs_fast = tfs_arm = tfs_acond = tfs_ashreg = tfs_aimm = tfs_afast = tfs_aslow = tfs_leaf = tfs_tram = tfs_trom = tfs_aram = tfs_arom = 0;
    memset(tfs_slow, 0, sizeof tfs_slow); memset(tfs_slowalu, 0, sizeof tfs_slowalu); memset(tfs_aslowk, 0, sizeof tfs_aslowk);
    if (!tfs_hpc) { tfs_hpc = heap_caps_calloc(4096, 4, MALLOC_CAP_SPIRAM); tfs_hn = heap_caps_calloc(4096, 4, MALLOC_CAP_SPIRAM); }
    if (tfs_hpc) { memset(tfs_hpc, 0, 4096 * 4); memset(tfs_hn, 0, 4096 * 4); }
}
void t18_tfs_print(void)
{
    printf("TFS interpreted: thumb fast %llu (ram %llu rom %llu), arm fast %llu slow %llu (ram %llu rom %llu), thumb_run entries %llu\n",
           tfs_fast, tfs_tram, tfs_trom, tfs_afast, tfs_aslow, tfs_aram, tfs_arom, tfs_enter);
    printf("TFS thumb slow by op>>11:"); for (int i = 0; i < 32; i++) if (tfs_slow[i]) printf(" %d:%llu", i, tfs_slow[i]); printf("\n");
    printf("TFS thumb slow alu:"); for (int i = 0; i < 16; i++) if (tfs_slowalu[i]) printf(" %d:%llu", i, tfs_slowalu[i]); printf("\n");
    for (int n = 0; n < 40 && tfs_hn; n++) {
        int b = -1; for (int i = 0; i < 4096; i++) if (tfs_hn[i] && (b < 0 || tfs_hn[i] > tfs_hn[b])) b = i;
        if (b < 0) break;
        uint32_t pc = tfs_hpc[b] & ~1u, op = 0; const uint8_t *m = tf_rd(pc, 4);
        if (m) op = (tfs_hpc[b] & 1u) ? ld32(m) : (uint32_t)m[0] | (uint32_t)m[1] << 8;
        printf("TFSPC %08lx %s %lu op %08lx\n", (unsigned long)pc, (tfs_hpc[b] & 1u) ? "ARM  " : "THUMB", (unsigned long)tfs_hn[b], (unsigned long)op);
        tfs_hn[b] = 0;
    }
    printf("TFS arm slow by kind:"); for (int i = 0; i < 8; i++) if (tfs_aslowk[i]) printf(" %d:%llu", i, tfs_aslowk[i]); printf("\n");
}
#endif
