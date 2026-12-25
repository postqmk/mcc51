// See hot-calls.py.
#include "sim.h"

#define NOINLINE __attribute__((noinline))

volatile uint8_t v, w, port[4];
volatile uint32_t sum;
volatile uint8_t passes, seen;

// Each of these has several callers, so only a profile gets it inlined.
static uint8_t leaf(uint8_t x) {
    port[0] = x;
    v ^= 0x15;
    port[1] = v;
    w += 3;
    return port[2] + v;
}

static uint8_t helper(uint8_t x) {
    port[3] = x;
    return leaf(x ^ w);
}

// Alike, but one works on four times the bytes.
static void narrow(uint8_t x) {
    v = v + x;
    w = w ^ v;
}

static uint32_t total;
static void wide(uint32_t x) {
    sum = sum + x;
    total = total ^ sum;
}

static void large(void) {
    port[0] = v;
    port[1] = w;
    port[2] = port[0] + port[1];
    port[3] = port[2] ^ port[0];
    v = port[3] + port[1];
    w = port[2] - port[3];
    port[0] = v ^ w;
    port[1] = port[0] + v;
    port[2] = port[1] ^ w;
}

static void shared(void) {
    v += 5;
    w ^= v;
}

__attribute__((cold)) static void rare(void) {
    v += 9;
    w ^= v;
}

void tick(void) __interrupt(1) { shared(); }

NOINLINE void often(void) {
    seen += helper(passes);
    narrow(passes);
    wide(passes);
    large();
    shared();
    rare();
}

NOINLINE void seldom(void) {
    seen ^= helper(7);
    narrow(1);
    wide(1000000);
    large();
    shared();
    rare();
}

NOINLINE void other(void) {
    seen += leaf(3);
    seen += leaf(4);
}

NOINLINE void show(void) {
    sim_hex8(seen);
    sim_hex8(v);
    sim_hex8(w);
    sim_hex32(sum);
    sim_hex32(total);
    sim_exit();
}

void main(void) {
    for (;;) {
        often();
        if (passes == 2) seldom();
        if (passes == 3) other();
        if (++passes == 5) show();
    }
}
