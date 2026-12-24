// 32-bit products by constants: shifts and additions while they take fewer
// bytes than a call to the runtime, also when only whole bytes move.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_mul-const.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile uint32_t in;

// ASM-LABEL: _by3:
// ASM-NOT: mul32
NOINLINE uint32_t by3(uint32_t x) { return x * 3; }

// ASM-LABEL: _by10:
// ASM-NOT: mul32
NOINLINE uint32_t by10(uint32_t x) { return x * 10; }

// ASM-LABEL: _by257:
// ASM-NOT: mul32
NOINLINE uint32_t by257(uint32_t x) { return x * 0x01000101ul; }

// ASM-LABEL: _by36:
// ASM: {{[al](call|jmp)}} ___mcc51_mul32
NOINLINE uint32_t by36(uint32_t x) { return x * 36; }

// ASM-LABEL: _by1000:
// ASM: {{[al](call|jmp)}} ___mcc51_mul32
NOINLINE uint32_t by1000(uint32_t x) { return x * 1000; }

NOINLINE uint32_t minus(uint32_t x) { return (uint32_t)((int32_t)x * -36); }

void main(void) {
    static const uint32_t values[] = {1, 0xff, 0x12345678ul, 0xfffffffful};
    // CHECK: 00000003 0000000a 01000101 00000024 000003e8 ffffffdc
    // CHECK-NEXT: 000002fd 000009f6 ff00ffff 000023dc 0003e418 ffffdc24
    // CHECK-NEXT: 369d0368 b60b60b0 be8ace78 8f5c28e0 1c71c4c0 70a3d720
    // CHECK-NEXT: fffffffd fffffff6 fefffeff ffffffdc fffffc18 00000024
    for (uint8_t i = 0; i < 4; ++i) {
        in = values[i];
        sim_hex32(by3(in));
        sim_putc(' ');
        sim_hex32(by10(in));
        sim_putc(' ');
        sim_hex32(by257(in));
        sim_putc(' ');
        sim_hex32(by36(in));
        sim_putc(' ');
        sim_hex32(by1000(in));
        sim_putc(' ');
        sim_hex32(minus(in));
        sim_putc('\n');
    }
    sim_exit();
}
