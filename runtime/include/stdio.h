/* mcc51 freestanding subset of stdio.h. Implemented in runtime/. */
#ifndef MCC51_STDIO_H
#define MCC51_STDIO_H
#include <stdarg.h>
#include <stddef.h>
#define EOF (-1)
int putchar(int c);
int puts(const char *s);
int printf(const char *restrict fmt, ...);
int sprintf(char *restrict buf, const char *restrict fmt, ...);
int snprintf(char *restrict buf, size_t n, const char *restrict fmt, ...);
int vprintf(const char *restrict fmt, va_list ap);
int vsprintf(char *restrict buf, const char *restrict fmt, va_list ap);
int vsnprintf(char *restrict buf, size_t n, const char *restrict fmt, va_list ap);
#endif
