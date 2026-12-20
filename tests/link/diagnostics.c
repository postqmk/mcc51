// Unsupported constructs are reported with source positions.
// RUN: %mcc51 -c %s -o %t.bc
// RUN: not %mcc51 link --stop-after ir %t.bc 2>&1 | FileCheck %s
volatile float f;
volatile int i;
void missing(int);
int main(void) {
// CHECK-DAG: diagnostics.c:[[#@LINE+1]]:{{[0-9]+}}: error: floating-point arithmetic is not supported
    i = f * 3;
// CHECK-DAG: diagnostics.c:[[#@LINE+1]]:{{[0-9]+}}: error: undefined reference to 'missing'
    missing(i);
    return 0;
}
