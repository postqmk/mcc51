// Diagnostics after rewritten blocks keep their source lines.
// RUN: not %mcc51 -c %s -o %t.bc 2>&1 | FileCheck %s
void f(int x) {
    __critical
    {
        x++;
    }
    __asm
        nop

        nop
    __endasm;
    _Static_assert(0, "line 13");
// CHECK: adapter-lines.c:[[#@LINE-1]]:{{[0-9]+}}: error: static assertion failed: line 13
}
