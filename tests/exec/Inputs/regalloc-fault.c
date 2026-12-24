// R0 steps through the bytes of word and the second one is kept, while seven
// more values take R7 to R1. Only R0 is left for it: a register in use.
#include "sim.h"

__idata volatile uint32_t word = 0x89abcdef;
volatile uint8_t in[7] = {1, 2, 4, 8, 16, 32, 64}, out[7];

void main(void) {
    uint8_t a = in[0], b = in[1], c = in[2], d = in[3], e = in[4], f = in[5], g = in[6];
    uint8_t second = (uint8_t)(word >> 8);
    out[0] = a;
    out[1] = b;
    out[2] = c;
    out[3] = d;
    out[4] = e;
    out[5] = f;
    out[6] = g;
    sim_hex8(second);
    sim_exit();
}
