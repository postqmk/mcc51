/* mcc51 MCS-51 language extensions, included before every unit.
 * Address spaces and annotations are decoded by mcc51 after Clang.
 * See docs/ABI.md. Keep these numbers in sync with src/Target.h. */
#ifndef MCC51_DIALECT_H
#define MCC51_DIALECT_H

#define __MCC51__ 1

/* Clang's AVR spaces 1-6 are __flash and require const. Use 20 and up. */
#define __mcc51_as(n) __attribute__((address_space(n)))
#define __xdata __mcc51_as(20)
#define __code __mcc51_as(21)
#define __idata __mcc51_as(22)
#define __data __mcc51_as(23)
#define __near __data
#define __pdata __mcc51_as(26) /* diagnosed by mcc51 */

#define __sfr volatile unsigned char __mcc51_as(24)
#define __sfr16 volatile unsigned int __mcc51_as(24)
#define __sfr32 volatile unsigned long __mcc51_as(24)
#define __sbit volatile _Bool __mcc51_as(25)
#define __bit _Bool __mcc51_as(25)

#define __at(addr) __attribute__((annotate("mcc51.at", (addr))))
#define __interrupt(n) __attribute__((annotate("mcc51.interrupt", (n))))
#define __using(n) __attribute__((annotate("mcc51.using", (n))))
#define __naked __attribute__((naked))
#define __weak __attribute__((weak))

/* mcc51 analyses reentrancy itself. */
#define __reentrant
#define __nonbanked
#define __banked __attribute__((annotate("mcc51.unsupported.banked")))

/* The adapter rewrites a __critical block into a scope whose first
 * declaration saves and clears EA, with a cleanup that restores it:
 *   { unsigned char __mcc51_ea __attribute__((cleanup(__mcc51_critical_exit)))
 *         = __mcc51_critical_enter(); ... }
 * A __critical function qualifier becomes annotate("mcc51.critical") with
 * nothrow, which Clang refuses on a statement.
 * __asm ... __endasm becomes a volatile basic asm statement. */
unsigned char __mcc51_critical_enter(void);
void __mcc51_critical_exit(unsigned char *saved);

#endif
