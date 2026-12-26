#include <stdint.h>

volatile __xdata uint8_t third = 0x33;

__attribute__((noinline)) void step(void) { ++third; }
