// LLVM's inliner counts an operation once, whatever its width. Here each
// byte takes instructions of its own and a wide multiplication many, so a
// function that looks tiny is copied only if its operations are narrow.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c %s -o %t/a.bc
// RUN: %mcc51 link --no-outline --profile-map %t/fw.map %t/a.bc -o %t/fw.hex
// RUN: FileCheck %s < %t/a.asm
#include <stdint.h>

volatile uint8_t in, out;
uint16_t seed;
uint32_t since;
extern volatile uint32_t now;
volatile uint32_t now;

static inline uint8_t narrow(uint8_t x) { return x + in; }

static inline uint8_t product(void) {
    seed = seed * 2053 + 13849;
    return seed >> 8;
}

static uint32_t elapsed(void) { return now - since; }

// CHECK-LABEL: _main:
// CHECK-NOT: call{{[ \t]+}}_narrow
// CHECK-DAG: call{{[ \t]+}}_product
// CHECK-DAG: call{{[ \t]+}}_product
// CHECK-DAG: call{{[ \t]+}}_elapsed
// CHECK-DAG: call{{[ \t]+}}_elapsed
// CHECK-NOT: call{{[ \t]+}}_narrow
void main(void) {
    for (;;) {
        out = narrow(1);
        out = product();
        if (elapsed() > 1000) out = 1;
        out = narrow(in);
        out = product();
        if (elapsed() > 70000) since = now;
    }
}
