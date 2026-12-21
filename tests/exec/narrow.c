// Generic pointer parameters and results of internal functions take the
// space every caller passes or every return yields: XDATA through a chain
// of calls, CODE, null mixed with XDATA, and a returned element address
// or null. A parameter that receives both spaces stays generic. Values,
// null tests and comparisons must not change.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: %mcc51 link %t/u0_narrow.bc --emit-ir %t/opt.ll -o %t/fw.hex
// RUN: FileCheck %s --check-prefix=IR < %t/opt.ll
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#include <stddef.h>

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

static uint8_t buf[6] = {1, 2, 3, 4, 5, 6};
static uint8_t buf2[3] = {7, 8, 9};
static const uint8_t rom[4] = {0x10, 0x20, 0x30, 0x40};
static const uint8_t rom2[2] = {0x55, 0x66};
static uint8_t slots[3] = {0x33, 0x44, 0x66};
static const uint8_t ids[3] = {3, 4, 6};
volatile uint8_t vsel = 1, vn = 6, vi = 2;

// IR-DAG: define internal {{.*}} @sum_bytes(ptr addrspace(20)
static NOINLINE uint8_t sum_bytes(const uint8_t *p, uint8_t n) {
    uint8_t s = 0;
    while (n--) s += *p++;
    return s;
}

// IR-DAG: define internal {{.*}} @sum_tail(ptr addrspace(20)
static NOINLINE uint8_t sum_tail(const uint8_t *p, uint8_t n) {
    return sum_bytes(p + 1, n - 1);
}

// IR-DAG: define internal {{.*}} @rom_at(ptr addrspace(21)
static NOINLINE uint8_t rom_at(const uint8_t *p, uint8_t i) {
    return p[i];
}

// IR-DAG: define internal {{.*}} @maybe(ptr addrspace(20)
static NOINLINE uint8_t maybe(const uint8_t *p) {
    return p ? *p : 0xee;
}

// IR-DAG: define internal {{.*}} ptr addrspace(20) @find(
static NOINLINE uint8_t *find(uint8_t id) {
    for (uint8_t i = 0; i < 3; ++i)
        if (ids[i] == id) return &slots[i];
    return NULL;
}

// IR-DAG: define internal {{.*}} @either(ptr {{[b-z][a-z]*}} 
static NOINLINE uint8_t either(const uint8_t *p) {
    return p[1];
}

void main(void) {
    sim_hex8(sum_tail(buf, vn));  // 2+3+4+5+6
    sim_hex8(sum_tail(buf2, 3));  // 8+9
    sim_hex8(rom_at(rom, vi));
    sim_hex8(rom_at(rom2, 1));
    sim_hex8(maybe(buf + 3));
    sim_hex8(maybe(NULL));
    sim_hex8(maybe(buf2 + vi));
    uint8_t *p = find(4);
    sim_putc(p == NULL ? 'n' : 'y');
    sim_hex8(p ? *p : 0);
    sim_putc(find(5) == NULL ? 'n' : 'y');
    if (p) *p = 0x99;
    sim_hex8(slots[1]);
    sim_putc(p == &slots[1] ? '=' : '!');
    sim_hex8(either(vsel ? buf : rom));
    sim_hex8(either(rom));
    sim_putc('\n');
    // CHECK: 1411306604ee09y44n99=0220
    sim_exit();
}
