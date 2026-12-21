// Runtime modules are linked once, on demand, and yield to program definitions.
// RUN: %mcc51 -c %s -o %t.bc
// RUN: %mcc51 link --stop-after link --emit-ir %t.ll %t.bc
// RUN: FileCheck %s < %t.ll
// RUN: %mcc51 -c %s -DOWN_MEMSET -o %t.own.bc
// RUN: %mcc51 link --stop-after link --emit-ir %t.own.ll %t.own.bc
// RUN: FileCheck --check-prefix=OWN %s < %t.own.ll
// RUN: mkdir -p %t.empty
// RUN: %mcc51 -c %s -DMULTIPLY -o %t.mul.bc
// RUN: not %mcc51 link --runtime-dir %t.empty %t.mul.bc -o %t.hex 2>&1 | FileCheck --check-prefix=MISSING %s
// MISSING: error: runtime helper '__mcc51_mul32' is missing from {{.*}}.empty
#ifdef MULTIPLY
volatile unsigned long a, b;
int main(void) { a = a * b; return 0; }
#else
#include <stdlib.h>
#include <string.h>

volatile int sink;
char buf[16];
#ifdef OWN_MEMSET
// OWN: define {{.*}}@memset({{.*}} !mcc51.unit ![[U:[0-9]+]]
// OWN-NOT: mcc51rt/string
void *memset(void *d, int c, size_t n) { sink = c; return d; }
#endif
int main(void) {
    memset(buf, sink, sink);
    srand(sink);
    sink = rand();
    return 0;
}
#endif
// CHECK: @next = internal {{.*}}global i32 1
// CHECK-NOT: @next.
// CHECK: !{!"{{.*}}mcc51rt/stdlib"}
