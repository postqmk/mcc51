#include <stdint.h>

void xcopy(__xdata uint8_t *dst, const __xdata uint8_t *src, uint16_t n) {
    while (n--) *dst++ = *src++;
}

uint16_t xsum(const __xdata uint8_t *p, uint16_t n) {
    uint16_t s = 0;
    for (uint16_t i = 0; i < n; ++i) s = (uint16_t)(s * 31u + p[i]);
    return s;
}
