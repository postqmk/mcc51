// mcc51 link -mcpu chooses the CPU profile: 8051 by default, sh68f90 for
// the second data pointer. Unknown names are rejected and the build record
// names the profile. Under sh68f90, DPL1, DPH1 and INSCON belong to the
// compiler, so C code may not access them; under 8051 they are ordinary.
// RUN: %mcc51 -c %s -o %t.bc
// RUN: %mcc51 -c -DOWNED %s -o %t-owned.bc
// RUN: %mcc51 link --stop-after ir %t-owned.bc
// RUN: not %mcc51 link -mcpu=sh68f90 --stop-after ir %t-owned.bc 2>&1 | FileCheck %s --implicit-check-not=error:
// RUN: not %mcc51 link -mcpu=8052 %t.bc -o %t.hex 2>&1 | FileCheck %s --check-prefix=UNKNOWN
// RUN: %mcc51 link -mcpu=sh68f90 %t.bc -o %t.hex
// RUN: FileCheck %s --check-prefix=SH68F90 < %t.mcc51.json
// RUN: %mcc51 link -mno-xpage -mcpu=sh68f90 %t.bc -o %t.hex
// RUN: FileCheck %s --check-prefix=NOPAGE < %t.mcc51.json
// RUN: %mcc51 link %t.bc -o %t.hex
// RUN: FileCheck %s --check-prefix=DEFAULT < %t.mcc51.json
// UNKNOWN: mcc51 link: unknown CPU '8052'; known: 8051 sh68f90
// SH68F90: "cpu": "sh68f90"
// SH68F90: "xpage": true
// NOPAGE: "cpu": "sh68f90"
// NOPAGE: "xpage": false
// DEFAULT: "cpu": "8051"
// DEFAULT: "xpage": false
#include <stdint.h>

volatile uint8_t sink;

#ifdef OWNED
__sfr __at(0x84) DPL1;
__sfr __at(0x85) DPH1;
__sfr __at(0x86) INSCON;
__sfr __at(0x87) PCON;

int main(void) {
// CHECK-DAG: cpu-profile.c:[[#@LINE+1]]:{{[0-9]+}}: error: DPL1 belongs to the compiler; C code may not write it
    DPL1 = 1;
// CHECK-DAG: cpu-profile.c:[[#@LINE+1]]:{{[0-9]+}}: error: DPH1 belongs to the compiler; C code may not read it
    sink = DPH1;
// CHECK-DAG: cpu-profile.c:[[#@LINE+1]]:{{[0-9]+}}: error: INSCON belongs to the compiler; C code may not write it
    INSCON = 4;
    PCON = 0; // a neighbour
    return 0;
}
#else
int main(void) {
    sink = 1;
    return 0;
}
#endif
