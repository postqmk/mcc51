// Cases that end in the same code share one copy of it: the other cases
// jump there. The values each case computes before the tail survive.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_shared-tails.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// ASM-LABEL: _dispatch:
// ASM-COUNT-1: movx{{[ \t]+}}@dptr,a
// ASM-NOT: movx{{[ \t]+}}@dptr,a
// ASM: {{^}}_sim_putc:
#include "sim.h"

__data uint8_t log_len;
uint8_t log_buf[16];

__attribute__((noinline)) static void respond(uint8_t kind, uint8_t len) {
    log_buf[log_len++] = kind;
    log_buf[log_len++] = len;
}

__attribute__((noinline)) static void dispatch(uint8_t request, uint8_t arg) {
    switch (request) {
    case 1:
        log_buf[log_len++] = arg;
        respond(0x51, 2);
        break;
    case 2:
        log_buf[log_len++] = arg + 1;
        respond(0x51, 2);
        break;
    case 3:
        log_buf[log_len++] = (uint8_t)(arg << 1);
        respond(0x51, 2);
        break;
    case 7:
        respond(0x77, 1);
        break;
    default:
        break;
    }
}

void main(void) {
    dispatch(1, 0x10);
    dispatch(2, 0x20);
    dispatch(9, 0x90);
    dispatch(3, 0x30);
    dispatch(7, 0x70);
    for (uint8_t i = 0; i < log_len; ++i) sim_hex8(log_buf[i]);
    sim_putc('\n');
    // CHECK: 1051022151026051027701
    sim_exit();
}
