/* mcc51 runtime: small stdlib subset. */
#include <stdlib.h>

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }

/* The ISO C example generator, as most embedded libcs use. */
static unsigned long next = 1;
int rand(void) {
    next = next * 1103515245UL + 12345;
    return (unsigned int)(next >> 16) & RAND_MAX;
}
void srand(unsigned int seed) { next = seed; }

int atoi(const char *s) { return (int)strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }

unsigned long strtoul(const char *restrict s, char **restrict end, int base) {
    unsigned long v = 0;
    while (*s == ' ' || *s == '\t') ++s;
    if (*s == '+') ++s;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        base = 16;
    } else if (base == 0) {
        base = s[0] == '0' ? 8 : 10;
    }
    for (;; ++s) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d;
    }
    if (end) *end = (char *)s;
    return v;
}

long strtol(const char *restrict s, char **restrict end, int base) {
    while (*s == ' ' || *s == '\t') ++s;
    if (*s == '-') return -(long)strtoul(s + 1, end, base);
    return (long)strtoul(s, end, base);
}
