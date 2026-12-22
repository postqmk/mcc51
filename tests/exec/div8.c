// Divisions whose operands fit in 8 bits use DIV AB: unsigned operands
// directly, signed ones on their magnitudes with the sign restored. Every
// pair of signed and unsigned chars, as C promotes them to int, including
// -128 / -1, whose quotient needs the full int.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_div8.asm
// RUN: %run -O0 %s | FileCheck %s
// No SDCC control: SDCC 4.6.0 takes the high byte of a signed char
// quotient from the operand signs, so (signed char)-1 / 5 gives -256.
// ASM-NOT: __mcc51_{{[su]}}{{div|rem}}
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

static uint16_t hash;
NOINLINE static void mix(int v) {
    hash = (uint16_t)((hash << 3) ^ (hash >> 13) ^ (uint16_t)v);
}

NOINLINE static int sdiv(signed char a, signed char b) { return a / b; }
NOINLINE static int srem(signed char a, signed char b) { return a % b; }
NOINLINE static int udiv(unsigned char a, unsigned char b) { return a / b; }
NOINLINE static int urem(unsigned char a, unsigned char b) { return a % b; }
NOINLINE static uint16_t masked(uint16_t a, uint16_t b) { return (a & 0xff) / (b & 0xff) + (a & 0xff) % ((b & 0xff) | 1); }

void main(void) {
    int16_t a = -128;
    do {
        int16_t b = -128;
        do {
            if (b) {
                mix(sdiv((signed char)a, (signed char)b));
                mix(srem((signed char)a, (signed char)b));
            }
        } while (++b < 128);
    } while (++a < 128);
    sim_hex16(hash);
    hash = 0;
    uint16_t u = 0;
    do {
        uint16_t v = 1;
        do {
            mix(udiv((unsigned char)u, (unsigned char)v));
            mix(urem((unsigned char)u, (unsigned char)v));
        } while (++v < 256);
    } while (++u < 256);
    sim_hex16(hash);
    sim_hex16(masked(0x12f7, 0x3405) + masked(0xff80, 0x0011));
    sim_hex16(sdiv(-128, -1));
    sim_putc('\n'); // CHECK: 7361a72400430080
    sim_exit();
}
