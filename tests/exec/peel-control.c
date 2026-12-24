// A length-one search checks a constant element then a volatile fallback.
// Expect one test before the miss path. A hit must skip the fallback.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_peel-control.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

volatile uint8_t seed = 0x31, limit = 3;
volatile uint8_t more[] = {0, 0x31, 0x82};
static const uint8_t fixed[] = {0x31};

// ASM-LABEL: _find:
// ASM-NOT: xrl
// ASM: cjne a,#0x31,
// ASM: ret
// ASM: mov {{r[0-7]}},_limit
#ifdef __MCC51__
__attribute__((noinline))
#endif
uint8_t find(uint8_t key) {
    for (uint8_t i = 0; i < sizeof fixed; i++)
        if (key == fixed[i]) return i;
    for (uint8_t i = 0; i < limit; i++)
        if (key == more[i]) return i + 1;
    return 0xff;
}

void main(void) {
    sim_hex8(find(seed));
    sim_hex8(find(seed + 0x51));
    sim_hex8(find(seed + 1));
    // CHECK: 0003ff
    sim_putc('\n');
    sim_exit();
}
