// A branch on an ordered compare with a constant adds the constant's
// complement and tests the carry. Unsigned and signed, with the constant
// on either side, at the edges of every width, for constants whose low
// bytes are zero, and for the sign tests that must stay as they are.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_cmp-const.asm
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

uint32_t hash = 1;
uint8_t taken;

static void mix(uint8_t v) {
    hash = (hash << 5) + hash + v;
}

// One function per constant: all four orders, each as its own branch.
#define TEST(name, type, k)                                                    \
    NOINLINE void name(type x) {                                               \
        taken = 0;                                                             \
        if (x < (type)(k)) taken |= 1;                                         \
        if (x <= (type)(k)) taken |= 2;                                        \
        if (x > (type)(k)) taken |= 4;                                         \
        if (x >= (type)(k)) taken |= 8;                                        \
    }

#define U8(T) T(0) T(1) T(2) T(127) T(128) T(129) T(254) T(255)
#define TU8(k) TEST(u8_##k, uint8_t, k)
#define TS8(k) TEST(s8_##k, int8_t, k)
U8(TU8) U8(TS8)

#define W16(T) T(0x0000) T(0x0001) T(0x00ff) T(0x0100) T(0x0101) T(0x1200) T(0x7fff) T(0x8000) T(0x8001) T(0xff00) T(0xfffe) T(0xffff)
#define TU16(k) TEST(u16_##k, uint16_t, k)
#define TS16(k) TEST(s16_##k, int16_t, k)
W16(TU16) W16(TS16)

#define W32(T) T(0x00000001) T(0x0000ffff) T(0x00010000) T(0x00ff0000) T(0x7fffffff) T(0x80000000) T(0x80000001) T(0xfffeffff) T(0xffffffff)
#define TU32(k) TEST(u32_##k, uint32_t, k##UL)
#define TS32(k) TEST(s32_##k, int32_t, k##UL)
W32(TU32) W32(TS32)

// ASM-LABEL: _short_wait:
// ASM-NOT: clr c
// ASM: add a,#0x0c
// ASM-NOT: clr c
// ASM: ret
NOINLINE void short_wait(uint16_t x) {
    if (x < 500) taken = 1;
}

// Only the top byte matters.
// ASM-LABEL: _high:
// ASM: mov a,r6
// ASM-NEXT: add a,#0xee
// ASM-NEXT: jnc
NOINLINE void high(uint16_t x) {
    if (x >= 0x1200) taken = 1;
}

static uint8_t next(uint8_t *s) {
    *s = (uint8_t)(*s * 77 + 45);
    return *s;
}

#define RUN8(k) u8_##k((uint8_t)i); mix(taken); s8_##k((int8_t)i); mix(taken);
#define NEAR16(k) for (j = 0; j < 5; ++j) { v = (uint16_t)(k##U + j - 2U); u16_##k(v); mix(taken); s16_##k((int16_t)v); mix(taken); \
        v = (uint16_t)(k##U + j * 256U - 512U); u16_##k(v); mix(taken); s16_##k((int16_t)v); mix(taken); }
#define NEAR32(k) for (j = 0; j < 5; ++j) { w = k##UL + j - 2; u32_##k(w); mix(taken); s32_##k((int32_t)w); mix(taken); \
        w = k##UL + ((uint32_t)j << 16) - 0x20000UL; u32_##k(w); mix(taken); s32_##k((int32_t)w); mix(taken); }
#define RANDOM16(k) u16_##k(v); mix(taken); s16_##k((int16_t)v); mix(taken);

int main(void) {
    uint16_t i, v;
    uint32_t w;
    uint8_t j, seed = 9;
    // CHECK: 41511103 8f11a30c 54067df0 00010001
    for (i = 0; i < 256; ++i) {
        if (i == 5) i = 124;
        if (i == 133) i = 250;
        U8(RUN8)
    }
    sim_hex32(hash);
    sim_putc(' ');
    W16(NEAR16)
    for (i = 0; i < 40; ++i) {
        v = next(&seed);
        v = (uint16_t)(v << 8 | next(&seed));
        W16(RANDOM16)
    }
    sim_hex32(hash);
    sim_putc(' ');
    W32(NEAR32)
    sim_hex32(hash);
    sim_putc(' ');
    taken = 0; short_wait(500); sim_hex8(taken); short_wait(499); sim_hex8(taken);
    taken = 0; high(0x11ff); sim_hex8(taken); high(0x1200); sim_hex8(taken);
    sim_putc('\n');
    sim_exit();
    return 0;
}
