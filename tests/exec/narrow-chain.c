// Narrowing a pointer parameter replaces the function. Here callees and
// then their callers are replaced in the same round, and the note to look
// at a caller again must not outlive it. The compiler used freed memory
// there. The second link has glibc overwrite freed blocks at once, so that
// such a use crashes.
// RUN: %mcc51 -c -I %S %s -o %t.bc
// RUN: env GLIBC_TUNABLES=glibc.malloc.tcache_count=0:glibc.malloc.perturb=165 %mcc51 link --xram-size 0x1000 %t.bc -o %t.hex
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

static uint8_t a[4] = {1, 2, 3, 4};
static uint8_t b[4] = {5, 6, 7, 8};
__xdata uint8_t c[4] = {9, 10, 11, 12};
static uint16_t total = 0x8000;

static NOINLINE uint8_t add(const uint8_t *p, uint8_t n) {
    total += p[n & 3];
    return (uint8_t)total;
}
static NOINLINE uint8_t copy(const uint8_t *p, uint8_t n) {
    for (uint8_t i = 6; i--;) b[i & 3] = (uint8_t)(p[(i + n) & 3] + i);
    return b[n & 3];
}
static NOINLINE uint8_t middle(const uint8_t *p, uint8_t n) {
    uint8_t r = copy((const uint8_t *)c, n);
    return (uint8_t)(r + p[n & 3]);
}
static NOINLINE uint8_t top(const uint8_t *p, uint8_t n) {
    uint8_t r = add(a, n);
    r += middle(b, n);
    return (uint8_t)(r + p[n & 3]);
}

void main(void) {
    sim_hex8(add(b, 1));
    sim_hex8(copy(a, 2));
    sim_hex8(middle(a, 3));
    sim_hex8(top(a, 0));
    sim_hex8(top(b, 1));
    sim_hex16(total);
    sim_putc('\n'); // CHECK: 0603121a2d8009
    sim_exit();
}
