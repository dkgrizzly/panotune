#ifndef PANOTUNE_MBED_LIBC_STDIO_H
#define PANOTUNE_MBED_LIBC_STDIO_H
#include <stddef.h>
#include <stdarg.h>
typedef struct { int unused; } FILE;
int snprintf(char *buf, size_t size, const char *fmt, ...);
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
#endif
