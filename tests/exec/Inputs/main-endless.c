#include "sim.h"

volatile uint8_t passes;

void main(void) {
    for (;;) {
        if (++passes == 5) {
            sim_hex8(passes);
            sim_putc('\n');
            sim_exit();
        }
    }
}
