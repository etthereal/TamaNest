#pragma once
#include <stdint.h>
/* T18 speed test (TL_T18BENCH): blk = the ROM's 64 KB blocks (NULL = erased) */
void t18_bench_run(const uint8_t *const blk[128], const char *name);
void t18_jit_probe(void);
