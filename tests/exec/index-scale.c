// Scaled indexes: element sizes that take a doubling, MUL AB or repeated
// doubling, with 8-bit, 16-bit and negative indexes, from an object's own
// address, a field inside it and a pointer. Every address is compared with
// one made by adding the element size step by step.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_index-scale.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

#define TABLE(size, count)                                                                             \
    typedef struct { uint8_t b[size]; } s##size;                                                       \
    __xdata s##size t##size[count];                                                                    \
    NOINLINE __xdata uint8_t *byte##size(uint8_t i) { return &t##size[i].b[size - 1]; }                \
    NOINLINE __xdata uint8_t *word##size(uint16_t i) { return &t##size[i].b[1]; }                      \
    NOINLINE __xdata uint8_t *at##size(__xdata s##size *p, uint8_t i) { return &p[i].b[1]; }           \
    NOINLINE __xdata uint8_t *from##size(__xdata s##size *p, int16_t i) { return &p[i].b[0]; }         \
    void check##size(void) {                                                                           \
        uint16_t bad = 0, at = (uint16_t)t##size;                                                      \
        for (uint16_t i = 0; i < count; ++i) {                                                         \
            if ((uint16_t)at##size(t##size + (i & 1), i & 254) != (uint16_t)(at + 1)) ++bad;           \
            if ((uint16_t)byte##size((uint8_t)i) != (uint16_t)(at + step - 1)) ++bad;                  \
            if ((uint16_t)word##size(i) != (uint16_t)(at + 1)) ++bad;                                  \
            if ((uint16_t)from##size(t##size, (int16_t)i) != at) ++bad;                                \
            if ((uint16_t)from##size(&t##size[count - 1], (int16_t)(i - (count - 1))) != at) ++bad;    \
            at += step;                                                                                \
        }                                                                                              \
        sim_hex16(bad);                                                                                \
        sim_putc(' ');                                                                                 \
    }

volatile uint16_t step;

// ASM-LABEL: _byte2:
// ASM-NOT: mul
// ASM: add a,{{acc|r7}}
// ASM: rlc a
// ASM: add a,#(_t2 + 0x0001)
TABLE(2, 256)
TABLE(3, 20)
TABLE(4, 64)
// ASM-LABEL: _byte8:
// ASM-NOT: rlc
// ASM: mul ab
// ASM-NEXT: add a,#(_t8 + 0x0007)
// ASM: mov a,b
// ASM-NEXT: addc a,#((_t8 + 0x0007) >> 8)
// ASM-LABEL: _word8:
// ASM-NOT: rlc
// ASM: ret
TABLE(8, 32)
TABLE(16, 16)
TABLE(100, 5)
TABLE(128, 4)
TABLE(256, 3)

#define RUN(size) step = size; check##size()

int main(void) {
    // CHECK: 0000 0000 0000 0000 0000 0000 0000 0000
    RUN(2);
    RUN(3);
    RUN(4);
    RUN(8);
    RUN(16);
    RUN(100);
    RUN(128);
    RUN(256);
    sim_putc('\n');
    sim_exit();
    return 0;
}
