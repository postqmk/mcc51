// A direct-only callee receives its byte in the accumulator. An otherwise
// identical signature reachable via a function pointer still gets R7.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_acc-arg.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--demote-all %s | FileCheck %s
#include "sim.h"

volatile uint8_t seed = 0x53;
static __attribute__((noinline)) uint8_t flip(uint8_t x) { return x ^ 0x2a; }
static __attribute__((noinline)) uint8_t other(uint8_t x) { return x ^ 0x66; }
uint8_t (*volatile fp)(uint8_t) = other;

void main(void) {
    sim_hex8(flip(seed));
    sim_hex8(other(seed));
    sim_hex8(fp(seed));
    sim_putc('\n');
    // CHECK: 793535
    sim_exit();
}
// ASM-LABEL: _other:
// ASM: mov a,r7
// ASM-NEXT: xrl a,#0x66
// ASM-LABEL: _flip:
// ASM-NOT: mov a,r7
// ASM: xrl a,#0x2a
// ASM: mov r7,a
// ASM: ret
