// A shared fragment costs a call and a return each time it runs. The same
// four-byte store is shared where it runs rarely, and stays in place in
// the event loop and in a tight loop. A jump at the end of a function
// takes a third of the time, so there the event loop may share a longer
// run of code. A guard inside a counted loop is a search, so what it finds
// counts as rare. A loop does not, however many conditions lead to it.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-promote-data %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_outline-hot.asm
// RUN: %run --link=--outline-all %s | FileCheck %s
// RUN: %run --link=--no-outline %s | FileCheck %s
// RUN: %run %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 --link=--no-promote-data %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

uint32_t cold0, cold1, cold2, cold3, found, every, loop[4];
volatile uint32_t in = 0x01020304;
volatile uint8_t keys[24], stage[9], work[3];
uint8_t passes, stores;

// Called once, before the event loop.
// ASM-LABEL: _setup0:
// ASM: [[STORE:__mcc51_of[0-9]+]]:
// ASM-LABEL: _setup1:
// ASM: {{call|jmp}} [[STORE]]
// ASM-LABEL: _setup2:
// ASM: {{call|jmp}} [[STORE]]
// ASM-LABEL: _setup3:
// ASM: {{call|jmp}} [[STORE]]
NOINLINE void setup0(uint32_t v) { cold0 = v; }
NOINLINE void setup1(uint32_t v) { cold1 = v; }
NOINLINE void setup2(uint32_t v) { cold2 = v; }
NOINLINE void setup3(uint32_t v) { cold3 = v; }

// Runs for a key that changed, behind two guards.
// ASM-LABEL: _on_key:
// ASM: {{call|jmp}} [[STORE]]
NOINLINE void on_key(uint32_t v) { found = v; }

// Runs on every pass.
// ASM-LABEL: _each_pass:
// ASM-NOT: __mcc51_of
// ASM: ret
NOINLINE void each_pass(uint32_t v) {
    every = v;
    ++stores;
}

#define WORK()                                                                 \
    work[0] = 7;                                                               \
    work[1] = 8;                                                               \
    work[2] = 9

// ASM-LABEL: _prepare0:
// ASM: [[WORK:__mcc51_of[0-9]+]]:
// ASM-LABEL: _prepare1:
// ASM: jmp [[WORK]]
NOINLINE void prepare0(void) { stage[8] = 1; WORK(); }
NOINLINE void prepare1(void) { stage[8] = 2; WORK(); }

// On every pass, with more code after it.
// ASM-LABEL: _mid_pass:
// ASM-NOT: __mcc51_of
// ASM: ret
NOINLINE void mid_pass(void) {
    WORK();
    ++passes;
}

// On every pass, with nothing after it.
// ASM-LABEL: _end_pass:
// ASM: jmp [[WORK]]
NOINLINE void end_pass(void) {
    ++passes;
    WORK();
}

// Eight conditions, each with its own way out, before a loop that runs on
// every pass.
// ASM-LABEL: _columns:
// ASM-NOT: __mcc51_of
// ASM: _columns$
// ASM-NOT: __mcc51_of
// ASM-LABEL: _tight:
#define STAGE(i)                                                               \
    if (stage[i]) {                                                            \
        stage[i + 1] = i;                                                      \
        return;                                                                \
    }
NOINLINE void columns(void) {
    STAGE(0) STAGE(1) STAGE(2) STAGE(3) STAGE(4) STAGE(5) STAGE(6) STAGE(7)
    for (uint8_t i = 0; i < 17; ++i) {
        stage[8] = i;
        WORK();
    }
}

// Runs four times on every pass.
// ASM-NOT: __mcc51_of
// ASM: ret
NOINLINE void tight(uint32_t v) {
    for (uint8_t i = 0; i < 4; ++i) loop[i] = v;
}

NOINLINE void scan(void) {
    for (uint8_t i = 0; i < 24; ++i)
        if (keys[i])
            if (keys[i] != 2) on_key(in + i);
}

NOINLINE void report(void) {
    // CHECK: 01020304 01020305 01020306 01020307 01020309 01020304 01020306 03 101809
    sim_hex32(cold0);
    sim_putc(' ');
    sim_hex32(cold1);
    sim_putc(' ');
    sim_hex32(cold2);
    sim_putc(' ');
    sim_hex32(cold3);
    sim_putc(' ');
    sim_hex32(found);
    sim_putc(' ');
    sim_hex32(every);
    sim_putc(' ');
    sim_hex32(loop[3]);
    sim_putc(' ');
    sim_hex8(stores);
    sim_putc(' ');
    sim_hex8(stage[8]);
    sim_hex8(work[0] + work[1] + work[2]);
    sim_hex8(work[2]);
    sim_exit();
}

void main(void) {
    prepare0();
    prepare1();
    setup0(in);
    setup1(in + 1);
    setup2(in + 2);
    setup3(in + 3);
    keys[5] = 1;
    keys[7] = 2;
    for (;;) {
        each_pass(in);
        tight(in + 2);
        scan();
        columns();
        mid_pass();
        end_pass();
        if (passes == 6) report();
    }
}
