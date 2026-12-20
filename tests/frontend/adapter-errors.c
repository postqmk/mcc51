// RUN: not %mcc51 -E %s -o /dev/null 2>&1 | FileCheck %s
// CHECK: error: preprocessed line {{[0-9]+}}: __critical must precede a compound statement
void f(int x) {
    __critical x++;
}
