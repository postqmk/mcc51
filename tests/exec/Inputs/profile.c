// See profile.py.
#include "sim.h"

#define NOINLINE __attribute__((noinline))

volatile uint8_t work[3], count, flag;

#define WORK(n)                                                                \
    work[0] = 7;                                                               \
    work[1] = 8;                                                               \
    work[2] = 9;                                                               \
    count += n

NOINLINE void once(void) { WORK(1); }
#include "profile.h" // changes the code of these, or only where it is
#ifndef FIRST
#define FIRST
#endif
NOINLINE void show(void) {
    sim_hex8(count);
    sim_exit();
}

static inline void step(void) {
    if (flag & 1) {
        WORK(3);
    }
}

NOINLINE void loops(uint8_t n) {
    do {
        step();
    } while (--n);
}

void main(void) {
    once();
    for (;;) {
        FIRST
        busy();
        if (flag & 2) seldom();
        loops(4);
        if (++flag == 4) show();
    }
}
