// A pointer that can only refer to a few constant tables of functions. A
// field that holds one function in all of them, or null, becomes a direct
// call, two functions a test of the pointer, and a field that is always null
// disappears. Nothing reads the tables any more, so they do too.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM --implicit-check-not=__mcc51_icall < %t/u0_known-pointers.asm
// RUN: %run %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

typedef const __code struct {
    void (*send)(uint8_t);
    void (*mouse)(uint8_t);
    uint8_t profiles;
    uint8_t (*profile)(void);
    void (*unpair)(void);
    uint8_t (*leds)(void);
} driver_t;

volatile uint8_t out;

static NOINLINE void usb_send(uint8_t x) { out = x; sim_putc('u'); }
static NOINLINE void radio_send(uint8_t x) { out = (uint8_t)(x + 1); sim_putc('r'); }
static NOINLINE void usb_mouse(uint8_t x) { out = x; sim_putc('m'); }
static NOINLINE uint8_t radio_profile(void) { return (uint8_t)(out + 2); }
static NOINLINE uint8_t usb_leds(void) { return 1; }
static NOINLINE uint8_t radio_leds(void) { return (uint8_t)(out & 1); }

static driver_t usb = {usb_send, usb_mouse, 0, 0, 0, usb_leds};
static driver_t bluetooth = {radio_send, 0, 3, radio_profile, 0, radio_leds};
static driver_t dongle = {radio_send, 0, 0, 0, 0, radio_leds};

// ASM-NOT: {{^}}_{{usb|bluetooth|dongle}}:
typedef struct {
    uint8_t host;
    driver_t *driver;
} entry_t;

static entry_t entries[4] = {{1, &usb}};
static uint8_t count = 1;
static driver_t *fallback = &usb;

static NOINLINE void add(uint8_t host, driver_t *driver) {
    if (!driver || count >= 4) return;
    entries[count].host = host;
    entries[count].driver = driver;
    ++count;
}

static NOINLINE driver_t *find(uint8_t host) {
    uint8_t i;
    for (i = 0; i < count; ++i)
        if (entries[i].host == host) return entries[i].driver ? entries[i].driver : fallback;
    return 0;
}

// ASM-LABEL: _talk:
// ASM-DAG: _usb_send
// ASM-DAG: _radio_send
// ASM-DAG: _usb_mouse
// ASM-DAG: _radio_profile
static NOINLINE void talk(uint8_t host) {
    driver_t *d = find(host);
    if (!d) {
        sim_putc('-');
        return;
    }
    d->send(host);
    if (d->mouse) d->mouse(host);
    if (d->profiles && d->profile) sim_hex8((uint8_t)(d->profile() % d->profiles));
    if (d->unpair) d->unpair();
    sim_hex8(d->leds());
    if (d == fallback) sim_putc('=');
}

void main(void) {
    uint8_t i;
    add(3, &bluetooth);
    add(7, 0);
    add(4, &dongle);
    // CHECK: -um01=-r0000r01-
    for (i = 0; i < 6; ++i) talk(i);
    fallback = &dongle;
    // CHECK-NEXT: um01r0000r01=
    sim_putc('\n');
    talk(1);
    talk(3);
    talk(4);
    sim_putc('\n');
    sim_exit();
}
