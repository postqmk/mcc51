// Converting a null pointer to another pointer type yields a null pointer
// (C11 6.3.2.3p4), between XDATA, CODE and generic pointers alike. A
// non-null pointer keeps its object. Also the shape that exposed it: a
// lookup returning an element address or NULL, after mcc51 has moved the
// array into XDATA space.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// SDCC 4.6 adds its CODE tag (0x80) to a null __code pointer converted to
// generic, so that comparison alone differs: an SDCC defect, kept visible.
// RUN: %run-sdcc %s | FileCheck %s --check-prefix=SDCC
#include "sim.h"
#include <stddef.h>

volatile uint8_t vsel = 0, vone = 1;
__xdata uint8_t xobj = 0x5a;
__code const uint8_t cobj = 0xc3;
__xdata uint8_t *volatile xnull = NULL;
uint8_t *volatile gnull = NULL;

static const uint8_t ids[3] = {3, 4, 6};
static uint8_t slots[3] = {0x33, 0x44, 0x66};

static uint8_t *find(uint8_t id) {
    for (uint8_t i = 0; i < 3; ++i)
        if (ids[i] == id) return &slots[i];
    return NULL;
}

static void yn(int b) { sim_putc(b ? 'y' : 'n'); }

void main(void) {
    __xdata uint8_t *x = vsel ? &xobj : xnull;
    uint8_t *g = (uint8_t *)x; // XDATA -> generic
    yn(g == NULL);
    __xdata uint8_t *back = (__xdata uint8_t *)gnull; // generic -> XDATA
    yn(back == NULL);
    __code const uint8_t *c = vsel ? &cobj : (__code const uint8_t *)NULL;
    const uint8_t *gc = (const uint8_t *)c; // CODE -> generic
    yn(gc == NULL);
    // Non-null conversions still reach the objects.
    x = vone ? &xobj : xnull;
    g = (uint8_t *)x;
    yn(g != NULL);
    sim_hex8(*g);
    gc = (const uint8_t *)(vone ? &cobj : (__code const uint8_t *)NULL);
    sim_hex8(*gc);
    // Lookup returning NULL or an element.
    yn(find(5) == NULL);
    uint8_t *p = find(4);
    yn(p != NULL);
    sim_hex8(p ? *p : 0);
    sim_putc('\n');
    // CHECK: yyyy5ac3yy44
    // SDCC: yyny5ac3yy44
    sim_exit();
}
