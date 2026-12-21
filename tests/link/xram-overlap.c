// An __at XDATA object may not share bytes with storage the link assigns:
// zeroed objects, initialized objects or the frame overlay, in whole or in
// part. Adjacent objects and objects above ordinary XRAM are fine.
// RUN: rm -rf %t && mkdir -p %t
// Zeroed objects take 1-8, the initialized one 9-12, the overlay 13-20.
// RUN: %mcc51 -c %s -DAT=0x0001 -o %t/first.bc
// RUN: not %mcc51 link %t/first.bc -o %t/fw.hex 2>&1 | FileCheck %s
// RUN: %mcc51 -c %s -DAT=0x0008 -DSIZE=2 -o %t/partial.bc
// RUN: not %mcc51 link %t/partial.bc -o %t/fw.hex 2>&1 | FileCheck %s
// RUN: %mcc51 -c %s -DAT=0x000c -o %t/init.bc
// RUN: not %mcc51 link %t/init.bc -o %t/fw.hex 2>&1 | FileCheck %s
// RUN: %mcc51 -c %s -DAT=0x0014 -o %t/overlay.bc
// RUN: not %mcc51 link %t/overlay.bc -o %t/fw.hex 2>&1 | FileCheck %s
// RUN: %mcc51 -c %s -DAT=0x0015 -o %t/adjacent.bc
// RUN: %mcc51 link %t/adjacent.bc -o %t/fw.hex 2>&1 | count 0
// RUN: %mcc51 -c %s -DAT=0xff80 -DSIZE=4 -o %t/high.bc
// RUN: %mcc51 link %t/high.bc -o %t/fw.hex 2>&1 | count 0
// CHECK: error: '{{_?}}placed' at XDATA 0x{{[0-9a-f]+}} overlaps the program's own storage at 0x0001-0x0014
#include <stdint.h>
#ifndef SIZE
#define SIZE 1
#endif

volatile __xdata __at(AT) uint8_t placed[SIZE];
volatile __xdata uint8_t zeroed[8];
volatile __xdata uint8_t init[4] = {1, 2, 3, 4};
volatile __data uint8_t n;

__attribute__((noinline)) static void fill(volatile uint8_t *p) { p[n & 7] = n; }

void main(void) {
    volatile uint8_t frame[8];
    fill(frame);
    zeroed[n & 7] = frame[n & 7];
    init[n & 3] = 5;
    placed[0] = 0x43;
    for (;;) {
    }
}
