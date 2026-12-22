// --inline-function inlines a function at every direct call, including a
// static one renamed by the link (name.N). A name the program lacks is
// fine, and reported with -v. A noinline or naked function stays out of
// line with a warning, and --keep-function wins without one.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c %s -o %t/a.bc
// RUN: %mcc51 -c %s -DOTHER -o %t/b.bc
// RUN: %mcc51 link %t/a.bc %t/b.bc -o %t/plain.hex
// RUN: FileCheck %s --check-prefix=PLAIN < %t/a.asm
// PLAIN-DAG: call{{[ \t]+}}_lookup
// PLAIN-DAG: call{{[ \t]+}}_step
// RUN: %mcc51 link -v --inline-function lookup --inline-function step --inline-function absent \
// RUN:   --inline-function pinned --inline-function bare --inline-function kept --keep-function kept \
// RUN:   %t/a.bc %t/b.bc -o %t/fw.hex 2>&1 | FileCheck %s --check-prefix=LOG
// LOG-DAG: warning: --inline-function pinned: 'pinned' is noinline and stays out of line
// LOG-DAG: warning: --inline-function bare: 'bare' is naked and stays out of line
// LOG-DAG: --inline-function absent: not in this program
// LOG-NOT: kept
// RUN: FileCheck %s --check-prefix=ASM < %t/a.asm
// Both statics named step inline (other() itself inlines into main);
// pinned and kept stay calls.
// ASM-NOT: call{{[ \t]+}}_{{lookup|step}}
// ASM: call{{[ \t]+}}_pinned
// ASM-NOT: call{{[ \t]+}}_{{lookup|step}}
// ASM: call{{[ \t]+}}_kept
// ASM-NOT: call{{[ \t]+}}_{{lookup|step}}
#include <stdint.h>

#ifdef OTHER
extern volatile uint8_t port, out;
static uint8_t step(uint8_t x) { return (uint8_t)(x * 3 + port); }
void other(void) {
    out = step(1);
    out = step(2);
}
#else
volatile uint8_t port, out;
void other(void);
static uint8_t step(uint8_t x) { return (uint8_t)(x + port); }
uint8_t lookup(uint8_t i) { return (uint8_t)(port ^ i); }
__attribute__((noinline)) uint8_t pinned(uint8_t i) { return (uint8_t)(port + i); }
void bare(void) __naked {
    __asm
        ret
    __endasm;
}
uint8_t kept(uint8_t i) { return (uint8_t)(port - i); }

void main(void) {
    out = lookup(1);
    out = lookup(2);
    out = step(3);
    out = step(4);
    out = pinned(5);
    out = pinned(6);
    out = kept(7);
    out = kept(8);
    bare();
    other();
}
#endif
