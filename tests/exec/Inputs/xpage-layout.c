#include <stdint.h>

volatile __xdata uint8_t small[32] = {24, [23] = 42};

__attribute__((noinline)) uint8_t read_at(uint8_t i) { return small[i]; }
