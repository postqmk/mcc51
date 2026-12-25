// Pick a constant CODE address or a scaled XDATA address. The constant
// arm must skip the product and generic pointer conversion. A shared
// address and the volatile index must remain available on both paths.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_select-address.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--demote-all %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

__code const uint8_t fallback = 0x5a;
__xdata uint8_t rows[100][3];
volatile uint8_t index;

// ASM-LABEL: _pick:
// ASM-NOT: mul ab
// ASM: jz [[DONE:_pick\$[0-9]+]]
// ASM: mul ab
// ASM: [[DONE]]:
// ASM: ret
NOINLINE const uint8_t *pick(uint8_t i) {
    return i == 0 ? (const uint8_t *)&fallback : (const uint8_t *)&rows[i - 1][0];
}

// ASM-LABEL: _other:
// ASM: mov {{r[0-7]}},_index
// ASM-NOT: mul ab
// ASM: jnz [[SKIP:_other\$[0-9]+]]
// ASM: mul ab
// ASM: [[SKIP]]:
// ASM: ret
NOINLINE const uint8_t *other(uint8_t i) {
    uint8_t at = index;
    return i == 0 ? (const uint8_t *)&rows[at][1] : (const uint8_t *)&fallback;
}

NOINLINE uint8_t shared(uint8_t flag) {
    __xdata uint8_t *p = &rows[index][2];
    const uint8_t *q = flag ? (const uint8_t *)&fallback : (const uint8_t *)p;
    return *q ^ *p;
}

void main(void) {
    index = 99;
    rows[98][0] = 0x17;
    rows[99][1] = 0x23;
    rows[99][2] = 0x0f;
    sim_hex8(*pick(0));
    sim_hex8(*pick(index));
    sim_hex8(*other(0));
    sim_hex8(*other(index));
    sim_hex8(shared(0));
    sim_hex8(shared(index));
    // CHECK: 5a17235a0055
    sim_exit();
}
