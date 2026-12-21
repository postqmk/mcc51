// A volatile object written back to itself is a read and a write, also when
// both ends of the move are the same direct address.
// RUN: %run --keep %t.dir %s | FileCheck %s
// RUN: FileCheck --check-prefix=ASM %s < %t.dir/u0_volatile.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__sfr __at(0x87) PCON_;
__sfr __at(0x89) TMOD_;
__sfr __at(0x8b) TL1_;
__sfr __at(0x8d) TH1_;
__sfr __at(0x90) P1_;
__sfr __at(0x98) SCON_;
__sfr __at(0x99) SBUF_;
__sbit __at(0x8e) TR1_;
__sbit __at(0x99) TI_;

volatile uint8_t promoted = 1;
__data volatile uint8_t direct = 2;

// ASM-LABEL: {{^}}_write_back:
// ASM: mov _P1_,_P1_
// ASM: mov _P1_,_P1_
// ASM: mov _promoted,_promoted
// ASM: mov _direct,_direct
// ASM: ret
NOINLINE void write_back(void) {
    P1_ = P1_;
    P1_ |= 0;
    promoted = promoted;
    direct = direct;
}

void main(void) {
    // Writing SBUF starts the transmitter, which raises TI.
    SCON_ = 0x40;
    TMOD_ = 0x20;
    TH1_ = TL1_ = 0xff;
    TR1_ = 1;
    SBUF_ = SBUF_;
    for (uint16_t n = 0; n < 60000u && !TI_; n++) {}
    sim_hex8(TI_);
    write_back();
    sim_hex8(promoted);
    sim_hex8(direct);
    sim_putc('\n'); // CHECK: 010102
    sim_exit();
}
