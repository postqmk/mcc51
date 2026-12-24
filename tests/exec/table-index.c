// A byte of a constant table is read with the index in A and the table in
// DPTR: with a byte index into a table of any size, and with any index into
// a table of up to 256 bytes. Offsets before and after the index, both ends
// of the tables and negative indexes read the right byte.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_table-index.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

// Entry i is i * 7 + 1, plus 16 for each 64 entries.
#define E1(i) (uint8_t)((i) * 7 + 1 + (i) / 64 * 16)
#define E4(i) E1(i), E1(i + 1), E1(i + 2), E1(i + 3)
#define E16(i) E4(i), E4(i + 4), E4(i + 8), E4(i + 12)
#define E64(i) E16(i), E16(i + 16), E16(i + 32), E16(i + 48)
const uint8_t small[16] = {E16(0)};
const uint8_t full[256] = {E64(0), E64(64), E64(128), E64(192)};
const uint8_t large[320] = {E64(0), E64(64), E64(128), E64(192), E64(256)};

// ASM-LABEL: _by_byte:
// ASM: mov dptr,#_small
// ASM-NEXT: mov a,r7
// ASM-NEXT: movc a,@a+dptr
NOINLINE uint8_t by_byte(uint8_t i) { return small[i]; }

// The byte index may reach past 256.
// ASM-LABEL: _far:
// ASM: mov dptr,#(_large + 0x0040)
// ASM-NEXT: mov a,r7
// ASM-NEXT: movc a,@a+dptr
NOINLINE uint8_t far(uint8_t i) { return large[i + 64]; }

// ASM-LABEL: _by_word:
// ASM: mov dptr,#_full
// ASM-NEXT: mov a,r7
// ASM-NEXT: movc a,@a+dptr
NOINLINE uint8_t by_word(uint16_t i) { return full[i]; }

// ASM-LABEL: _back:
// ASM: mov dptr,#_full
// ASM-NEXT: mov a,r7
// ASM-NEXT: add a,#0xc8
// ASM-NEXT: movc a,@a+dptr
NOINLINE uint8_t back(int16_t i) { return (full + 200)[i]; }

// Needs all 16 bits.
// ASM-LABEL: _anywhere:
// ASM: addc a,#(_large >> 8)
NOINLINE uint8_t anywhere(uint16_t i) { return large[i]; }

volatile uint8_t zero;

void main(void) {
    // CHECK: 016a 013a ea2a 01d1 a901 2a01 413a
    sim_hex8(by_byte(zero));
    sim_hex8(by_byte(zero + 15));
    sim_putc(' ');
    sim_hex8(by_byte(zero));
    sim_hex8(far(zero + 255) + 0x40);
    sim_putc(' ');
    sim_hex8(far(zero + 191) + 0xc0);
    sim_hex8(by_word(zero + 255));
    sim_putc(' ');
    sim_hex8(by_word(zero));
    sim_hex8(far(zero));
    sim_putc(' ');
    sim_hex8(back(zero));
    sim_hex8(back((int16_t)zero - 200));
    sim_putc(' ');
    sim_hex8(back((int16_t)zero + 55));
    sim_hex8(anywhere(zero));
    sim_putc(' ');
    sim_hex8(anywhere((uint16_t)zero + 256));
    sim_hex8(anywhere((uint16_t)zero + 319) + 0x40);
    sim_putc('\n');
    sim_exit();
}
