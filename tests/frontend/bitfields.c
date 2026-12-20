// Byte-level bitfield contracts. Clang packs bitfields LSB first and lets a
// field straddle a byte boundary. This is the mcc51 layout (docs/ABI.md).
// The struct mirrors the shape of PQMK's action_t.
// RUN: %mcc51 -c %s -o %t.bc
// RUN: %opt -passes='default<O2>' %t.bc -S -o - | FileCheck %s
#include <stdint.h>

typedef union {
    uint16_t code;
    struct { uint16_t param : 12; uint8_t id : 4; } kind;
    struct { uint8_t code : 8; uint8_t mods : 4; uint8_t kind : 4; } key;
    struct { uint8_t bits : 4; uint8_t xbit : 1; uint8_t part : 3; uint8_t on : 2; uint8_t op : 2; uint8_t kind : 4; } bitop;
    struct { uint16_t code : 10; uint8_t page : 2; uint8_t kind : 4; } usage;
    struct { uint8_t code : 8; uint8_t val : 5; uint8_t kind : 3; } tap;
} act_t;
_Static_assert(sizeof(act_t) == 2, "two bytes");

// CHECK: @init_kind = {{.*}}{ i8 52, i8 18 }
const act_t init_kind = {.kind = {.param = 0x234, .id = 1}};
// CHECK: @init_usage = {{.*}}{ i8 -1, i8 -25 }
const act_t init_usage = {.usage = {.code = 0x3ff, .page = 1, .kind = 0xe}};
// CHECK: @straddle = {{.*}}{ i8 13, i8 1 }
const struct { unsigned a : 3, b : 6; } straddle = {5, 33};

// CHECK-LABEL: @kind_id
// CHECK: ret i8 1
uint8_t kind_id(void) { act_t a = {.code = 0x1234}; return a.kind.id; }
// CHECK-LABEL: @key_mods
// CHECK: ret i8 2
uint8_t key_mods(void) { act_t a = {.code = 0x1234}; return a.key.mods; }
// CHECK-LABEL: @bitop_fields
// CHECK: ret i16 2748
uint16_t bitop_fields(void) {
    act_t a = {.code = 0x8ABC}; // bits 12, xbit 1, part 5, on 2, op 2, kind 8
    return a.bitop.bits + a.bitop.xbit * 16 + a.bitop.part * 32 + a.bitop.on * 256 + a.bitop.op * 512 + a.bitop.kind * 128;
}
// CHECK-LABEL: @usage_code
// CHECK: ret i16 700
uint16_t usage_code(void) { act_t a = {.code = 0xE000 | 0x400 | 700}; return a.usage.code; }
// CHECK-LABEL: @tap_val
// CHECK: ret i8 21
uint8_t tap_val(void) { act_t a = {.code = 0xB500}; return a.tap.val; }
