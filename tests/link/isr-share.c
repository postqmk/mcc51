// A helper reachable from main and an interrupt handler is cloned per
// context so each copy has its own static frame. When neither copy nor
// anything it calls has frame storage and the handler runs in bank 0, the
// handler calls the original, and its prologue saves what the helper uses.
// Handlers on another bank keep their clone: its registers are absolute.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c %s -o %t/unit.bc
// RUN: %mcc51 link --keep-function leaf --keep-function framed %t/unit.bc -o %t/fw.hex
// RUN: FileCheck %s < %t/unit.asm
// RUN: not grep -q '^_leaf.isr1:' %t/unit.asm
#include <stdint.h>

volatile __xdata uint8_t in, out0, out1, out2;
volatile __xdata uint8_t buf[24];

// Frameless: a few register temporaries.
uint8_t leaf(uint8_t v) { return (uint8_t)((v << 1) ^ 0x5a); }

// Needs IRAM slots: more live values than registers across the loop.
uint8_t framed(uint8_t v) {
    uint8_t a = v, b = v + 1, c = v + 2, d = v + 3, e = v + 4, f = v + 5, g = v + 6, h = v + 7, i = v + 8;
    for (uint8_t k = 0; k < sizeof buf; ++k) buf[k] = (uint8_t)(a + b * k + c + d + e + f + g + h + i + k);
    return (uint8_t)(a ^ b ^ c ^ d ^ e ^ f ^ g ^ h ^ i);
}

// CHECK-LABEL: _isr_bank0:
// CHECK: push 0x07
// CHECK: {{[al]}}call _leaf{{$}}
// CHECK: {{[al]}}call _framed.isr1
// CHECK: reti
void isr_bank0(void) __interrupt(1) {
    out1 = leaf(in);
    out1 = framed(in);
}

// CHECK-LABEL: _isr_bank2:
// CHECK: {{[al]}}call _leaf.isr3
// CHECK: reti
void isr_bank2(void) __interrupt(3) __using(2) { out2 = leaf(in); }

// CHECK-DAG: {{^}}_leaf.isr3:
// CHECK-DAG: {{^}}_framed.isr1:
void main(void) {
    out0 = leaf(in);
    out0 = framed(in);
}
