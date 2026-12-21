// The assembly of ../asm-address.c, in a unit that only declares the symbols.
void set(void) {
    __asm__("mov dptr,#_fp\n"
            "mov a,#_leaf\n"
            "movx @dptr,a\n"
            "inc dptr\n"
            "mov a,#(_leaf >> 8)\n"
            "movx @dptr,a");
}
