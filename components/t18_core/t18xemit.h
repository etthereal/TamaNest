/* Xtensa (ESP32-S3, LX7) instruction encoder for the T18 translator (TamaNest, 2026-11-29).
 * Every encoding here is checked against xtensa-esp32s3-elf-as by tools/jit/emit_test.c (run on the Mac).
 * Instructions are written little-endian, 3 bytes (24-bit formats) or 2 bytes (narrow). */
#pragma once
#include <stdint.h>

typedef struct { uint8_t *p, *end; int over; } xe_t;   /* write pointer, end of the space, ran out */

static inline void xe_b(xe_t *e, uint32_t v, int n) { if (e->p + n > e->end) { e->over = 1; return; } for (int i = 0; i < n; i++) *e->p++ = (uint8_t)(v >> (8 * i)); }
static inline void xe_24(xe_t *e, uint32_t w) { xe_b(e, w, 3); }

/* RRR: op0 [3:0], t [7:4], s [11:8], r [15:12], op1 [19:16], op2 [23:20] */
static inline uint32_t xe_rrr(uint32_t op2, uint32_t op1, uint32_t r, uint32_t s, uint32_t t, uint32_t op0)
{ return (op2 << 20) | (op1 << 16) | (r << 12) | (s << 8) | (t << 4) | op0; }
static inline void xe_add(xe_t *e, int ar, int as, int at)  { xe_24(e, xe_rrr(8, 0, ar, as, at, 0)); }
static inline void xe_sub(xe_t *e, int ar, int as, int at)  { xe_24(e, xe_rrr(12, 0, ar, as, at, 0)); }
static inline void xe_and(xe_t *e, int ar, int as, int at)  { xe_24(e, xe_rrr(1, 0, ar, as, at, 0)); }
static inline void xe_or(xe_t *e, int ar, int as, int at)   { xe_24(e, xe_rrr(2, 0, ar, as, at, 0)); }
static inline void xe_xor(xe_t *e, int ar, int as, int at)  { xe_24(e, xe_rrr(3, 0, ar, as, at, 0)); }
static inline void xe_mov(xe_t *e, int ar, int as)          { xe_or(e, ar, as, as); }
static inline void xe_neg(xe_t *e, int ar, int at)          { xe_24(e, xe_rrr(6, 0, ar, 0, at, 0)); }
static inline void xe_addx4(xe_t *e, int ar, int as, int at){ xe_24(e, xe_rrr(10, 0, ar, as, at, 0)); }
static inline void xe_mull(xe_t *e, int ar, int as, int at) { xe_24(e, xe_rrr(8, 2, ar, as, at, 0)); }
static inline void xe_moveqz(xe_t *e, int ar, int as, int at) { xe_24(e, xe_rrr(8, 3, ar, as, at, 0)); }
static inline void xe_movnez(xe_t *e, int ar, int as, int at) { xe_24(e, xe_rrr(9, 3, ar, as, at, 0)); }
static inline void xe_saltu(xe_t *e, int ar, int as, int at) { xe_24(e, xe_rrr(6, 2, ar, as, at, 0)); }
/* shifts by a constant */
static inline void xe_slli(xe_t *e, int ar, int as, int sa)  /* 1..31 */
{ uint32_t x = 32u - (uint32_t)sa; xe_24(e, xe_rrr(0 | ((x >> 4) & 1), 1, ar, as, x & 15, 0)); }
static inline void xe_srli(xe_t *e, int ar, int at, int sa)  /* 0..15 */
{ xe_24(e, xe_rrr(4, 1, ar, sa, at, 0)); }
static inline void xe_srai(xe_t *e, int ar, int at, int sa)  /* 0..31 */
{ xe_24(e, xe_rrr(2 | ((sa >> 4) & 1), 1, ar, sa & 15, at, 0)); }
static inline void xe_extui(xe_t *e, int ar, int at, int shift, int bits)   /* shift 0..31, bits 1..16 */
{ xe_24(e, xe_rrr((uint32_t)bits - 1u, 4 | ((shift >> 4) & 1), ar, shift & 15, at, 0)); }
/* RRI8: op0 [3:0], t [7:4], s [11:8], r [15:12], imm8 [23:16] */
static inline uint32_t xe_rri8(uint32_t imm8, uint32_t r, uint32_t s, uint32_t t, uint32_t op0)
{ return ((imm8 & 0xFF) << 16) | (r << 12) | (s << 8) | (t << 4) | op0; }
static inline void xe_l8ui(xe_t *e, int at, int as, int off)  { xe_24(e, xe_rri8((uint32_t)off, 0, as, at, 2)); }
static inline void xe_l16ui(xe_t *e, int at, int as, int off) { xe_24(e, xe_rri8((uint32_t)off >> 1, 1, as, at, 2)); }
static inline void xe_l16si(xe_t *e, int at, int as, int off) { xe_24(e, xe_rri8((uint32_t)off >> 1, 9, as, at, 2)); }
static inline void xe_l32i(xe_t *e, int at, int as, int off)  { xe_24(e, xe_rri8((uint32_t)off >> 2, 2, as, at, 2)); }
static inline void xe_s8i(xe_t *e, int at, int as, int off)   { xe_24(e, xe_rri8((uint32_t)off, 4, as, at, 2)); }
static inline void xe_s16i(xe_t *e, int at, int as, int off)  { xe_24(e, xe_rri8((uint32_t)off >> 1, 5, as, at, 2)); }
static inline void xe_s32i(xe_t *e, int at, int as, int off)  { xe_24(e, xe_rri8((uint32_t)off >> 2, 6, as, at, 2)); }
static inline void xe_addi(xe_t *e, int at, int as, int imm)  /* -128..127 */
{ xe_24(e, xe_rri8((uint32_t)imm, 12, as, at, 2)); }
static inline void xe_movi(xe_t *e, int at, int imm)          /* -2048..2047 */
{ uint32_t v = (uint32_t)imm & 0xFFF; xe_24(e, xe_rri8(v & 0xFF, 10, v >> 8, at, 2)); }
/* L32R at, literal: the literal lies at a lower address (<= 256 KB back), word aligned */
static inline void xe_l32r(xe_t *e, int at, const uint8_t *lit_iaddr, const uint8_t *here_iaddr)
{
    int32_t off = (int32_t)((uintptr_t)lit_iaddr - (((uintptr_t)here_iaddr + 3u) & ~3u)) >> 2;
    xe_24(e, ((uint32_t)off & 0xFFFF) << 8 | ((uint32_t)at << 4) | 1);
}
/* branches: the offset is target - (address of the branch + 4); -128..127 (BRI8) / -2048..2047 (BRI12) */
enum { XB_BEQ = 1, XB_BLT = 2, XB_BLTU = 3, XB_BNE = 9, XB_BGE = 10, XB_BGEU = 11 };
static inline void xe_br(xe_t *e, int cond, int as, int at, int off) { xe_24(e, xe_rri8((uint32_t)off, (uint32_t)cond, as, at, 7)); }
static inline void xe_bbci(xe_t *e, int as, int bit, int off) { xe_24(e, xe_rri8((uint32_t)off, 6 | ((bit >> 4) & 1), as, bit & 15, 7)); }
static inline void xe_bbsi(xe_t *e, int as, int bit, int off) { xe_24(e, xe_rri8((uint32_t)off, 14 | ((bit >> 4) & 1), as, bit & 15, 7)); }
/* BRI12: op0 6, n [5:4] = 1, m [7:6], s [11:8], imm12 [23:12] */
static inline void xe_beqz(xe_t *e, int as, int off) { xe_24(e, (((uint32_t)off & 0xFFF) << 12) | ((uint32_t)as << 8) | (0 << 6) | (1 << 4) | 6); }
static inline void xe_bnez(xe_t *e, int as, int off) { xe_24(e, (((uint32_t)off & 0xFFF) << 12) | ((uint32_t)as << 8) | (1 << 6) | (1 << 4) | 6); }
/* J: op0 6, n 0, offset18 = target - (address + 4) */
static inline void xe_j(xe_t *e, int off) { xe_24(e, (((uint32_t)off & 0x3FFFF) << 6) | 6); }
static inline void xe_entry32(xe_t *e) { xe_24(e, 0x004136); }
static inline void xe_retw_n(xe_t *e)  { xe_b(e, 0xf01d, 2); }
