// Two reads of first can also share the DPTR setup. The other volatile
// loads share just the four bytes read through DPTR, including a tail jump
// from another unit. The ordinary entry must still accept a literal.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-promote-data %s %S/Inputs/call-entry.c | FileCheck %s
// RUN: FileCheck %s --check-prefix=CALL < %t/u0_call-entry.asm
// RUN: FileCheck %s --check-prefix=ENTRY < %t/u1_call-entry.asm
// RUN: %run --link=--no-outline %s %S/Inputs/call-entry.c | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 --link=--no-promote-data %s %S/Inputs/call-entry.c | FileCheck %s
// RUN: %run-sdcc %s %S/Inputs/call-entry.c | FileCheck %s
#include "sim.h"

uint32_t adjust(uint32_t x);
volatile uint32_t first = 0x12345678, second = 0xffffffff, third = 0xabcdefff;

#ifdef __MCC51__
__attribute__((noinline))
#endif
uint32_t tail(void) { return adjust(third); }

// CALL-LABEL: _tail:
// CALL: mov dptr,#_third
// CALL-NEXT: {{[al]jmp}} _adjust$args
// CALL-LABEL: _main:
// CALL: {{[al]call}} _adjust$args[[FIXED:[0-9]+]]
// CALL: {{[al]call}} _adjust$args[[FIXED]]
// CALL: mov dptr,#_second
// CALL-NEXT: {{[al]call}} _adjust$args
// CALL: {{[al]call}} _adjust{{$}}
void main(void) {
    sim_hex32(adjust(first));
    sim_hex32(adjust(first));
    sim_hex32(adjust(second));
    sim_hex32(adjust(0x44332211ul));
    sim_hex32(tail());
    // CHECK: 12345679123456790000000044332212abcdf000
    sim_putc('\n');
    sim_exit();
}

// ENTRY-LABEL: _adjust$args{{[0-9]+}}:
// ENTRY-NEXT: mov dptr,#_first
// ENTRY-NEXT: _adjust$args{{[0-9]+}}:
// ENTRY-NEXT: movx a,@dptr
// ENTRY-NEXT: mov r7,a
// ENTRY: mov r4,a
// ENTRY-NEXT: _adjust:
