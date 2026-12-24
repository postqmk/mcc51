// Volatile arrays are accessed in XDATA without going through a generic
// pointer, and the address of an element is converted to a generic pointer
// without a test for null.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_pointers-known.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

struct slot {
    uint8_t key;
    uint16_t value;
};
volatile struct slot slots[5];
volatile uint8_t bytes[300];
uint8_t plain[300];
uint8_t *volatile where;
volatile uint8_t at = 2;
volatile uint16_t far = 299;

// ASM-LABEL: _put:
// ASM-NOT: {{jz|jnz|add a,#0xc0|add a,#0x40}}
// ASM: ret
NOINLINE void put(uint8_t i, uint16_t v) {
    slots[i].key = i;
    slots[i].value = v;
}

// ASM-LABEL: _get:
// ASM-NOT: {{jz|jnz|add a,#0xc0|add a,#0x40}}
// ASM: ret
NOINLINE uint16_t get(uint8_t i) { return slots[i].value + slots[i].key; }

// ASM-LABEL: _bump:
// ASM-NOT: {{jz|jnz|add a,#0xc0|add a,#0x40}}
// ASM: ret
NOINLINE void bump(uint16_t i) { bytes[i] += 3; }

// ASM-LABEL: _aim:
// ASM-NOT: {{jz|jnz}}
// ASM: add a,#0xc0
// ASM-NOT: {{jz|jnz}}
// ASM: ret
NOINLINE void aim(uint16_t i) { where = &plain[i]; }

// The pointer that is stored is also the address it is stored to.
void *volatile self[3];
NOINLINE void loop(uint8_t i) { self[i] = (void *)&self[i]; }

void main(void) {
    for (uint8_t i = 0; i < 5; ++i) put(i, (uint16_t)(0x1200 + i));
    sim_hex16(get(at));
    // CHECK: 1204
    bump(far);
    bump(far);
    bump(0);
    sim_hex8(bytes[299]);
    sim_hex8(bytes[298]);
    sim_hex8(bytes[0]);
    // CHECK-SAME: 060003
    aim(far);
    *where = 0x5a;
    sim_hex8(plain[299]);
    aim(0);
    sim_putc(where == plain ? 'y' : 'n');
    // CHECK-SAME: 5ay
    loop(at);
    void *volatile *p = (void *volatile *)self[at];
    sim_putc(*p == (void *)p ? 'y' : 'n');
    sim_putc(self[1] ? 'n' : 'y');
    // CHECK-SAME: yy
    sim_putc('\n');
    sim_exit();
}
