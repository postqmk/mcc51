// Absolute objects become address-carrying declarations. The same SFR in
// two units merges. Unit-local ones are renamed apart. Interrupts and banks
// become attributes. Asm references keep their targets.
// RUN: %mcc51 -c %s -DUNIT_A -o %t.a.bc
// RUN: %mcc51 -c %s -o %t.b.bc
// RUN: %mcc51 link --stop-after link --emit-ir %t.ll %t.a.bc %t.b.bc
// RUN: FileCheck %s < %t.ll
#include <stdint.h>

// CHECK-DAG: @P1 = external {{.*}}addrspace(24) global i8, align 1, !mcc51.at ![[A90:[0-9]+]]
// CHECK-DAG: ![[A90]] = !{i32 144}
__sfr __at(0x90) P1;
// CHECK-DAG: @regs.abs0 = external {{.*}}addrspace(20) global [2 x i8], align 1, !mcc51.at ![[AFF:[0-9]+]], !mcc51.cname ![[NREGS:[0-9]+]]
// CHECK-DAG: @regs.abs1 = external {{.*}}addrspace(20) global [2 x i8], align 1, !mcc51.at ![[AFF]], !mcc51.cname ![[NREGS]]
// CHECK-DAG: ![[AFF]] = !{i32 65408}
static volatile __xdata __at(0xff80) uint8_t regs[2];

#ifdef UNIT_A
// CHECK-DAG: define {{.*}}void @vector() {{.*}}#[[ISR:[0-9]+]]
void vector(void) __interrupt(0) __using(1) { regs[0] = P1; }
static volatile __data uint8_t flag;
void touch(void) { flag = 1; }
// CHECK-DAG: define {{.*}}void @naked_user() {{.*}}#[[NAKED:[0-9]+]]
void naked_user(void) __naked {
    __asm
        mov _flag, #1
        mov _P1, a
        ret
    __endasm;
}
// CHECK-DAG: @flag = internal addrspace(23) global i8 0{{.*}}!mcc51-asm-ref
// CHECK-DAG: !{!"{{.*}}absolute.c.tmp.a", !{{[0-9]+}}, ![[REFS:[0-9]+]]}
// CHECK-DAG: ![[REFS]] = !{!"flag"}
// CHECK-DAG: attributes #[[ISR]] = {{.*}}"mcc51-interrupt"="0" "mcc51-using"="1"
// CHECK-DAG: attributes #[[NAKED]] = { naked noinline
#else
void naked_user(void);
int main(void) {
    naked_user();
    P1 = regs[1];
    for (;;) {
    }
}
#endif
