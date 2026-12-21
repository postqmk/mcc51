// Interrupt handlers preempting main-line work: a helper shared with main
// (cloned per context), one handler on its own register bank, critical
// sections, and initialized __data/__idata objects.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

__sfr __at(0x88) TCON;
__sfr __at(0x89) TMOD;
__sfr __at(0x8a) TL0;
__sfr __at(0x8b) TL1;
__sfr __at(0x8c) TH0;
__sfr __at(0x8d) TH1;
__sfr __at(0xa8) IE;
__sbit __at(0x8c) TR0;
__sbit __at(0x8e) TR1;
__sbit __at(0xa9) ET0;
__sbit __at(0xab) ET1;
__sbit __at(0xaf) EA;

volatile uint8_t ticks0, ticks1;
volatile uint16_t work0;
volatile uint32_t work1;
__data uint8_t dcount = 7;
__data uint16_t dsum;
__idata uint8_t ibuf[4] = {9, 8, 7, 6};

static uint16_t mix(uint16_t v) {
    return (uint16_t)(v * 3u + 1);
}

// Each handler stops its timer after 50 ticks so the counts cannot wrap.
void timer0_isr(void) __interrupt(1) {
    if (++ticks0 == 50) ET0 = 0;
    work0 = mix(work0);
}

void timer1_isr(void) __interrupt(3) __using(2) {
    if (++ticks1 == 50) ET1 = 0;
    work1 = work1 * 5 + mix((uint16_t)work1);
}

void main(void) {
    TMOD = 0x12; // timer 0: 8-bit auto-reload, timer 1: 16-bit
    TH0 = 0x00;
    TH1 = 0xc0;
    TR0 = 1;
    TR1 = 1;
    ET0 = 1;
    ET1 = 1;
    EA = 1;

    uint32_t acc = 0;
    for (uint16_t i = 0; i < 3000; ++i) acc += (uint32_t)(mix(i) ^ i) * (i & 7);
    while (ticks0 < 5 || ticks1 < 5) {
    }

    uint8_t inside, after;
    __critical {
        inside = IE;
        dcount += ibuf[1];
    }
    after = IE;
    EA = 0;

    sim_hex32(acc); // CHECK: 027968a4
    sim_putc('\n');
    uint16_t w0 = 0;
    for (uint8_t t = ticks0; t; --t) w0 = mix(w0);
    uint32_t w1 = 0;
    for (uint8_t t = ticks1; t; --t) w1 = w1 * 5 + mix((uint16_t)w1);
    sim_hex8(w0 == work0);
    sim_hex8(w1 == work1);
    sim_putc('\n'); // CHECK-NEXT: 0101
    sim_hex8(inside & 0x80);
    sim_hex8(after & 0x80);
    sim_putc('\n'); // CHECK-NEXT: 0080
    for (uint8_t i = 0; i < 4; ++i) dsum += ibuf[i] * dcount;
    sim_hex8(dcount);
    sim_putc(' ');
    sim_hex16(dsum);
    sim_putc('\n'); // CHECK-NEXT: 0f 01c2
    sim_exit();
}
