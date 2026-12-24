#include <stdint.h>
#ifdef __MCC51__
__attribute__((noinline))
#endif
uint32_t adjust(uint32_t x) { return x + 1; }
