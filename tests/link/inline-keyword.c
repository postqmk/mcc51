// "inline" makes LLVM's inliner far more generous, also where the copies
// only cost flash. mcc51 lowers that limit: a large function stays one
// function, and with a profile so does a mid-sized one that is not hot. An
// image to profile has the same calls, so that they get counted.
// always_inline is not a hint and still copies.
// RUN: rm -rf %t && mkdir -p %t/plain %t/map %t/cold
// RUN: %mcc51 -c %s -o %t/plain/a.bc
// RUN: cp %t/plain/a.bc %t/map && cp %t/plain/a.bc %t/cold
// RUN: %mcc51 link --no-outline %t/plain/a.bc -o %t/plain/fw.hex
// RUN: FileCheck %s --check-prefixes=ALL,PLAIN < %t/plain/a.asm
// RUN: %mcc51 link --no-outline --profile-map %t/fw.map %t/map/a.bc -o %t/map/fw.hex
// RUN: FileCheck %s --check-prefixes=ALL,PROFILE < %t/map/a.asm
//
// Only the start of a pass has run.
// RUN: awk '$1 == "pass" { print $2, 100 }' %t/fw.map > %t/counts
// RUN: %mcc51 profile -o %t/fw.profile %t/fw.map:%t/counts
// RUN: %mcc51 link --no-outline --profile %t/fw.profile %t/cold/a.bc -o %t/cold/fw.hex
// RUN: FileCheck %s --check-prefixes=ALL,PROFILE < %t/cold/a.asm
// RUN: %mcc51 link --no-outline --no-inline-hot --profile %t/fw.profile %t/plain/a.bc -o %t/plain/fw.hex
// RUN: FileCheck %s --check-prefixes=ALL,PLAIN < %t/plain/a.asm
#include <stdint.h>

volatile uint8_t in, out, port[4];

static inline uint8_t tiny(void) { return in; }

// LLVM's cost of a copy, less the call: about 70.
static inline void middle(uint8_t x) {
    port[0] = x;
    port[1] = in;
    port[2] = x ^ in;
    out = port[3];
    port[1] = x + 7;
    port[0] = in;
    port[2] = port[1] - port[0];
    port[3] = port[2] ^ port[1];
    port[0] = port[3] + port[2];
}

// About 270, between the limit without a profile and LLVM's own. The branch
// matters: LLVM raises the limit by half for a function without one.
static inline void large(uint8_t x) {
    port[0] = x;
    port[1] = in;
    port[2] = x ^ in;
    port[3] = port[0] + port[1];
    port[0] = port[2] ^ port[3];
    port[1] = port[0] - port[3];
    port[2] = port[1] + x;
    port[3] = port[2] ^ port[0];
    port[0] = port[1] + port[2];
    port[1] = port[3] - x;
    port[2] = port[0] ^ in;
    port[3] = port[1] + in;
    port[0] = port[2] + port[3];
    port[1] = port[3] ^ port[2];
    port[2] = port[0] - port[1];
    if (in) port[1] = 0;
    out = port[0] ^ port[1];
    out = port[2] ^ port[3];
}

__attribute__((always_inline)) static inline void forced(uint8_t x) {
    port[3] = x;
    port[2] = in;
    port[1] = x - in;
    out = port[0];
    port[2] = x + 9;
    port[3] = in;
}

// ALL-LABEL: _main:
// ALL-NOT: call{{[ \t]+}}_{{tiny|forced}}
// PLAIN-NOT: call{{[ \t]+}}_middle
// PROFILE: call{{[ \t]+}}_middle
// ALL: call{{[ \t]+}}_large
// PLAIN-NOT: call{{[ \t]+}}_middle
// PROFILE: call{{[ \t]+}}_middle
// ALL: call{{[ \t]+}}_large
// ALL-NOT: call{{[ \t]+}}_{{tiny|forced}}
void main(void) {
    for (;;) {
        in += 3;
        out = tiny();
        middle(1);
        forced(2);
        large(3);
        out = tiny();
        middle(4);
        forced(5);
        large(6);
    }
}
