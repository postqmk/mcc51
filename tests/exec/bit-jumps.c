// A test of one bit jumps on that bit, of A or of a __bit variable, unless
// the masked value or the byte's other bits are needed afterwards. Volatile
// bytes and bits are still read once.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_bit-jumps.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

// CHECK: 20000120
// CHECK-NEXT: 12000252
// CHECK-NEXT: 22000122
// CHECK-NEXT: 16000256
// CHECK-NEXT: 2610012e
// CHECK-NEXT: 12000252
// CHECK-NEXT: 23000123
// CHECK-NEXT: 12000252
// CHECK-NEXT: 22000122

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__data volatile uint8_t port;
volatile uint8_t log;
volatile __bit __at(0x78) flag; // in byte 0x2f

// ASM-LABEL: _high:
// ASM: mov a,_port
// ASM-NEXT: j{{n?}}b 0xe6,
// ASM-NOT: _port
// ASM: ret
NOINLINE void high(void) {
    if (port & 0x40) log += 1;
}

// ASM-LABEL: _low:
// ASM: mov a,_port
// ASM-NEXT: j{{n?}}b 0xe0,
// ASM: ret
NOINLINE void low(void) {
    if (!(port & 1)) log += 2;
}

// Two bits, so the mask stays.
// ASM-LABEL: _two:
// ASM: anl a,#0x18
// ASM: ret
NOINLINE void two(void) {
    if (port & 0x18) log += 4;
}

// The masked value is used on both paths.
NOINLINE uint8_t kept(void) {
    uint8_t v = port & 0x10;
    if (v) log += 8;
    return v;
}

// ASM-LABEL: _onflag:
// ASM-NOT: mov c,_flag
// ASM: j{{n?}}b _flag,
// ASM-NOT: _flag,
// ASM: ret
NOINLINE void onflag(void) {
    if (flag) log += 16;
    else log += 32;
}

// The bit's value is used after the test.
NOINLINE uint8_t both(void) {
    uint8_t v = flag;
    if (v) log += 64;
    return (uint8_t)(v + 1);
}

void main(void) {
    for (uint8_t i = 0; i < 9; ++i) {
        port = (uint8_t)(1u << i);
        flag = i & 1;
        log = 0;
        high();
        low();
        two();
        onflag();
        sim_hex8(log);
        sim_hex8(kept());
        sim_hex8(both());
        sim_hex8(log);
        sim_putc('\n');
    }
    sim_exit();
}
