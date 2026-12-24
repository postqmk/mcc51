// A constant shift count of the type's width or more is undefined. It is an
// error, because the optimizer would delete the code that uses the result.
// RUN: not %mcc51 -c %s -o %t.bc 2>&1 | FileCheck %s --implicit-check-not=error:
// RUN: %mcc51 -c -Wno-error=shift-count-overflow %s -o %t.bc 2>&1 | FileCheck %s --check-prefix=WARN --implicit-check-not=error:

typedef unsigned int u16;
typedef unsigned long u32;

u16 left(u16 x) { return x << 16; }
// CHECK: shift-count.c:[[#@LINE-1]]:{{[0-9]+}}: error: shift count >= width of type
// WARN: shift-count.c:[[#@LINE-2]]:{{[0-9]+}}: warning: shift count >= width of type

u32 late_cast(u16 x) { return (u32)(x << 16); }
// CHECK: shift-count.c:[[#@LINE-1]]:{{[0-9]+}}: error: shift count >= width of type

u32 assigned(u32 x) { x >>= 32; return x; }
// CHECK: shift-count.c:[[#@LINE-1]]:{{[0-9]+}}: error: shift count >= width of type

// A guard as a macro may write it, with every operand constant.
u16 guard(void) { return (1UL << 7) & ((0 << 3) | (0 << 16)) ? 1 : 2; }
// CHECK: shift-count.c:[[#@LINE-1]]:{{[0-9]+}}: error: shift count >= width of type

// Defined shifts, counts only known at run time, and branches that this
// target never takes are accepted.
u16 last_bit(u16 x) { return x << 15; }
u32 early_cast(u16 x) { return (u32)x << 16; }
u16 variable(u16 x, unsigned char n) { return x << n; }
u32 portable(u32 x) { return sizeof(int) > 2 ? (int)x << 16 : x << 16; }
