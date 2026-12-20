// SDCC extensions lower to address spaces, annotations and asm statements.
// RUN: %mcc51 -c %s -o %t.bc
// RUN: %dis %t.bc -o - | FileCheck %s
#include <stdint.h>

// CHECK-DAG: @P1 = addrspace(24) global i8 0
__sfr __at(0x90) P1;
// CHECK-DAG: @TMR = addrspace(24) global i16 0
__sfr16 __at(0xcc) TMR;
// CHECK-DAG: @LED = addrspace(25) global i8 0
__sbit __at(0x97) LED;
// CHECK-DAG: @pwm = internal addrspace(20) global [4 x i8] zeroinitializer
static volatile __xdata __at(0xff80) uint8_t pwm[4];
// CHECK-DAG: @fast = internal addrspace(23) global i8 0
static volatile __data uint8_t fast;
// CHECK-DAG: @table = {{.*}}addrspace(21) constant [3 x i8] c"\01\02\03"
const __code uint8_t table[3] = {1, 2, 3};
// CHECK-DAG: @buffer = addrspace(20) global [8 x i8] zeroinitializer
__xdata uint8_t buffer[8];
// CHECK-DAG: @scratch = addrspace(22) global i8 0
__idata uint8_t scratch;
// CHECK-DAG: c"mcc51.at\00"
// CHECK-DAG: c"mcc51.interrupt\00"
// CHECK-DAG: c"mcc51.using\00"
// CHECK-DAG: c"mcc51.critical\00"
// CHECK-DAG: { i16 -1 }
#define PWM_BASE 0xff00
static volatile __xdata __at(PWM_BASE + 0xff) uint8_t last;

void isr(void) __interrupt(5) __using(2);
void isr(void) __interrupt(5) __using(2) { fast = P1 ^ last; }

void whole(void) __critical { fast = 1; }

// CHECK-LABEL: define {{.*}}@guarded
// CHECK: call {{.*}}@__mcc51_critical_enter()
// CHECK: store volatile i8 0, ptr addrspace(24) @P1
// CHECK: call {{.*}}asm sideeffect "  nop\0A  nop\0A"
// CHECK: call {{.*}}@__mcc51_critical_exit(
void guarded(uint8_t v) {
    __critical {
        P1 = 0;
        __asm
          nop
          nop
        __endasm;
        if (v) return;
        LED = 1;
    }
    pwm[0] = table[v];
}

// CHECK: define {{.*}}@naked_fn(i8 {{.*}}) addrspace(1) #[[NAKED:[0-9]+]]
// CHECK: asm sideeffect "    mov a, dpl\0A    mov _fast, a\0A    ret\0A"
void naked_fn(uint8_t x) __naked {
    __asm
    mov a, dpl
    mov _fast, a
    ret
    __endasm;
}
// CHECK: attributes #[[NAKED]] = { naked
