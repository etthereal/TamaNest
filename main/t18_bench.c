#include "sdkconfig.h"
#if TL_T18BENCH   /* only in speed-test builds (idf.py -DTAMANEST_T18BENCH=1) */
/* T18 (Tamagotchi Meets / On) speed test on the ESP32-S3 (TL_T18BENCH, 2026-11-26).
 * Runs the T18 core (components/t18_core) on a TG18 ROM from the ROM store and logs how fast it goes
 * compared to real time. The first part repeats the Mac reference script (scratchpad t18/s1.txt) so the
 * "T18HASH" line can be compared with the reference's "hash" output (same result = same emulation). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "t18soc.h"
#include "t18_bench.h"
#include "xtensa_perfmon_access.h"
#include "xtensa/xt_perf_consts.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "TamaNest";
static uint8_t *s_cow[128];                     /* blocks the game has written (PSRAM copies) */

static uint8_t *cow(uint32_t b)
{
    if (s_cow[b]) return s_cow[b];
    uint8_t *p = heap_caps_malloc(0x10000, MALLOC_CAP_SPIRAM);
    if (!p) { ESP_LOGE(TAG, "T18 bench: no PSRAM for a written flash block"); return NULL; }
    if (t18_fblk[b]) memcpy(p, t18_fblk[b], 0x10000); else memset(p, 0xFF, 0x10000);
    s_cow[b] = p; t18_fblk[b] = p;
    return p;
}
__attribute__((weak)) uint8_t t18_flash_rd(uint32_t a) { a &= 0x7FFFFF; const uint8_t *b = t18_fblk[a >> 16]; return b ? b[a & 0xFFFF] : 0xFF; }
__attribute__((weak)) void t18_flash_prog(uint32_t a, uint8_t v) { a &= 0x7FFFFF; uint8_t *p = cow(a >> 16); if (p) p[a & 0xFFFF] &= v; }
__attribute__((weak)) void t18_flash_erase(uint32_t a, uint32_t size)
{
    a &= 0x7FFFFF;
    for (uint32_t o = 0; o < size; o += 0x10000) {
        uint32_t x = a + o, n = size - o < 0x10000 ? size - o : 0x10000;
        uint8_t *p = cow(x >> 16); if (p) memset(p + (x & 0xFFFF), 0xFF, n);
    }
}

static uint32_t fnv(const uint8_t *p, int n, uint32_t h) { while (n--) { h ^= *p++; h *= 16777619u; } return h; }
static uint32_t sram_hash(void) { uint32_t h = 2166136261u; for (uint32_t o = 0; o < T18_SRAM_SIZE; o += 256) h = fnv(t18_sram_rp(o), 256, h); return h; }
static int s_pics;
static void present(void *u, uint32_t src, uint32_t len) { (void)u; (void)src; (void)len; s_pics++; }

