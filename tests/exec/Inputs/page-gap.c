#include <stdint.h>

volatile __xdata uint8_t second = 0x22;

__attribute__((noinline)) void gap(void) {
    __asm
        ljmp 00001$
        .ds 2200
    00001$:
    __endasm;
    ++second;
}
