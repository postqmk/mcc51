// Adds to an area in which the program has no object that would move.
#define STRING(x) #x
#define ADD(area) __asm__("ret\n.area " STRING(area) " (XDATA)\n.ds 5\n.area CSEG (CODE)")

void reserve(void) __naked { ADD(AREA); }

void main(void) {
    reserve();
    for (;;);
}
