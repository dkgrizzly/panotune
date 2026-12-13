#ifndef PANOTUNE_MBED_LIBC_STDLIB_H
#define PANOTUNE_MBED_LIBC_STDLIB_H
#include <stddef.h>
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
static inline void abort(void) { for (;;) {} }
#endif
