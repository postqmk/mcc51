// A bool that is only tested is not masked first: its byte is 0 or 1.
// Bools read from memory, passed and returned, in branches and choices.
// Bools that are stored, inverted or counted, single bits of a byte, and
// bit-fields still give exactly 0 or 1.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_bool-test.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#include <stdbool.h>

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

struct state {
    uint8_t level;
    bool on, busy;
    uint8_t flags;
    struct {
        uint8_t low : 3;
        uint8_t enabled : 1;
        uint8_t high : 4;
    } bits;
};
__xdata struct state states[4];
volatile uint8_t in;
uint8_t marks;

// ASM-LABEL: _tested:
// ASM-NOT: anl
// ASM: ret
NOINLINE void tested(__xdata struct state *s) {
    if (s->on) marks |= 1;
    if (!s->busy) marks |= 2;
}

// ASM-LABEL: _passed:
// ASM-NOT: anl
// ASM: ret
NOINLINE uint8_t passed(bool x) { return x ? 0x21 : 0x43; }

NOINLINE uint8_t inverted(__xdata struct state *s) { return !s->on; }

NOINLINE bool returned(__xdata struct state *s) { return s->on && s->busy; }
NOINLINE uint8_t counted(__xdata struct state *s) { return (uint8_t)(s[0].on + s[1].on + s[2].on + s[3].on); }

// The bits next to the one tested must not count.
NOINLINE uint8_t single(uint8_t x) {
    uint8_t r = 0;
    bool third = (x >> 3) & 1, top = x >> 7;
    if (third) r |= 1;
    if (top) r |= 2;
    if ((uint8_t)(x << 2) >> 7) r |= 4;
    return r;
}
NOINLINE uint8_t fields(__xdata struct state *s) {
    uint8_t r = s->bits.enabled ? 1 : 0;
    if (s->bits.high & 1) r |= 2;
    return r;
}

int main(void) {
    // CHECK: 0243015500 0321005502 0043015501 012100aa03 02800601
    for (uint8_t i = 0; i < 4; ++i) {
        in = i;
        states[i].level = 0xff;
        states[i].on = in & 1;
        states[i].busy = in & 2;
        states[i].flags = 0xff;
        states[i].bits.low = 7;
        states[i].bits.enabled = in >> 1;
        states[i].bits.high = 0xe | in;
    }
    for (uint8_t i = 0; i < 4; ++i) {
        marks = 0;
        tested(&states[i]);
        sim_hex8(marks);
        sim_hex8(passed(states[i].on));
        sim_hex8(inverted(&states[i]));
        sim_hex8(returned(&states[i]) ? 0xaa : 0x55);
        sim_hex8(fields(&states[i]));
        sim_putc(' ');
    }
    sim_hex8(counted(states));
    uint8_t sum = 0;
    for (uint16_t x = 0; x < 256; ++x) sum = (uint8_t)(sum * 5 + single((uint8_t)x));
    sim_hex8(sum);
    sim_hex8(single(0xf7));
    sim_hex8(single(0x08));
    sim_putc('\n');
    sim_exit();
    return 0;
}
