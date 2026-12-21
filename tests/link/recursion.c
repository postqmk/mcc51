// Static frames cannot hold two activations of a function. A cycle through
// a function pointer counts: an indirect call may reach every function of
// its type whose address is taken.
// RUN: %mcc51 -c -DDIRECT %s -o %t.d.bc
// RUN: not %mcc51 link %t.d.bc -o %t.hex 2>&1 | FileCheck --check-prefix=DIRECT %s
// RUN: %mcc51 -c -DSELF %s -o %t.s.bc
// RUN: not %mcc51 link %t.s.bc -o %t.hex 2>&1 | FileCheck --check-prefix=SELF %s
// RUN: %mcc51 -c -DMUTUAL %s -o %t.m.bc
// RUN: not %mcc51 link %t.m.bc -o %t.hex 2>&1 | FileCheck --check-prefix=MUTUAL %s
// RUN: %mcc51 -c -DASSEMBLY %s -o %t.a.bc
// RUN: not %mcc51 link %t.a.bc -o %t.hex 2>&1 | FileCheck --check-prefix=ASSEMBLY %s
// RUN: %mcc51 -c -DCHAIN %s -o %t.c.bc
// RUN: not %mcc51 link %t.c.bc -o %t.hex 2>&1 | FileCheck --check-prefix=CHAIN %s
// RUN: %mcc51 -c -DTYPES %s -o %t.t.bc
// RUN: %mcc51 link %t.t.bc -o %t.hex
#include <stdint.h>

typedef uint8_t (*fn_t)(uint8_t);
volatile uint8_t three = 3, out;

#if defined DIRECT
// DIRECT: recursion.c:[[#@LINE+3]]: error: recursive function 'down' needs a reentrant frame, which is not supported yet (down -> down)
// DIRECT-NOT: through a pointer
// DIRECT-NOT: error:
uint8_t down(uint8_t n) { return n ? (uint8_t)(down(n - 1) * three + n) : 1; }
#define CALL down(3)
#elif defined SELF
// SELF: recursion.c:[[#@LINE+4]]: error: recursive function 'down' {{.*}}(down -> down)
// SELF-SAME: through a pointer
static uint8_t down(uint8_t n);
volatile fn_t fp = down;
static uint8_t down(uint8_t n) { uint8_t l = n * three; return n ? (uint8_t)(fp(n - 1) + l) : 1; }
#define CALL down(3)
#elif defined MUTUAL
// MUTUAL: error: recursive function '{{even|odd}}'
static uint8_t even(uint8_t n), odd(uint8_t n);
volatile fn_t to_even = even, to_odd = odd;
static uint8_t even(uint8_t n) { uint8_t l = n * three; return n ? (uint8_t)(to_odd(n - 1) + l) : 1; }
static uint8_t odd(uint8_t n) { uint8_t l = n + three; return n ? (uint8_t)(to_even(n - 1) + l) : 1; }
#define CALL to_even(3)
#elif defined ASSEMBLY
// ASSEMBLY: error: recursive function '{{first|second}}' {{.*}}(
void second(void);
__attribute__((noinline)) void first(void) { out = three; __asm__("lcall _second"); }
__attribute__((noinline)) void second(void) { out = three; first(); }
#define CALL (first(), 0)
#elif defined CHAIN
// Not recursive at run time, but nothing here proves it.
// CHAIN: error: recursive function 'outer' {{.*}}through a pointer
static uint8_t leaf(uint8_t n) { return n + three; }
static volatile fn_t inner = leaf;
static uint8_t outer(uint8_t n) { uint8_t l = n * three; return inner(n) + l; }
volatile fn_t start = outer;
#define CALL start(3)
#elif defined TYPES
// Different types cannot reach each other.
static uint8_t leaf(uint16_t n) { return (uint8_t)n + three; }
static uint8_t (*volatile inner)(uint16_t) = leaf;
static uint8_t outer(uint8_t n) { uint8_t l = n * three; return inner(n) + l; }
volatile fn_t start = outer;
#define CALL start(3)
#endif

void main(void) { out = CALL; }
