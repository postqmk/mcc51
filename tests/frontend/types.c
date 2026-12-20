// Scalar sizes, signedness and layout of the mcc51 C dialect (docs/ABI.md).
// RUN: %mcc51 -c %s -o %t.bc
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#include <stdbool.h>

_Static_assert(sizeof(char) == 1 && CHAR_MIN == 0 && CHAR_MAX == 255, "plain char is unsigned");
_Static_assert(sizeof(short) == 2 && sizeof(int) == 2, "16-bit int");
_Static_assert(sizeof(long) == 4 && sizeof(long long) == 8, "32-bit long");
_Static_assert(sizeof(float) == 4 && sizeof(double) == 4 && sizeof(long double) == 4, "32-bit floating types");
_Static_assert(sizeof(void *) == 2 && sizeof(void (*)(void)) == 2, "16-bit pointers");
_Static_assert(sizeof(size_t) == 2 && sizeof(ptrdiff_t) == 2 && sizeof(intptr_t) == 2, "16-bit size");
_Static_assert(sizeof(bool) == 1, "bool");
_Static_assert(_Alignof(long) == 1 && _Alignof(long long) == 1 && _Alignof(void *) == 1, "byte alignment");
_Static_assert(sizeof(struct { uint8_t a; uint32_t b; uint8_t c; }) == 6, "no padding");
_Static_assert(offsetof(struct { uint8_t a; uint16_t b; }, b) == 1, "no padding");

enum small { S0, S1 = 255 };
enum wide { W0, W1 = 256 };
enum negative { N0 = -1 };
_Static_assert(sizeof(enum small) == 1 && sizeof(enum wide) == 2, "short enums");
_Static_assert(sizeof(enum negative) == 1, "signed short enum");
_Static_assert((-3 >> 1) == -2, "arithmetic right shift");
_Static_assert(UINT16_MAX + 1 == 0 || sizeof(int) > 2, "int promotion");
_Static_assert((uint8_t)300 == 44, "conversion");

#ifdef __AVR__
#error "AVR macros must not leak into mcc51 units"
#endif
#ifndef __MCC51__
#error "__MCC51__ must be defined"
#endif
#ifdef __SDCC
#error "mcc51 must not claim to be SDCC"
#endif
