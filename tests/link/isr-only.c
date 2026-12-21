// A helper only a handler reaches is not cloned, but it calls functions
// that main shares and that are. It has to call the handler's copies, also
// when the reduced pipeline inlines nothing.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c %s -o %t/unit.bc
// RUN: %mcc51 link --pipeline globaldce %t/unit.bc -o %t/fw.hex
// RUN: FileCheck %s < %t/unit.asm
#include <stdint.h>

volatile __xdata uint8_t in, out0, out1;
volatile __xdata uint8_t buf[24];

// Needs a frame, so main and the handler cannot share one copy.
__attribute__((noinline)) uint8_t framed(uint8_t v) {
    uint8_t a = v, b = v + 1, c = v + 2, d = v + 3, e = v + 4, f = v + 5, g = v + 6, h = v + 7, i = v + 8;
    for (uint8_t k = 0; k < sizeof buf; ++k) buf[k] = (uint8_t)(a + b * k + c + d + e + f + g + h + i + k);
    return (uint8_t)(a ^ b ^ c ^ d ^ e ^ f ^ g ^ h ^ i);
}

// CHECK-LABEL: _only:
// CHECK: {{[al]}}call _framed.isr1
// CHECK: ret
__attribute__((noinline)) void only(void) { out1 = framed(in); }

void tick(void) __interrupt(1) { only(); }

// CHECK-LABEL: _main:
// CHECK: {{[al]}}call _framed{{$}}
void main(void) {
    for (;;) out0 = framed(in);
}
