// Generic pointers over CODE and XDATA, initializers holding addresses,
// struct copies and struct returns.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#include <string.h>

const char msg[] = "code";
__xdata char xbuf[8] = "xram";
__xdata char xbuf2[8];
__code const uint8_t ctab[4] = {1, 2, 3, 4};
volatile uint8_t vsel = 1, vzero = 0;

struct item {
    const char *name;
    uint16_t v;
};
const struct item items[2] = {{"ab", 1}, {"cd", 0x1234}};
struct item xitems[2] = {{"ef", 0x5678}, {msg, 0x9abc}};

typedef struct {
    uint8_t a;
    uint16_t b;
    uint32_t c;
} rec_t;
__xdata rec_t r1 = {1, 0x0203, 0x04050607};
__xdata rec_t r2;

static uint8_t gsum(const uint8_t *p, uint8_t n) {
    uint8_t s = 0;
    while (n--) s += *p++;
    return s;
}

static void gcopy(char *d, const char *s) {
    while ((*d++ = *s++)) {
    }
}

static rec_t make(uint8_t k) {
    rec_t r;
    r.a = k;
    r.b = (uint16_t)k << 8 | k;
    r.c = 0x11111111ul * k;
    return r;
}

static void print_rec(const rec_t *r) {
    sim_hex8(r->a);
    sim_putc(' ');
    sim_hex16(r->b);
    sim_putc(' ');
    sim_hex32(r->c);
    sim_putc('\n');
}

void main(void) {
    // Both arms generic: SDCC gives a conditional with a const array arm
    // the array's __code pointer type.
    const char *p = vsel ? (const char *)msg : (const char *)xbuf;
    const char *q = vzero ? (const char *)msg : (const char *)xbuf;
    sim_puts(p);
    sim_putc(' ');
    sim_puts(q);
    sim_putc('\n'); // CHECK: code xram

    sim_hex8(gsum((const uint8_t *)ctab, 4));
    sim_putc(' ');
    sim_hex8(gsum((const uint8_t *)q, 4));
    sim_putc('\n'); // CHECK-NEXT: 0a b8

    gcopy((char *)xbuf2, p);
    sim_puts((const char *)xbuf2);
    gcopy(vzero ? (char *)0 : (char *)xbuf2, q);
    sim_putc(' ');
    sim_puts((const char *)xbuf2);
    char *g = vsel ? (char *)xbuf : (char *)0;
    g[1] = 'Z';
    sim_putc(' ');
    sim_puts((const char *)xbuf);
    sim_putc('\n'); // CHECK-NEXT: code xram xZam

    for (uint8_t i = 0; i < 2; ++i) {
        sim_puts(items[i].name);
        sim_hex16(items[i].v);
        sim_puts(xitems[i].name);
        sim_hex16(xitems[i].v);
        sim_putc(' ');
    }
    sim_putc('\n'); // CHECK-NEXT: ab0001ef5678 cd1234code9abc

    r2 = r1;
    print_rec((const rec_t *)&r2); // CHECK-NEXT: 01 0203 04050607
    rec_t m = make(vsel + 2);
    print_rec(&m); // CHECK-NEXT: 03 0303 33333333
    memcpy(&m, (const void *)&r1, sizeof m);
    print_rec(&m); // CHECK-NEXT: 01 0203 04050607
    memset(&m, 0xa5, 3);
    print_rec(&m); // CHECK-NEXT: a5 a5a5 04050607
    sim_hex16(strlen(msg) + strlen((const char *)xbuf));
    sim_putc(' ');
    sim_hex8(strcmp(msg, "code") == 0);
    sim_hex8(memcmp((const char *)xbuf, "xZam", 4) == 0);
    sim_putc('\n'); // CHECK-NEXT: 0008 0101
    sim_exit();
}
