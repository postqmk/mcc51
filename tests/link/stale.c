// A unit whose code all moves into other units writes no module. The link
// removes the files an earlier build wrote in its place, so tools that read
// listings from the object tree never see a stale copy. Other files stay.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c -DMAIN_UNIT %s -o %t/main.bc
// RUN: %mcc51 -c %s -o %t/helper.bc
// RUN: echo stale > %t/helper.asm
// RUN: echo stale > %t/helper.lst
// RUN: echo stale > %t/helper.rel
// RUN: echo stale > %t/helper.rst
// RUN: echo stale > %t/helper.sym
// RUN: echo stale > %t/helper.wide.rst
// RUN: %mcc51 link %t/main.bc %t/helper.bc -o %t/fw.hex
// RUN: test -s %t/main.rst
// RUN: not ls %t/helper.asm %t/helper.lst %t/helper.rel %t/helper.rst %t/helper.sym
// RUN: grep -q stale %t/helper.wide.rst
// RUN: not grep -q '^_helper:' %t/main.asm
#include <stdint.h>

uint8_t helper(uint8_t v);

#ifdef MAIN_UNIT
volatile __xdata uint8_t out;

void main(void) {
    out = helper(out);
    for (;;) {
    }
}
#else
// Its only call inlines, so this unit has nothing left to emit.
uint8_t helper(uint8_t v) { return (uint8_t)(v * 3 + 1); }
#endif
