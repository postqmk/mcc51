// 16-bit +1 and -1 through A, rewritten after allocation: in place in
// R0-R7 ("inc lo; cjne lo,#0,L; inc hi"), in place in a frame slot
// ("inc lo; mov a,lo; jnz L; inc hi") and into DPTR ("inc dptr"). Edge
// values, a pointer whose next byte is on the next page, an old value that
// stays live, and a volatile counter whose accesses must keep their number
// and order.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_incdec16.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint8_t in8, sink8;
volatile uint16_t in16, sink16;
volatile uint16_t vcount;
uint16_t (*volatile fp)(uint16_t);
__xdata __at(0x01fe) uint8_t edge[4];
const uint8_t *volatile gp;
__xdata uint8_t *volatile xp;

NOINLINE uint16_t mix5a(uint16_t v) { return (uint16_t)(v ^ 0x5a5a); }

// ASM-LABEL: _up:
// ASM: inc r7
// ASM-NEXT: cjne r7,#0x00,
NOINLINE uint16_t up(uint16_t from, uint16_t to) {
    uint16_t c = 0;
    for (uint16_t i = from; i != to; ++i) c ^= i;
    return c;
}

// ASM-LABEL: _down:
// ASM: dec r7
// ASM-NEXT: cjne r7,#0xff,
NOINLINE uint16_t down(uint16_t n, uint16_t to) {
    uint16_t c = 0;
    while (n != to) {
        --n;
        c ^= n;
    }
    return c;
}

// The old value is still needed: no rewrite.
// ASM-LABEL: _post:
// ASM-NOT: cjne
// ASM: ret
NOINLINE uint16_t post(uint16_t v) {
    uint16_t old = v++;
    sink16 = v;
    return (uint16_t)(old * 3u) ^ v;
}

// Live across indirect calls, so in a frame slot.
// ASM-LABEL: _slot_up:
// ASM: inc 0x
// ASM-NEXT: mov a,0x
// ASM-NEXT: jnz
NOINLINE uint16_t slot_up(uint16_t v) {
    uint16_t r = fp(v);
    ++v;
    r ^= fp(v);
    return (uint16_t)(r + v);
}

// ASM-LABEL: _slot_down:
// ASM: dec 0x
// ASM-NEXT: mov a,0x
// ASM-NEXT: cjne a,#0xff,
NOINLINE uint16_t slot_down(uint16_t v) {
    uint16_t r = fp(v);
    --v;
    r ^= fp(v);
    return (uint16_t)(r + v);
}

// ASM-LABEL: _next:
// ASM: mov dpl,r7
// ASM-NEXT: mov dph,r6
// ASM-NEXT: inc dptr
NOINLINE uint8_t next(const uint8_t *p) { return p[1]; }
NOINLINE uint8_t xnext(__xdata uint8_t *p) { return p[1]; }

// ASM-LABEL: _vinc:
// ASM: mov r7,_vcount
// ASM-NEXT: mov r6,(_vcount + 0x0001)
// ASM-NOT: _vcount
// ASM: mov _vcount,r7
// ASM-NEXT: mov (_vcount + 0x0001),r6
// ASM-NOT: _vcount
// ASM: ret
NOINLINE void vinc(void) { vcount++; }

static const uint16_t values[] = {0x0000, 0x0001, 0x00fe, 0x00ff, 0x0100, 0x7fff,
                                  0x8000, 0x80ff, 0xff00, 0xfffe, 0xffff, 0x1234};

static uint16_t sum;
static void mix(uint16_t v) { sum = (uint16_t)((sum << 3 | sum >> 13) ^ v); }

void main(void) {
    fp = mix5a;
    for (uint8_t i = 0; i < 4; ++i) edge[i] = (uint8_t)(0x11 * (i + 1));
    for (uint8_t i = 0; i < sizeof values / sizeof values[0]; ++i) {
        in16 = values[i];
        uint16_t v = in16;
        mix(up(v, (uint16_t)(v + 1)));
        mix(up(v, (uint16_t)(v + 2)));
        mix(down(v, (uint16_t)(v - 1)));
        mix(down(v, (uint16_t)(v - 2)));
        mix(post(v));
        mix(slot_up(v));
        mix(slot_down(v));
        vcount = v;
        vinc();
        mix(vcount);
    }
    gp = (const uint8_t *)edge;
    xp = edge;
    mix(next(gp));
    mix(xnext(xp));
    gp = (const uint8_t *)edge + 1;
    xp = edge + 1;
    mix(next(gp));
    mix(xnext(xp));
    sim_hex16(sum);
    sim_putc('\n');
    // CHECK: 8a92
    sim_exit();
}
