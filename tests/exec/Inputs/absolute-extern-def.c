#include <stdint.h>

__data __at(0x30) uint8_t flags;
__data __at(0x31) uint16_t limit;
volatile __xdata __at(0x200) uint8_t regs[2];

void define_values(void) {
    flags = 1;
    limit = 0x0134;
}
