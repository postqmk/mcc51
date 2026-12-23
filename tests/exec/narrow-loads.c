// A load reads only the bytes its users look at, and a compare leaves out
// bytes known to be zero on both sides. Bitfields in 16 and 32 bits, bytes
// and halves of 32-bit objects, next to neighbours that must not matter.
// Volatile objects are read in full.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --link=--no-promote-data --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_narrow-loads.asm
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

struct {
    uint8_t before;
    uint16_t flags;
    uint8_t between;
    uint32_t wide;
    uint8_t after;
} o;
volatile uint16_t status;
volatile uint32_t source = 0x89abcdefu;

// ASM-LABEL: _low_bit:
// ASM: movx a,@dptr
// ASM-NOT: movx
// ASM-NOT: orl a,#0x00
// ASM: ret
NOINLINE uint8_t low_bit(void) {
    if (o.flags & 0x0080) return 1;
    return 2;
}

// ASM-LABEL: _high_bit:
// ASM: mov dptr,#(_o{{.*}} + 0x000{{[0-9]}})
// ASM-NEXT: movx a,@dptr
// ASM-NOT: movx
// ASM: ret
NOINLINE uint8_t high_bit(void) {
    if (o.flags & 0x0100) return 1;
    return 2;
}

NOINLINE uint8_t both(void) {
    if (o.flags & 0x0180) return 1;
    return 2;
}

NOINLINE uint8_t third_byte(void) { return (uint8_t)(o.wide >> 16); }
NOINLINE uint16_t upper_half(void) { return (uint16_t)(o.wide >> 16); }
NOINLINE uint8_t field(void) { return (uint8_t)((o.wide >> 10) & 0x3f); }   // bits 10-15
NOINLINE uint8_t across(void) { return (uint8_t)((o.wide >> 12) & 0xff); } // bits 12-19

// ASM-LABEL: _read_status:
// ASM: movx a,@dptr
// ASM: movx a,@dptr
// ASM: ret
// ASM-LABEL: _less:
NOINLINE uint8_t read_status(void) { return (uint8_t)(status & 1); }

NOINLINE uint8_t less(uint8_t a, uint8_t b) { return (uint16_t)(a + 1u) < (uint16_t)b; }
NOINLINE uint8_t same(uint8_t a, uint8_t b) { return (uint16_t)(a * 2u) == (uint16_t)b; }

int main(void) {
    o.before = 0xff;
    o.between = 0xff;
    o.after = 0xff;
    o.wide = source;
    // CHECK: 020202 010201 020101 010101
    static const uint16_t values[4] = {0xfe7f, 0xfeff, 0xff7f, 0xffff};
    for (uint8_t i = 0; i < 4; ++i) {
        o.flags = values[i];
        sim_hex8(low_bit());
        sim_hex8(high_bit());
        sim_hex8(both());
        sim_putc(' ');
    }
    sim_putc('\n');
    // CHECK-NEXT: ab 89ab 33 bc 01
    sim_hex8(third_byte());
    sim_putc(' ');
    sim_hex16(upper_half());
    sim_putc(' ');
    sim_hex8(field());
    sim_putc(' ');
    sim_hex8(across());
    sim_putc(' ');
    status = 0xff01;
    sim_hex8(read_status());
    sim_putc('\n');
    // CHECK-NEXT: 0100000100 010000
    sim_hex8(less(0, 2));
    sim_hex8(less(1, 2));
    sim_hex8(less(255, 0));
    sim_hex8(less(253, 255));
    sim_hex8(less(255, 255));
    sim_putc(' ');
    sim_hex8(same(127, 254));
    sim_hex8(same(128, 0));
    sim_hex8(same(1, 3));
    sim_putc('\n');
    sim_exit();
    return 0;
}
