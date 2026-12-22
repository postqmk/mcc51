// A byte compared with a constant and kept as a value uses cjne when the
// byte is in R0-R7 or @Ri. Every byte value against 0, 1, 127, 128 and 255
// for ==, !=, < and >=, signed compares, and a byte in direct memory, which
// keeps the arithmetic form. LLVM turns several of these into others, such
// as x < 1 into x == 0.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_cmp-cjne.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint8_t in8;
volatile __data uint8_t direct;
__idata uint8_t cell;

#define CMP(name, op, k) \
    NOINLINE uint8_t name(uint8_t x) { return x op k; }
#define SCMP(name, op, k) \
    NOINLINE uint8_t name(int8_t x) { return x op k; }
#define ALL(op, tag)                                                          \
    CMP(tag##0, op, 0) CMP(tag##1, op, 1) CMP(tag##127, op, 127)              \
    CMP(tag##128, op, 128) CMP(tag##255, op, 255)

// ASM-LABEL: _eq0:
// ASM-NEXT: _eq0$0:
// ASM-NEXT: clr a
// ASM-NEXT: cjne r7,#0x00,_eq0$1
// ASM-NEXT: _eq0$2:
// ASM-NEXT: inc a
// ASM-NEXT: _eq0$1:
// ASM-LABEL: _eq127:
// ASM: cjne r7,#0x7f,_eq127$1
// ASM-NEXT: _eq127$2:
// ASM-NEXT: inc a
ALL(==, eq)
// x != 0 is shorter without cjne.
// ASM-LABEL: _ne0:
// ASM-NOT: cjne
// ASM: ret
// ASM-LABEL: _ne128:
// ASM: clr a
// ASM-NEXT: cjne r7,#0x80,_ne128$1
// ASM-NEXT: _ne128$2:
// ASM-NEXT: dec a
// ASM-NEXT: _ne128$1:
// ASM-NEXT: inc a
ALL(!=, ne)
// ASM-LABEL: _lt127:
// ASM: clr a
// ASM-NEXT: cjne r7,#0x7f,_lt127$1
// ASM-NEXT: _lt127$1:
// ASM-NEXT: rlc a
ALL(<, lt)
ALL(>=, ge)
// ASM-LABEL: _slt1:
// ASM-NOT: cjne
// ASM: ret
SCMP(slt1, <, 1) SCMP(slt0, <, 0) SCMP(sge127, >=, 127) SCMP(sge0, >=, 0)

// ASM-LABEL: _ind:
// ASM: clr a
// ASM-NEXT: cjne @r0,#0x07,_ind$1
NOINLINE uint8_t ind(__idata uint8_t *p) { return *p == 7; }

// ASM-LABEL: _dir:
// ASM-NOT: cjne
// ASM: ret
NOINLINE uint8_t dir(void) { return direct == 9; }

typedef uint8_t (*cmp_fn)(uint8_t);
static const cmp_fn fns[] = {eq0, eq1, eq127, eq128, eq255, ne0, ne1, ne127, ne128, ne255,
                             lt0, lt1, lt127, lt128, lt255, ge0, ge1, ge127, ge128, ge255};

static uint16_t sum;
static void mix(uint8_t v) { sum = (uint16_t)((sum << 1 | sum >> 15) ^ v); }

void main(void) {
    for (uint16_t i = 0; i < 256; ++i) {
        uint8_t x = (uint8_t)i;
        in8 = x;
        x = in8;
        for (uint8_t f = 0; f < sizeof fns / sizeof fns[0]; ++f) mix(fns[f](x));
        mix(slt1((int8_t)x));
        mix(slt0((int8_t)x));
        mix(sge127((int8_t)x));
        mix(sge0((int8_t)x));
        cell = x;
        mix(ind(&cell));
        direct = x;
        mix(dir());
    }
    sim_hex16(sum);
    sim_putc('\n');
    // CHECK: a56f
    sim_exit();
}
