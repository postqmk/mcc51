// Toggles P1.0 from the timer 0 interrupt; the main loop counts the toggles
// on P2. Build with make, or by hand:
//   mcc51 -c blink.c -o blink.bc
//   mcc51 link blink.bc -o blink.hex
#include <stdbool.h>
#include <stdint.h>

__sfr __at(0x89) TMOD;
__sfr __at(0x8a) TL0;
__sfr __at(0x8c) TH0;
__sfr __at(0xa0) P2;
__sbit __at(0x8c) TR0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;
__sbit __at(0x90) LED;

static volatile uint8_t ticks;

void timer0_isr(void) __interrupt(1) {
    if (++ticks == 50) {
        ticks = 0;
        LED = !LED;
    }
}

void main(void) {
    TMOD = 0x02; // timer 0, mode 2: 8-bit auto-reload
    TH0 = TL0 = 0;
    ET0 = 1;
    EA = 1;
    TR0 = 1;
    uint8_t toggles = 0;
    bool last = LED;
    for (;;) {
        if (LED != last) {
            last = LED;
            P2 = ++toggles;
        }
    }
}
