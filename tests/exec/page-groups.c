// All three files have initialized data, so none can move as a unit.
// Exchange code across gap() to shorten both calls to step(). The
// functions must still be listed with their own sources.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-promote-data %s %S/Inputs/page-gap.c %S/Inputs/page-step.c | FileCheck %s
// RUN: FileCheck %s --check-prefix=NEAR < %t/u0_page-groups.asm
// RUN: FileCheck %s --check-prefix=STEP < %t/u2_page-step.asm
// RUN: %run --keep %t/long --link=--no-promote-data --link=--no-paged-jumps %s %S/Inputs/page-gap.c %S/Inputs/page-step.c | FileCheck %s
// RUN: FileCheck %s --check-prefix=LONG < %t/long/u0_page-groups.asm
// RUN: python3 %S/Inputs/page-groups.py %tools | FileCheck %s
#include "sim.h"

volatile __xdata uint8_t first = 0x11;
extern volatile __xdata uint8_t second, third;
void gap(void);
void step(void);

__attribute__((noinline)) void once(void) { ++first; }

// NEAR-LABEL: _main:
// NEAR: acall _step
// NEAR: acall _step
// STEP-LABEL: _step:
// LONG-LABEL: _main:
// LONG: lcall _step
void main(void) {
    step();
    gap();
    step();
    once();
    sim_hex16((uint16_t)&first);
    sim_hex16((uint16_t)&second);
    sim_hex16((uint16_t)&third);
    sim_hex8(first);
    sim_hex8(second);
    sim_hex8(third);
    // CHECK: 000100020003122335
    sim_exit();
}
