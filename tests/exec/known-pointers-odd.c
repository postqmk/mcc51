// Tables of functions that must stay, because the program looks at them in
// other ways than reading single fields, or because a pointer to them takes
// a route the compiler does not follow. Each one is still called correctly.
// RUN: %run %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
#include "sim.h"

#define NOINLINE __attribute__((noinline))

typedef struct {
    uint8_t (*get)(uint8_t);
    uint8_t size;
    uint8_t (*next)(uint8_t);
} ops_t;

static NOINLINE uint8_t one(uint8_t x) { return (uint8_t)(x + 1); }
static NOINLINE uint8_t two(uint8_t x) { return (uint8_t)(x + 2); }
static NOINLINE uint8_t four(uint8_t x) { return (uint8_t)(x + 4); }

volatile uint8_t zero;

// The whole table is copied, and a function reads the copy.
static const ops_t whole_a = {one, 5, two}, whole_b = {one, 6, 0};
static const ops_t *whole;
static NOINLINE uint8_t sum(const uint8_t *p, uint8_t n) {
    uint8_t s = 0;
    while (n--) s |= *p++;
    return s;
}
static NOINLINE uint8_t copied(void) {
    ops_t m = *whole;
    return (uint8_t)(whole->get(m.size) + (sum((const uint8_t *)&m, sizeof m) != 0) + (m.next ? m.next(0) : 0));
}

// Addresses inside different tables differ, like those of the tables.
static const ops_t in1 = {one, 1, 0}, in2 = {one, 2, 0}, in3 = {one, 1, 0}, in4 = {one, 2, 0};
static const ops_t *volatile keep_order;
static const ops_t *inner;
static NOINLINE uint8_t inside(const ops_t *o) {
    const uint8_t *p = (const uint8_t *)&inner->next, *q = (const uint8_t *)o;
    return (uint8_t)(inner->get(0) + (p == q ? 0x80 : 0) + ((const uint8_t *)&inner->size == q ? 0x40 : 0) + inner->size);
}

// A pointer that arrives a byte at a time, through an integer, or through a
// pointer to the pointer that was an integer.
static const ops_t from1 = {one, 0, 0}, from2 = {two, 0, 0}, from3 = {four, 0, 0};
static const ops_t *bytes = &from1, *number = &from1, *behind = &from1;
static NOINLINE void send(void) {
    const ops_t *src = &from2;
    volatile uint16_t n = (uint16_t)&from3, at = (uint16_t)&behind;
    uint8_t i;
    for (i = 0; i < sizeof src; ++i) ((uint8_t *)&bytes)[i] = ((const uint8_t *)&src)[i];
    number = (const ops_t *)n;
    *(const ops_t **)at = &from2;
}

// A table in RAM can change.
static ops_t changing = {one, 0, 0};
static const ops_t *ram = &changing;

// Assembly changes a pointer it names.
static const ops_t asm1 = {one, 0, 0}, asm2 = {two, 0, 0};
const ops_t *swapped = &asm1, *spare = &asm2;
static NOINLINE void swap(void) {
    __asm
        mov  dptr, #_spare
        movx a, @dptr
        mov  r7, a
        inc  dptr
        movx a, @dptr
        mov  r6, a
        mov  dptr, #_swapped
        mov  a, r7
        movx @dptr, a
        inc  dptr
        mov  a, r6
        movx @dptr, a
    __endasm;
}

// An index that wraps around 16 bits reaches the middle of an element.
typedef struct {
    uint8_t tag;
    const ops_t *ops;
} slot_t;
static slot_t slots[3];
static NOINLINE void fill(uint8_t i, const ops_t *o) { slots[i].tag = 0xff; slots[i].ops = o; }

void main(void) {
    whole = &whole_a;
    // CHECK: 0906
    sim_hex8(copied());
    whole = &whole_b;
    sim_hex8((uint8_t)(copied() - 2));
    sim_putc('\n');

    inner = zero ? &in2 : &in1;
    // CHECK-NEXT: 0202020203
    sim_hex8(inside(&in1));
    sim_hex8(inside(&in2));
    sim_hex8(inside(&in3));
    sim_hex8(inside(&in4));
    inner = zero ? &in4 : &in2;
    sim_hex8(inside(&in4));
    sim_putc('\n');

    // CHECK-NEXT: 010101020402
    sim_hex8(bytes->get(0));
    sim_hex8(number->get(0));
    sim_hex8(behind->get(0));
    send();
    sim_hex8(bytes->get(0));
    sim_hex8(number->get(0));
    sim_hex8(behind->get(0));
    sim_putc('\n');

    // CHECK-NEXT: 010401020102
    sim_hex8(ram->get(0));
    changing.get = four;
    sim_hex8(ram->get(0));
    sim_hex8(swapped->get(0));
    swap();
    sim_hex8(swapped->get(0));
    fill(zero, &asm1);
    fill((uint8_t)(zero + 1), &asm2);
    sim_hex8(slots[zero].ops->get(0));
    sim_hex8(slots[zero + 1].ops->get(0));
    sim_putc('\n');
    sim_exit();
}
