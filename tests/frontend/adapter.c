// The adapter rewrites SDCC statement syntax without moving lines.
// RUN: %mcc51 -E %s -o - | FileCheck %s
#define BLOCK __critical
const char *s = "__asm in a string __endasm";
// CHECK: const char *s = "__asm in a string __endasm";
void f(void) __critical;
// CHECK: void f(void) __attribute__((annotate("mcc51.critical"), nothrow));
void g(int x) {
    BLOCK { x++; }
// CHECK: { unsigned char __mcc51_ea __attribute__((cleanup(__mcc51_critical_exit))) = __mcc51_critical_enter(); x++; }
    __critical
    {
        __critical { x--; }
    }
    __asm
        mov a, #"x"
        .db 0x5c ; a backslash \ in a comment
    __endasm;
// CHECK: __asm__ volatile(
// CHECK-NEXT: "        mov a, #\"x\"\n"
// CHECK-NEXT: "        .db 0x5c ; a backslash \\ in a comment\n"
// CHECK-NEXT: "");
    __asm volatile ("nop");
// CHECK: __asm volatile ("nop");
}
// C23 digit separators belong to the number. A quote after an identifier
// starts a character literal.
unsigned long sep(int x) {
    if (x > 1'000) { x = 0x7f'ff; }
    __critical { x += u8'{' + 0b1'0 + 1.5'0e1'0; }
// CHECK: if (x > 1'000) { x = 0x7f'ff; }
// CHECK-NEXT: { unsigned char __mcc51_ea {{.*}}; x += u8'{' + 0b1'0 + 1.5'0e1'0; }
    return 1'000'000UL;
}
int last_line_marker = __LINE__;
// CHECK: int last_line_marker = [[#@LINE-1]];
