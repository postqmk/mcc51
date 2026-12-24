// Four functions share a store, a call and a store. leaf notes how deep the
// stack is; FILL bytes of internal RAM leave that much less for it.
#include "sim.h"

#define NOINLINE __attribute__((noinline))

#if FILL
volatile __idata uint8_t fill[FILL];
#endif
uint32_t a0, a1, a2, a3;
volatile uint8_t state, deepest, passes;
volatile uint32_t in = 0x01020304;

NOINLINE void leaf(void) {
    __asm
        mov dptr,#_deepest
        mov a,sp
        movx @dptr,a
    __endasm;
}
// Deep enough that no other calls set the bound.
NOINLINE void inner3(void) { leaf(); ++state; }
NOINLINE void inner2(void) { inner3(); state += 2; }
NOINLINE void inner1(void) { inner2(); state += 3; }
NOINLINE void inner0(void) { inner1(); state += 4; }
NOINLINE void middle(void) { inner0(); ++passes; }

#define SHARED(n, object, k)                                                   \
    NOINLINE void n(uint32_t v) {                                              \
        object = v;                                                            \
        middle();                                                              \
        state = 7;                                                             \
        passes += k;                                                           \
    }
SHARED(f0, a0, 1)
SHARED(f1, a1, 2)
SHARED(f2, a2, 3)
SHARED(f3, a3, 4)

NOINLINE void show(void) {
#if FILL
    fill[FILL - 1] = passes;
#endif
    sim_hex8(deepest);
    sim_putc(' ');
    sim_hex8(passes);
    sim_putc(' ');
    sim_hex32(a0 + a1 + a2 + a3);
    sim_exit();
}

void main(void) {
    f0(in);
    f1(in + 1);
    f2(in + 2);
    f3(in + 3);
    for (;;) show();
}
