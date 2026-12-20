/* mcc51 freestanding subset of stdlib.h. Implemented in runtime/. */
#ifndef MCC51_STDLIB_H
#define MCC51_STDLIB_H
#include <stddef.h>
#define RAND_MAX 32767
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
int abs(int x);
long labs(long x);
int rand(void);
void srand(unsigned int seed);
int atoi(const char *s);
long atol(const char *s);
long strtol(const char *restrict s, char **restrict end, int base);
unsigned long strtoul(const char *restrict s, char **restrict end, int base);
void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
void *bsearch(const void *key, const void *base, size_t n, size_t size,
              int (*cmp)(const void *, const void *));
_Noreturn void abort(void);
#endif
