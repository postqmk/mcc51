// Arithmetic helpers that mcc51 calls for division and remainder up to 64
// bits, for 32-bit multiplication and for the full 64-bit products that
// overflow checks need (see Program::lowerLibcalls). Written so that they
// never need themselves: shifts, subtraction and 8x8 products only.
#include <stdint.h>

#define HELPER __attribute__((noinline))

static inline uint8_t udivmod8(uint8_t n, uint8_t d, uint8_t rem) {
    uint8_t q = 0, r = 0;
    for (uint8_t i = 8; i; --i) {
        r = (uint8_t)(r << 1) | (n >> 7);
        n <<= 1;
        q <<= 1;
        if (r >= d) {
            r -= d;
            q |= 1;
        }
    }
    return rem ? r : q;
}

static inline uint16_t udivmod16(uint16_t n, uint16_t d, uint8_t rem) {
    uint16_t q = 0, r = 0;
    for (uint8_t i = 16; i; --i) {
        r = (uint16_t)(r << 1) | (n >> 15);
        n <<= 1;
        q <<= 1;
        if (r >= d) {
            r -= d;
            q |= 1;
        }
    }
    return rem ? r : q;
}

static inline uint32_t udivmod32(uint32_t n, uint32_t d, uint8_t rem) {
    uint32_t q = 0, r = 0;
    for (uint8_t i = 32; i; --i) {
        r = (r << 1) | (n >> 31);
        n <<= 1;
        q <<= 1;
        if (r >= d) {
            r -= d;
            q |= 1;
        }
    }
    return rem ? r : q;
}

// Copied into each operation. Sharing the loop, as mcc51 does for the other
// widths where that saves flash, would take 16 bytes of direct RAM for its
// arguments.
__attribute__((always_inline)) static inline uint64_t udivmod64(uint64_t n, uint64_t d, uint8_t rem) {
    uint64_t q = 0, r = 0;
    for (uint8_t i = 64; i; --i) {
        r = (r << 1) | (n >> 63);
        n <<= 1;
        q <<= 1;
        if (r >= d) {
            r -= d;
            q |= 1;
        }
    }
    return rem ? r : q;
}

HELPER uint16_t __mcc51_udiv16(uint16_t n, uint16_t d) { return udivmod16(n, d, 0); }
HELPER uint16_t __mcc51_urem16(uint16_t n, uint16_t d) { return udivmod16(n, d, 1); }
HELPER uint32_t __mcc51_udiv32(uint32_t n, uint32_t d) { return udivmod32(n, d, 0); }
HELPER uint32_t __mcc51_urem32(uint32_t n, uint32_t d) { return udivmod32(n, d, 1); }
HELPER uint64_t __mcc51_udiv64(uint64_t n, uint64_t d) { return udivmod64(n, d, 0); }
HELPER uint64_t __mcc51_urem64(uint64_t n, uint64_t d) { return udivmod64(n, d, 1); }

// Signed: truncate toward zero; the remainder takes the dividend's sign.
HELPER int8_t __mcc51_sdiv8(int8_t n, int8_t d) {
    uint8_t q = udivmod8(n < 0 ? (uint8_t)-n : (uint8_t)n, d < 0 ? (uint8_t)-d : (uint8_t)d, 0);
    return (int8_t)((n < 0) != (d < 0) ? -q : q);
}
HELPER int8_t __mcc51_srem8(int8_t n, int8_t d) {
    uint8_t r = udivmod8(n < 0 ? (uint8_t)-n : (uint8_t)n, d < 0 ? (uint8_t)-d : (uint8_t)d, 1);
    return (int8_t)(n < 0 ? -r : r);
}
HELPER int16_t __mcc51_sdiv16(int16_t n, int16_t d) {
    uint16_t q = udivmod16(n < 0 ? -(uint16_t)n : (uint16_t)n, d < 0 ? -(uint16_t)d : (uint16_t)d, 0);
    return (int16_t)((n < 0) != (d < 0) ? -q : q);
}
HELPER int16_t __mcc51_srem16(int16_t n, int16_t d) {
    uint16_t r = udivmod16(n < 0 ? -(uint16_t)n : (uint16_t)n, d < 0 ? -(uint16_t)d : (uint16_t)d, 1);
    return (int16_t)(n < 0 ? -r : r);
}
HELPER int32_t __mcc51_sdiv32(int32_t n, int32_t d) {
    uint32_t q = udivmod32(n < 0 ? -(uint32_t)n : (uint32_t)n, d < 0 ? -(uint32_t)d : (uint32_t)d, 0);
    return (int32_t)((n < 0) != (d < 0) ? -q : q);
}
HELPER int32_t __mcc51_srem32(int32_t n, int32_t d) {
    uint32_t r = udivmod32(n < 0 ? -(uint32_t)n : (uint32_t)n, d < 0 ? -(uint32_t)d : (uint32_t)d, 1);
    return (int32_t)(n < 0 ? -r : r);
}
HELPER int64_t __mcc51_sdiv64(int64_t n, int64_t d) {
    uint64_t q = udivmod64(n < 0 ? -(uint64_t)n : (uint64_t)n, d < 0 ? -(uint64_t)d : (uint64_t)d, 0);
    return (int64_t)((n < 0) != (d < 0) ? -q : q);
}
HELPER int64_t __mcc51_srem64(int64_t n, int64_t d) {
    uint64_t r = udivmod64(n < 0 ? -(uint64_t)n : (uint64_t)n, d < 0 ? -(uint64_t)d : (uint64_t)d, 1);
    return (int64_t)(n < 0 ? -r : r);
}

// The full product of x and y: the high half, and the low half through lo.
// Overflow checks of 33 to 65 bits need all 128 bits.
HELPER uint64_t __mcc51_mulfull64(uint64_t x, uint64_t y, uint64_t *lo) {
    union { uint64_t v; uint8_t b[8]; } a = {x}, c = {y};
    union { uint8_t b[16]; uint64_t v[2]; } r = {{0}};
    for (uint8_t i = 0; i < 8; ++i) {
        if (!a.b[i]) continue; // its row adds nothing, and r.b[i + 8] is still 0
        uint8_t carry = 0;
        for (uint8_t j = 0; j < 8; ++j) {
            uint16_t t = (uint16_t)((uint16_t)a.b[i] * c.b[j]) + r.b[i + j] + carry;
            r.b[i + j] = (uint8_t)t;
            carry = t >> 8;
        }
        r.b[i + 8] = carry;
    }
    *lo = r.v[0];
    return r.v[1];
}

// Low 32 bits of a product from the 8x8 partial products that reach them.
HELPER uint32_t __mcc51_mul32(uint32_t x, uint32_t y) {
    uint8_t a0 = x, a1 = x >> 8, a2 = x >> 16, a3 = x >> 24;
    uint8_t b0 = y, b1 = y >> 8, b2 = y >> 16, b3 = y >> 24;
    uint32_t r = (uint16_t)((uint16_t)a0 * b0);
    r += (uint32_t)(uint16_t)((uint16_t)a0 * b1 + 0) << 8;
    r += (uint32_t)(uint16_t)((uint16_t)a1 * b0) << 8;
    r += (uint32_t)(uint16_t)((uint16_t)a0 * b2) << 16;
    r += (uint32_t)(uint16_t)((uint16_t)a1 * b1) << 16;
    r += (uint32_t)(uint16_t)((uint16_t)a2 * b0) << 16;
    r += (uint32_t)(uint8_t)(a0 * b3 + a1 * b2 + a2 * b1 + a3 * b0) << 24;
    return r;
}
