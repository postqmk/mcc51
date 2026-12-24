// Sharing a place between the ends of a copy takes one more frame byte
// here. With room for it, copies are merged. With exactly the two bytes that
// the frame needs otherwise, they are not, and nothing moves to XRAM. With
// less, values do move.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c %s -DSIZE=117 -o %t/room.bc
// RUN: %mcc51 link -v %t/room.bc -o %t/fw.hex 2>&1 | FileCheck %s --check-prefix=ROOM
// ROOM-NOT: unmerged
// ROOM: frames 0x7d-0x80
// RUN: %mcc51 -c %s -DSIZE=118 -o %t/tight.bc
// RUN: %mcc51 link -v %t/tight.bc -o %t/fw.hex 2>&1 | FileCheck %s --check-prefix=TIGHT
// TIGHT: copies stay unmerged for lack of direct RAM
// TIGHT-NOT: XRAM frames
// TIGHT: frames 0x7e-0x80
// RUN: %mcc51 -c %s -DSIZE=119 -o %t/full.bc
// RUN: %mcc51 link -v %t/full.bc -o %t/fw.hex 2>&1 | FileCheck %s --check-prefix=FULL
// FULL: XRAM frames for the values of main
#include <stdint.h>

volatile __data uint8_t big[SIZE];
volatile uint8_t io;

void main(void) {
    big[0] = 1;
    uint8_t a = io, b = io, c = io, d = io, e = io, f = io, g = io, h = io, i = io;
    for (uint8_t n = io; n; --n) {
        a = (uint8_t)(d - b);
        h = (uint8_t)(b ^ d);
        d = (uint8_t)(a + g);
    }
    io = a;
    io = b;
    io = c;
    io = d;
    io = e;
    io = f;
    io = g;
    io = h;
    io = i;
}
