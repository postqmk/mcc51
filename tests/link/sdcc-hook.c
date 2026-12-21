// SDCC's startup hook is not part of mcc51's ABI. Defining it draws a
// warning (SDCC 4 spelling; older versions used one underscore), and static storage is still zeroed and initialized before main.
// RUN: %mcc51 -c %s -o %t.bc
// RUN: %mcc51 link --stop-after ir %t.bc 2>&1 | FileCheck %s
// CHECK: sdcc-hook.c:[[#@LINE+1]]: warning: '__sdcc_external_startup' is SDCC's startup hook and is never called
unsigned char __sdcc_external_startup(void) { return 0; }
int main(void) { return 0; }
