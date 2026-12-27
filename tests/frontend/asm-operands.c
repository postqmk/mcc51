// Inline assembly has no operands. Clang accepts them, but an output would
// be read from storage that nothing wrote. Assembly outside a function would
// be left out of the program. Both are errors, also in code that never runs.
// RUN: not %mcc51 -c %s -o %t.bc 2>&1 | FileCheck %s --implicit-check-not=error:
// RUN: %mcc51 -c -DACCEPTED %s -o %t.bc 2>&1 | count 0
// RUN: %mcc51 link %t.bc -o %t.hex
// RUN: FileCheck %s --check-prefix=ASM < %t.asm

volatile unsigned char in, out;

#ifndef ACCEPTED

void output(void) {
    unsigned char a;
    // CHECK: asm-operands.c:[[#@LINE+1]]:{{[0-9]+}}: error: inline assembly cannot have operands
    __asm__ volatile("mov r7,_in" : "=r"(a));
    out = a;
}

void input(void) {
    // CHECK: asm-operands.c:[[#@LINE+1]]:{{[0-9]+}}: error: inline assembly cannot have operands
    __asm__ volatile("mov _out,r7" : : "r"(in));
}

void constant(void) {
    // CHECK: asm-operands.c:[[#@LINE+1]]:{{[0-9]+}}: error: inline assembly cannot have operands
    __asm__("mov _out,#%0" : : "i"(5));
}

static void unused(void) {
    // CHECK: asm-operands.c:[[#@LINE+1]]:{{[0-9]+}}: error: inline assembly cannot have operands
    __asm__("inc %0" : "+m"(*(unsigned char *)&out));
}

void label(void) {
    // CHECK: asm-operands.c:[[#@LINE+1]]:{{[0-9]+}}: error: inline assembly cannot have operands
    __asm__ goto("ljmp %l0" : : : : done);
    out = 1;
done:;
}

// CHECK: asm-operands.c:[[#@LINE+1]]:{{[0-9]+}}: error: assembly outside a function is not supported
__asm__("_helper: ret");

#endif

// Clobbers say less than the compiler assumes, so they are accepted.
// ASM-LABEL: _main:
// ASM: nop
// ASM: mov r7,#5
// ASM: inc _out
void main(void) {
    __asm__("nop");
    __asm__ volatile("mov r7,#5" : : : "r7", "memory");
    __asm inc _out __endasm;
    for (;;) {}
}
