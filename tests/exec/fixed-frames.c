// Locals whose address is taken get a fixed XDATA address when only one
// context runs their function. Callees then use plain XDATA accesses on
// them. The objects still share memory along the call graph: two large ones
// in functions that never run together fit XRAM only by overlap, while a
// caller's local survives what its callee does with its own. A function
// that main and a handler both run keeps one copy per context.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_fixed-frames.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--demote-all %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

__sfr __at(0x89) TMOD;
__sfr __at(0x8c) TH0;
__sbit __at(0x8c) TR0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#define BIG 0x900 // twice this exceeds the 4 KiB of XRAM
#else
#define NOINLINE
#define BIG 8 // SDCC keeps these on the internal stack
#endif

typedef struct {
    uint8_t row, col;
    uint16_t time;
    uint8_t pressed;
} event_t;

volatile uint8_t in = 5;
volatile uint16_t shared_errors, handler_errors, handler_runs;
event_t *current;

// ASM-LABEL: _advance:
// ASM-NOT: __mcc51_g
// ASM: ret
NOINLINE void advance(event_t *e, uint8_t by) {
    e->row += by;
    e->time += (uint16_t)(by * 256u);
    e->pressed = !e->pressed;
}

NOINLINE uint8_t big_up(uint8_t seed) {
    uint8_t buf[BIG];
    for (uint16_t i = 0; i < BIG; ++i) buf[i] = (uint8_t)(seed + i);
    buf[in] ^= 0x55;
    return buf[in] ^ buf[7];
}

NOINLINE uint8_t big_down(uint8_t seed) {
    uint8_t buf[BIG];
    for (uint16_t i = 0; i < BIG; ++i) buf[i] = (uint8_t)(seed - i);
    buf[in] ^= 0xaa;
    return buf[in] ^ buf[7];
}

// The callee has a local of its own and writes through the caller's.
NOINLINE uint8_t inner(event_t *outer) {
    event_t own = {9, 8, 0x0706, 1};
    advance(&own, in);
    advance(outer, 1);
    current->time += 0x100; // the same object through a pointer in memory
    current->col += 3;
    return own.row + (uint8_t)own.time + own.pressed;
}

NOINLINE void nested(void) {
    event_t e = {1, 2, 0x1234, 0};
    current = &e;
    uint8_t r = inner(&e);
    sim_hex8(r);
    sim_hex8(e.row);
    sim_hex8(e.col);
    sim_hex16(e.time);
    sim_hex8(e.pressed);
    sim_putc('\n');
}

// Runs in main and in the handler. A shared buffer would mix their values.
NOINLINE uint8_t fill_and_check(uint8_t seed) {
    uint8_t buf[6];
    for (uint8_t i = 0; i < 6; ++i) buf[(uint8_t)(i + in - 5)] = seed + i;
    uint8_t bad = 0;
    for (uint8_t i = 0; i < 6; ++i) bad |= buf[(uint8_t)(i + in - 5)] ^ (uint8_t)(seed + i);
    return bad;
}

void timer0_isr(void) __interrupt(1) {
    if (fill_and_check(0x80)) ++handler_errors;
    ++handler_runs;
    TH0 = 0xfa; // about 1,500 cycles of main in between
}

int main(void) {
    // CHECK: 555c
    sim_hex8(big_up(0) ^ (in ^ 7));
    sim_hex8(big_down(0x10) ^ 0xaa ^ 0x0b ^ 0x09 ^ 0x5c);
    sim_putc('\n');
    // CHECK-NEXT: 140205143401
    nested();

    TMOD = 0x01;
    TH0 = 0xfa;
    ET0 = 1;
    EA = 1;
    TR0 = 1;
    for (uint16_t i = 0; i < 1000; ++i)
        if (fill_and_check((uint8_t)i)) ++shared_errors;
    TR0 = 0;
    // CHECK-NEXT: 0000 0000 01
    sim_hex16(shared_errors);
    sim_putc(' ');
    sim_hex16(handler_errors);
    sim_putc(' ');
    sim_hex8(handler_runs > 50);
    sim_putc('\n');
    sim_exit();
    return 0;
}
