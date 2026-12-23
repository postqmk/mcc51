// Constant shifts of 8, 16 and 32 bits by every amount, left, logical
// right and arithmetic right, over edge values. Shifts by three or more
// rotate each byte and merge neighbours with a mask; shorter ones go bit
// by bit; result bytes nobody reads and source bytes they do not depend on
// are left out. Masked results exercise the last.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_shift-const.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

#define F8(k)                                                                          \
    NOINLINE uint8_t shl8_##k(uint8_t v) { return (uint8_t)(v << k); }                 \
    NOINLINE uint8_t lsr8_##k(uint8_t v) { return (uint8_t)(v >> k); }                 \
    NOINLINE uint8_t asr8_##k(uint8_t v) { return (uint8_t)((int8_t)v >> k); }
#define F16(k)                                                                         \
    NOINLINE uint16_t shl16_##k(uint16_t v) { return (uint16_t)(v << k); }             \
    NOINLINE uint16_t lsr16_##k(uint16_t v) { return (uint16_t)(v >> k); }             \
    NOINLINE uint16_t asr16_##k(uint16_t v) { return (uint16_t)((int16_t)v >> k); }
#define F32(k)                                                                         \
    NOINLINE uint32_t shl32_##k(uint32_t v) { return v << k; }                         \
    NOINLINE uint32_t lsr32_##k(uint32_t v) { return v >> k; }                         \
    NOINLINE uint32_t asr32_##k(uint32_t v) { return (uint32_t)((int32_t)v >> k); }

// A byte by 7 rotates once the other way.
// ASM-LABEL: _shl8_7:
// ASM: rr a
// ASM-NEXT: anl a,#0x80
F8(0) F8(1) F8(2) F8(3) F8(4) F8(5) F8(6) F8(7)

// By two, bit by bit is shorter: no rotation.
// ASM-LABEL: _shl16_2:
// ASM-NOT: swap
// ASM-NOT: rl a
// ASM: ret
// ASM-LABEL: _shl16_3:
// ASM: mov a,r7
// ASM-NEXT: swap a
// ASM-NEXT: rr a
// ASM-NEXT: mov r7,a
// ASM-NEXT: mov a,r6
// ASM-NEXT: swap a
// ASM-NEXT: rr a
// ASM-NEXT: xrl a,r7
// ASM-NEXT: anl a,#0xf8
// ASM-NEXT: xrl a,r7
// ASM-NEXT: mov r6,a
// ASM-NEXT: mov a,r7
// ASM-NEXT: anl a,#0xf8
// ASM-NEXT: mov r7,a
// ASM-LABEL: _lsr16_5:
// ASM: anl a,#0x07
// ASM-NOT: rrc
// ASM: ret
F16(0) F16(1) F16(2) F16(3) F16(4) F16(5) F16(6) F16(7)
F16(8) F16(9) F16(10) F16(11) F16(12) F16(13) F16(14) F16(15)

F32(0) F32(1) F32(2) F32(3) F32(4) F32(5) F32(6) F32(7)
F32(8) F32(9) F32(11) F32(12) F32(13) F32(15) F32(16) F32(17)
F32(20) F32(23) F32(24) F32(25) F32(28) F32(29) F32(31)

// Only the low byte is read: one byte rotates, the high byte is not shifted.
// ASM-LABEL: _shl3_low:
// ASM: swap a
// ASM-NEXT: rr a
// ASM-NOT: rlc
// ASM-NOT: xrl
// ASM: ret
NOINLINE uint16_t shl3_low(uint16_t v) { return (uint16_t)(v << 3) & 0xe0; }
// Bits 10-11 only: one source byte.
// ASM-LABEL: _lsr10_two:
// ASM-NOT: xrl
// ASM: ret
NOINLINE uint16_t lsr10_two(uint16_t v) { return (v >> 10) & 3; }
// Bits 5-7 of the low byte only.
NOINLINE uint16_t lsr3_low(uint16_t v) { return (v >> 3) & 28; }
// Bits from both bytes.
NOINLINE uint16_t lsr5_mid(uint16_t v) { return (v >> 5) & 0x1f8; }
// The high byte only: the low byte of the result is never computed.
NOINLINE uint8_t shl4_high(uint16_t v) { return (uint8_t)((uint16_t)(v << 4) >> 8); }
NOINLINE uint8_t lsr4_low32(uint32_t v) { return (uint8_t)(v >> 12); }

static const uint32_t values[] = {0x00000000, 0x00000001, 0x0000007f, 0x00000080, 0x000000ff,
                                  0x00000100, 0x00008000, 0x0000ffff, 0x00010000, 0x7fffffff,
                                  0x80000000, 0x80000001, 0xffffffff, 0x12345678, 0xa5c3e1f0,
                                  0xfedcba98, 0x0f0f0f0f, 0xf0f0f0f0};

static uint16_t sum;
static void mix(uint8_t v) { sum = (uint16_t)((sum << 1 | sum >> 15) ^ v); }
static void mix16(uint16_t v) { mix((uint8_t)v); mix((uint8_t)(v >> 8)); }
static void mix32(uint32_t v) { mix16((uint16_t)v); mix16((uint16_t)(v >> 16)); }

#define M8(k) mix(shl8_##k(b)); mix(lsr8_##k(b)); mix(asr8_##k(b));
#define M16(k) mix16(shl16_##k(h)); mix16(lsr16_##k(h)); mix16(asr16_##k(h));
#define M32(k) mix32(shl32_##k(v)); mix32(lsr32_##k(v)); mix32(asr32_##k(v));

volatile uint32_t in32;

void main(void) {
    for (uint8_t i = 0; i < sizeof values / sizeof values[0]; ++i) {
        in32 = values[i];
        uint32_t v = in32;
        uint16_t h = (uint16_t)v;
        uint8_t b = (uint8_t)v;
        M8(0) M8(1) M8(2) M8(3) M8(4) M8(5) M8(6) M8(7)
        M16(0) M16(1) M16(2) M16(3) M16(4) M16(5) M16(6) M16(7)
        M16(8) M16(9) M16(10) M16(11) M16(12) M16(13) M16(14) M16(15)
        M32(0) M32(1) M32(2) M32(3) M32(4) M32(5) M32(6) M32(7)
        M32(8) M32(9) M32(11) M32(12) M32(13) M32(15) M32(16) M32(17)
        M32(20) M32(23) M32(24) M32(25) M32(28) M32(29) M32(31)
        mix16(shl3_low(h)); mix16(lsr10_two(h)); mix16(lsr3_low(h)); mix16(lsr5_mid(h));
        mix(shl4_high(h)); mix(lsr4_low32(v));
        h = (uint16_t)(v >> 16);
        mix16(shl3_low(h)); mix16(lsr10_two(h)); mix16(lsr3_low(h)); mix16(lsr5_mid(h)); mix(shl4_high(h));
    }
    sim_hex16(sum);
    sim_putc('\n');
    // CHECK: cc62
    sim_exit();
}