/* run ms of guest time with the buttons in mask, log one line per call */
extern uint32_t t18_hle_pc, t18_hle_n;
int t18_hle_find(void);
static void run(tg18_t *T, int ms, int mask, const char *what)
{
    /* the firmware's picture fill natively (t18hle.c): look for it until found (the Mac reference does this before
     * every script line, Paramix's Paradise app every ~2 s) */
    if (t18_hle_pc == 1u && t18_hle_find()) ESP_LOGI(TAG, "T18 native picture fill found at 0x%08lx", (unsigned long)t18_hle_pc);
    uint32_t h0 = t18_hle_n;
#ifdef T18_PROF_CC
    extern uint32_t t18_pcc[8], t18_pn; memset(t18_pcc, 0, sizeof t18_pcc); t18_pn = 0;
    uint32_t cc0 = esp_cpu_get_cycle_count();
#endif
    arm7_t *c = tg18_cpu(T);
    uint64_t c0 = c->cycles, i0 = c->idle_cycles, s0 = c->idle_skipped;
    int p0 = s_pics;
    tg18_set_buttons(T, mask);
    int64_t t0 = esp_timer_get_time();
    tg18_run_us(T, (uint32_t)ms * 1000u);
    int64_t dt = esp_timer_get_time() - t0;
    tg18_set_buttons(T, 0);
    double all = (double)(c->cycles - c0);
#ifdef T18_PROF_CC
    { uint32_t tot = esp_cpu_get_cycle_count() - cc0; double g = (all - (double)(c->idle_cycles - i0)) / (c->cyc_mult ? c->cyc_mult : 1);
      ESP_LOGI(TAG, "T18PROF %s: ESP Mcycles %.1f = instructions %.1f (%lu instrs, %.0f ESP cyc each) + picture fill %.1f + idle %.1f + events %.1f + other %.1f | guest cycles run %.2f M",
               what, tot / 1e6, t18_pcc[0] / 1e6, (unsigned long)t18_pn, t18_pn ? (double)t18_pcc[0] / t18_pn : 0.0, t18_pcc[1] / 1e6, t18_pcc[2] / 1e6, t18_pcc[3] / 1e6,
               (tot - t18_pcc[0] - t18_pcc[1] - t18_pcc[2] - t18_pcc[3]) / 1e6, g / 1e6); }
#endif
    ESP_LOGI(TAG, "T18 %-6s %5d ms took %6lld ms: realtime x%.2f | CPU %u MHz | game busy %4.1f%%, idle-skipped %4.1f%%, halted %4.1f%% | pictures %d, native fills %lu",
             what, ms, dt / 1000, dt ? ms * 1000.0 / dt : 0.0, (unsigned)(96 / (c->cyc_mult ? c->cyc_mult : 1)),
             all ? 100.0 * (all - (double)(c->idle_cycles - i0)) / all : 0.0,
             all ? 100.0 * (double)(c->idle_skipped - s0) / all : 0.0,
             all ? 100.0 * (double)((c->idle_cycles - i0) - (c->idle_skipped - s0)) / all : 0.0, s_pics - p0, (unsigned long)(t18_hle_n - h0));
}

/* hardware counters per executed guest CPU cycle (not idle-skipped), over 10 ms guest slices */
static void perf(tg18_t *T, const char *what)
{
    static const struct { const char *n; int sel, mask; } ev[] = {
        { "esp-cycles", XTPERF_CNT_CYCLES, 1 }, { "instrs", XTPERF_CNT_INSN, XTPERF_MASK_INSN_ALL },
        { "data-stall", XTPERF_CNT_D_STALL, XTPERF_MASK_D_STALL_ALL }, { "instr-stall", XTPERF_CNT_I_STALL, 0x3FF },
        { "bubbles", XTPERF_CNT_BUBBLES, XTPERF_MASK_BUBBLES_ALL }, { "ext-loads", XTPERF_CNT_D_LOAD_U1, XTPERF_MASK_D_LOAD_BYPASS | XTPERF_MASK_D_LOAD_CACHE_HITS | XTPERF_MASK_D_LOAD_CACHE_MISSES },
        { "int-loads", XTPERF_CNT_D_LOAD_U1, XTPERF_MASK_D_LOAD_LOCAL_MEM }, { "stores", XTPERF_CNT_D_STORE_U1, 0xF },
    };
    arm7_t *c = tg18_cpu(T);
    char line[400]; int n = 0;
    for (int i = 0; i < (int)(sizeof ev / sizeof ev[0]); i += 2) {
        xtensa_perfmon_stop();
        xtensa_perfmon_init(0, ev[i].sel, ev[i].mask, 0, -1);
        xtensa_perfmon_init(1, ev[i + 1].sel, ev[i + 1].mask, 0, -1);
        xtensa_perfmon_reset(0); xtensa_perfmon_reset(1);
        uint64_t c0 = c->cycles, i0 = c->idle_cycles;
        xtensa_perfmon_start();
        tg18_run_us(T, 10000);
        xtensa_perfmon_stop();
        double g = (double)((c->cycles - c0) - (c->idle_cycles - i0)) / (c->cyc_mult ? c->cyc_mult : 1);
        if (g < 1) g = 1;
        n += snprintf(line + n, sizeof line - n, "%s %.1f, %s %.1f; ", ev[i].n, xtensa_perfmon_value(0) / g, ev[i + 1].n, xtensa_perfmon_value(1) / g);
        vTaskDelay(1);
    }
    ESP_LOGI(TAG, "T18PERF %s per guest cycle: %s", what, line);
}

