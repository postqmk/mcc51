#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

uint32_t third, fourth;

NOINLINE void set_third(uint32_t v) { third = v; }
NOINLINE void set_fourth(uint32_t v) { fourth = v; }
