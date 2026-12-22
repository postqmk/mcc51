// Static frames that do not fit in direct RAM. With room for them, the
// program links as it is. With less, the values of the largest frames move
// to XRAM frames until they fit. When nothing more can move, the error
// says what was moved and which calls fill the frames.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c %s -DSIZE=16 -o %t/room.bc
// RUN: %mcc51 link -v %t/room.bc -o %t/fw.hex 2>&1 | FileCheck %s --check-prefix=ROOM
// ROOM-NOT: XRAM frames
// ROOM: frames 0x
// The sizes depend on the code mcc51 generates for f.
// RUN: %mcc51 -c %s -DSIZE=48 -o %t/tight.bc
// RUN: %mcc51 link -v %t/tight.bc -o %t/fw.hex 2>&1 | FileCheck %s --check-prefix=TIGHT
// TIGHT: XRAM frames for the values of {{.*}}f
// RUN: %mcc51 -c %s -DSIZE=112 -o %t/full.bc
// RUN: not %mcc51 link %t/full.bc -o %t/fw.hex 2>&1 | FileCheck %s --check-prefix=FULL
// FULL: error: static frames need {{[0-9]+}} bytes from 0x78, past the direct RAM limit 0x80, with the values of {{.*}}f{{.*}} in XRAM frames
// FULL-NEXT: error:   {{[0-9]+}} bytes for main: main ({{[0-9]+}}) f ({{[0-9]+}})
#include <stdint.h>

volatile __data uint8_t big[SIZE];
volatile uint64_t a = 3, b = 5, c;

static __attribute__((noinline)) uint64_t f(uint64_t x, uint64_t y) {
    uint64_t s = 0;
    for (uint8_t i = 0; i < 8; ++i) s += (x ^ i) * (y + i);
    return s;
}

void main(void) {
    for (uint8_t i = 0; i < sizeof big; ++i) big[i] = i;
    c = f(a, b);
}