/* 2026-11-26 micro test: tight guest loops of known instructions, ESP cycles per guest instruction for each kind */
static uint32_t dummy_rd(void *ctx, uint32_t a, int size) { (void)ctx; (void)a; (void)size; return 0; }
static void dummy_wr(void *ctx, uint32_t a, uint32_t v, int size) { (void)ctx; (void)a; (void)v; (void)size; }
static void micro_one(const char *what, const void *code, int len, uint32_t at, bool thumb, uint8_t *flash_blk)
{
    static arm7_t cpu;
    arm7_t *c = &cpu;
    memset(c, 0, sizeof *c);
    arm7_init(c);
    c->ctx = NULL; c->rd = dummy_rd; c->wr = dummy_wr; c->cyc_mult = 1;
    if (at >= 0xF8000000u) memcpy(t18_sram + (at - 0xF8000000u), code, len);
    else memcpy(flash_blk + (at & 0xFFFFu), code, len);
    arm7_reset(c, at);
    c->cpsr = 0x1F | ARM7_I | ARM7_F | (thumb ? ARM7_T : 0);   /* system mode, interrupts off */
    c->r[1] = 0xF8002000u; c->r[13] = 0xF8010000u;
    extern int t18_idle_on; int io = t18_idle_on; t18_idle_on = 0;
#ifdef T18_PROF_CC
    extern uint32_t t18_pn; t18_pn = 0;
#endif
    uint32_t c0 = esp_cpu_get_cycle_count();
    arm7_run(c, 2000000);
    uint32_t dc = esp_cpu_get_cycle_count() - c0;
    {   /* what the ESP spends those cycles on (per guest instruction) */
        static const struct { const char *n; int sel, mask; } ev[] = {
            { "instrs", XTPERF_CNT_INSN, XTPERF_MASK_INSN_ALL }, { "bubbles", XTPERF_CNT_BUBBLES, XTPERF_MASK_BUBBLES_ALL },
            { "I-stall", XTPERF_CNT_I_STALL, 0x3FF }, { "D-stall", XTPERF_CNT_D_STALL, XTPERF_MASK_D_STALL_ALL },
            { "taken branches", XTPERF_CNT_INSN, XTPERF_MASK_INSN_BRANCH_TAKEN }, { "loads", XTPERF_CNT_D_LOAD_U1, 0xF } };
        char line[300]; int ln = 0;
        for (int i = 0; i < 6; i += 2) {
            xtensa_perfmon_stop();
            xtensa_perfmon_init(0, ev[i].sel, ev[i].mask, 0, -1); xtensa_perfmon_init(1, ev[i + 1].sel, ev[i + 1].mask, 0, -1);
            xtensa_perfmon_reset(0); xtensa_perfmon_reset(1);
            uint64_t g0 = c->cycles;
#ifdef T18_PROF_CC
            uint32_t pn0 = t18_pn;
#endif
            xtensa_perfmon_start(); arm7_run(c, c->cycles + 300000); xtensa_perfmon_stop();
            double gi = (double)(c->cycles - g0);
#ifdef T18_PROF_CC
            gi = (double)(t18_pn - pn0);
#endif
            ln += snprintf(line + ln, sizeof line - ln, "%s %.1f, %s %.1f; ", ev[i].n, xtensa_perfmon_value(0) / gi, ev[i + 1].n, xtensa_perfmon_value(1) / gi);
        }
        ESP_LOGI(TAG, "T18MICRO   per guest instr: %s", line);
    }
    t18_idle_on = io;
    uint32_t n = 0;
#ifdef T18_PROF_CC
    n = t18_pn;
#endif
    ESP_LOGI(TAG, "T18MICRO %-22s %lu guest instrs, %.1f ESP cycles each (%.1f per guest cycle)", what, (unsigned long)n, n ? (double)dc / n : 0.0, (double)dc / 2000000.0);
}
static void t18_micro(void)
{
    static const uint16_t th_alu[] = { 0x3101, 0x3201, 0x1c5b, 0xe7fb };                 /* adds r1,#1; adds r2,#1; adds r3,r3,#1; b */
    static const uint16_t th_mem[] = { 0x6808, 0x6048, 0x3001, 0xe7fb };                 /* ldr r0,[r1]; str r0,[r1,#4]; adds r0,#1; b */
    static const uint16_t th_mix[] = { 0x1c40, 0x2804, 0xd100, 0x2000, 0x6008, 0xe7f9 }; /* adds r0,r0,#1; cmp r0,#4; bne +0; movs r0,#0; str r0,[r1]; b */
    static const uint32_t ar_alu[] = { 0xe2811001, 0xe2822001, 0xe2933001, 0xeafffffb };
    static const uint32_t ar_mem[] = { 0xe5910000, 0xe5810004, 0xe2800001, 0xeafffffb };
    uint8_t *fb = heap_caps_malloc(0x10000, MALLOC_CAP_SPIRAM);
    if (!fb) return;
    memset(fb, 0xFF, 0x10000);
    const uint8_t *keep = t18_fblk[0x10]; t18_fblk[0x10] = fb;
    micro_one("thumb ALU (RAM)", th_alu, sizeof th_alu, 0xF8001000u, true, fb);
    micro_one("thumb load/store (RAM)", th_mem, sizeof th_mem, 0xF8001100u, true, fb);
    micro_one("thumb mixed (RAM)", th_mix, sizeof th_mix, 0xF8001200u, true, fb);
    micro_one("thumb ALU (flash)", th_alu, sizeof th_alu, 0x20101000u, true, fb);
    micro_one("ARM ALU (RAM)", ar_alu, sizeof ar_alu, 0xF8001300u, false, fb);
    micro_one("ARM load/store (RAM)", ar_mem, sizeof ar_mem, 0xF8001400u, false, fb);
    t18_fblk[0x10] = keep;
    free(fb);
}

