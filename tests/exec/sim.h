// uCsim simulator interface for execution tests: characters written to
// XDATA 0x7654 after a 'p' go to stdout; 's' stops the simulation.
#pragma once
#include <stdint.h>

#define SIMIF (*(volatile __xdata uint8_t *)0x7654)

static void sim_putc(char c) {
    SIMIF = 'p';
    SIMIF = c;
}

static void sim_puts(const char *s) {
    while (*s) sim_putc(*s++);
}

static void sim_hex8(uint8_t v) {
    static const char digits[] = "0123456789abcdef";
    sim_putc(digits[v >> 4]);
    sim_putc(digits[v & 15]);
}

static void sim_hex16(uint16_t v) {
    sim_hex8(v >> 8);
    sim_hex8(v);
}

static void sim_hex32(uint32_t v) {
    sim_hex16(v >> 16);
    sim_hex16(v);
}

static void sim_exit(void) {
    SIMIF = 's';
}
