// The generic pointer map holds CODE 0x0001-0xbfff (0xc000 as one past the
// end) and XDATA 0x0001-0x3eff. Converting any other address would silently
// name a byte in the other memory, so it is an error. A conversion of a
// computed integer needs proof that it fits; masking it is enough.
// Qualified accesses outside the map need no conversion.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c %s -o %t/ok.bc
// RUN: %mcc51 link %t/ok.bc -o %t/ok.hex 2>&1 | count 0
// RUN: %mcc51 -c %s -DBAD="(__xdata uint8_t *)0xff80" -o %t/x.bc
// RUN: not %mcc51 link %t/x.bc -o %t/x.hex 2>&1 | FileCheck %s --check-prefix=RANGE
// RUN: %mcc51 -c %s -DBAD="(__xdata uint8_t *)0x3f00" -o %t/xe.bc
// RUN: not %mcc51 link %t/xe.bc -o %t/xe.hex 2>&1 | FileCheck %s --check-prefix=RANGE
// RUN: %mcc51 -c %s -DBAD="(__code const uint8_t *)0xce00" -o %t/c.bc
// RUN: not %mcc51 link %t/c.bc -o %t/c.hex 2>&1 | FileCheck %s --check-prefix=RANGE
// RUN: %mcc51 -c %s -DBAD="(__xdata uint8_t *)word" -o %t/v.bc
// RUN: not %mcc51 link %t/v.bc -o %t/v.hex 2>&1 | FileCheck %s --check-prefix=PROOF
// RUN: %mcc51 -c %s -DBAD="(__code const uint8_t *)word" -o %t/cv.bc
// RUN: not %mcc51 link %t/cv.bc -o %t/cv.hex 2>&1 | FileCheck %s --check-prefix=PROOF
// Through a call, a phi, pointer arithmetic, memory and a high object.
// RUN: %mcc51 -c %s -DBAD="pass((__xdata uint8_t *)word)" -o %t/call.bc
// RUN: not %mcc51 link %t/call.bc -o %t/call.hex 2>&1 | FileCheck %s --check-prefix=PROOF
// RUN: %mcc51 -c %s -DBAD="(word ? low : (__xdata uint8_t *)word) + 1" -o %t/phi.bc
// RUN: not %mcc51 link %t/phi.bc -o %t/phi.hex 2>&1 | FileCheck %s --check-prefix=PROOF
// RUN: %mcc51 -c %s -DBAD="(saved = (__xdata uint8_t *)word, saved)" -o %t/mem.bc
// RUN: not %mcc51 link %t/mem.bc -o %t/mem.hex 2>&1 | FileCheck %s --check-prefix=PROOF
// RUN: %mcc51 -c %s -DBAD="&high[word]" -o %t/obj.bc
// RUN: not %mcc51 link %t/obj.bc -o %t/obj.hex 2>&1 | FileCheck %s --check-prefix=PROOF
// RUN: %mcc51 -c %s -DINIT="(__xdata uint8_t *)0xff80" -o %t/init.bc
// RUN: not %mcc51 link %t/init.bc -o %t/init.hex 2>&1 | FileCheck %s --check-prefix=INIT
// RANGE: pointer-range.c:[[#]]:{{[0-9]+}}: error: {{XDATA|CODE}} address 0x{{ff80|3f00|ce00}} is outside the generic pointer map
// PROOF: pointer-range.c:[[#]]:{{[0-9]+}}: error: this {{XDATA|CODE}} pointer may be outside the generic pointer map
// INIT: error: XDATA address 0xff80 is outside the generic pointer map
#include <stdint.h>

volatile uint16_t word;
__xdata uint8_t low[4];
__xdata uint8_t *volatile saved;
volatile __xdata __at(0xff80) uint8_t high[8];
const volatile uint8_t *volatile sink;
#ifdef INIT
const uint8_t *volatile table[2] = {(const uint8_t *)low, (const uint8_t *)INIT};
#endif

__attribute__((noinline)) static __xdata uint8_t *pass(__xdata uint8_t *p) { return p + 1; }

void main(void) {
    sink = (const volatile uint8_t *)((__xdata uint8_t *)0x3eff);
    sink = (const volatile uint8_t *)((__code const uint8_t *)0xbfff);
    sink = (const volatile uint8_t *)((__code const uint8_t *)0xc000);
    sink = (const volatile uint8_t *)((__xdata uint8_t *)0);
    sink = (const volatile uint8_t *)((__xdata uint8_t *)(word & 0x0fff));
    sink = (const volatile uint8_t *)(pass(low));
    sink = (const volatile uint8_t *)((word ? low : low + 2) + 1);
    high[word & 7] = high[1];
    *(volatile __xdata uint8_t *)word = *(volatile __code const uint8_t *)word;
#ifdef BAD
    sink = (const volatile uint8_t *)(BAD);
#endif
#ifdef INIT
    sink = (const volatile uint8_t *)(table[word & 1]);
#endif
    for (;;) {
    }
}
