// Generated code uses ACC, B, DPTR, PSW and SP itself, so C code may not
// access them through __sfr or __sbit declarations. Reading SP is allowed.
// Other SFRs and bits at neighbouring addresses are fine.
// RUN: %mcc51 -c %s -o %t.bc
// RUN: not %mcc51 link --stop-after ir %t.bc 2>&1 | FileCheck %s --implicit-check-not=error:
#include <stdint.h>

__sfr __at(0x81) SP;
__sfr __at(0x82) DPL;
__sfr __at(0x83) DPH;
__sfr __at(0xd0) PSW;
__sfr __at(0xe0) ACC;
__sfr __at(0xf0) B;
__sfr __at(0xe1) P0CR;
__sbit __at(0xd3) RS0;
__sbit __at(0xe7) ACC7;
__sbit __at(0x82) P0_2;
__sbit __at(0xaf) EA;

volatile uint8_t sink;

int main(void) {
    sink = SP;
// CHECK-DAG: compiler-sfr.c:[[#@LINE+1]]:{{[0-9]+}}: error: SP belongs to the compiler; C code may not write it
    SP = 0x60;
// CHECK-DAG: compiler-sfr.c:[[#@LINE+1]]:{{[0-9]+}}: error: DPL belongs to the compiler; C code may not write it
    DPL = 1;
// CHECK-DAG: compiler-sfr.c:[[#@LINE+1]]:{{[0-9]+}}: error: DPH belongs to the compiler; C code may not read it
    sink = DPH;
// CHECK-DAG: compiler-sfr.c:[[#@LINE+1]]:{{[0-9]+}}: error: PSW belongs to the compiler; C code may not write it
    PSW = 0;
// CHECK-DAG: compiler-sfr.c:[[#@LINE+1]]:{{[0-9]+}}: error: ACC belongs to the compiler; C code may not read it
    sink = ACC;
// CHECK-DAG: compiler-sfr.c:[[#@LINE+1]]:{{[0-9]+}}: error: B belongs to the compiler; C code may not write it
    B = 3;
// CHECK-DAG: compiler-sfr.c:[[#@LINE+1]]:{{[0-9]+}}: error: a PSW bit belongs to the compiler; C code may not write it
    RS0 = 1;
// CHECK-DAG: compiler-sfr.c:[[#@LINE+1]]:{{[0-9]+}}: error: an ACC bit belongs to the compiler; C code may not read it
    sink = ACC7;
    P0CR = 0x10;
    P0_2 = 1;
    EA = 0;
    return 0;
}
