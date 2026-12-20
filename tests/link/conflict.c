// The same external SFR name at two addresses is an error.
// RUN: %mcc51 -c %s -DADDR=0x90 -o %t.a.bc
// RUN: %mcc51 -c %s -DADDR=0x91 -o %t.b.bc
// RUN: not %mcc51 link --stop-after ir %t.a.bc %t.b.bc 2>&1 | FileCheck %s
// CHECK: error: conflicting __at placement
__sfr __at(ADDR) PX;