/* 2026-11-29 JIT feasibility: machine code written into internal RAM (data address), run through its
 * instruction address */
void t18_jit_probe(void)
{
    static const uint8_t code[] = {
        0x36, 0x41, 0x00, 0x2c, 0xa2, 0x1d, 0xf0, 0x00,                          /* f42: entry a1,32; movi.n a2,42; retw.n */
        0x36, 0x41, 0x00, 0x0c, 0x03, 0x1b, 0x33, 0x27, 0x93, 0xfa, 0x2d, 0x03, 0x1d, 0xf0 };   /* loop(n): count to n */
    ESP_LOGI(TAG, "JITPROBE: executable heap free %u, largest %u | 8-bit internal free %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_EXEC), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_EXEC),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    void *i = heap_caps_malloc(64, MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
    if (!i) { ESP_LOGE(TAG, "JITPROBE: no executable RAM"); return; }
    uint8_t *d = esp_ptr_diram_iram_to_dram(i);   /* write through the data address */
    memset(d, 0, 64);
    memcpy(d, code, sizeof code);
    __asm__ volatile("memw");
    ESP_LOGI(TAG, "JITPROBE: code at data %p -> instruction %p", d, i);
    __asm__ volatile("isync");
    int (*f42)(void) = (int (*)(void))i;
    int (*loop)(int) = (int (*)(int))((uint8_t *)i + 8);
    int r = f42();
    uint32_t c0 = esp_cpu_get_cycle_count();
    int n = loop(1000000);
    uint32_t dc = esp_cpu_get_cycle_count() - c0;
    ESP_LOGI(TAG, "JITPROBE: f42() = %d, loop(1000000) = %d in %lu cycles (%.2f per pass)", r, n, (unsigned long)dc, dc / 1e6);
    heap_caps_free(i);
}

void t18_bench_run(const uint8_t *const blk[128], const char *name)
{
    memset(s_cow, 0, sizeof s_cow);
    for (int b = 0; b < 128; b++) t18_fblk[b] = blk[b];
    /* guest SRAM (128 KB): internal RAM if there is a block that big, else PSRAM */
    t18_sram = heap_caps_calloc(1, T18_SRAM_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    bool internal = t18_sram != NULL;
    if (!t18_sram) t18_sram = heap_caps_calloc(1, T18_SRAM_SIZE, MALLOC_CAP_SPIRAM);
    if (t18_sram) { t18_micro(); free(t18_sram); t18_sram = NULL; }
    t18_sram = heap_caps_calloc(1, T18_SRAM_SIZE, MALLOC_CAP_SPIRAM);
    if (t18_sram) { ESP_LOGI(TAG, "T18MICRO (guest RAM in PSRAM from here)"); t18_micro(); }
    return;   /* 2026-11-26: micro test only */
    tg18_t *T = heap_caps_calloc(1, tg18_struct_size(), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!T) T = heap_caps_calloc(1, tg18_struct_size(), MALLOC_CAP_SPIRAM);
    if (!t18_sram || !T) { ESP_LOGE(TAG, "T18 bench: out of memory"); goto out; }
    ESP_LOGI(TAG, "T18 bench '%s': guest RAM in %s, state %u bytes in %s", name, internal ? "internal RAM" : "PSRAM",
             (unsigned)tg18_struct_size(), esp_ptr_internal(T) ? "internal RAM" : "PSRAM");
    int64_t t0 = esp_timer_get_time();
    tg18_init(T, blk[0] ? blk[0] : (const uint8_t *)"", 0x800000);   /* the address searches read through t18_fblk */
    uint32_t ad[3]; tg18_get_addrs(T, ad);
    ESP_LOGI(TAG, "T18 init %lld ms (idle 0x%08lx, softrtc 0x%08lx, dma 0x%08lx)", (esp_timer_get_time() - t0) / 1000,
             (unsigned long)ad[0], (unsigned long)ad[1], (unsigned long)ad[2]);
    tg18_set_time(T, 2026, 10, 15, 8, 0, 0);
    tg18_set_present(T, present, NULL);
    /* the Mac reference script */
    for (int i = 0; i < 5; i++) run(T, 1000, 0, "boot");
    run(T, 150, 1, "A"); run(T, 1000, 0, "wait");
    run(T, 150, 1, "A"); perf(T, "busy"); run(T, 960, 0, "wait");   /* 40 ms of perf slices + 960 = the reference's wait 1000 */
    run(T, 150, 2, "B"); run(T, 1000, 0, "wait");
    arm7_t *c = tg18_cpu(T);
    ESP_LOGI(TAG, "T18HASH cyc %llu pc %08lx sram %08lx", (unsigned long long)c->cycles, (unsigned long)c->r[15], (unsigned long)sram_hash());
    /* more: first-start setup, then presses */
    for (int i = 0; i < 20; i++) run(T, 1000, 0, "wait");
    for (int i = 0; i < 6; i++) { run(T, 150, i % 3 == 2 ? 2 : 1, i % 3 == 2 ? "B" : "A"); run(T, 850, 0, "wait"); }
    for (int i = 0; i < 4; i++) { run(T, 150, 4, "C"); run(T, 850, 0, "wait"); }
    for (int i = 0; i < 5; i++) run(T, 1000, 0, "wait");
    ESP_LOGI(TAG, "T18HASH2 cyc %llu pc %08lx sram %08lx", (unsigned long long)c->cycles, (unsigned long)c->r[15], (unsigned long)sram_hash());
    perf(T, "home");
out:
    for (int b = 0; b < 128; b++) { free(s_cow[b]); s_cow[b] = NULL; t18_fblk[b] = NULL; }
    free(T); free(t18_sram); t18_sram = NULL;
}
#endif
