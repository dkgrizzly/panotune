#ifndef _TREMOR_COMPAT_STDLIB_H
#define _TREMOR_COMPAT_STDLIB_H
#include <stddef.h>
#include "alloca.h"
#ifndef NULL
#define NULL ((void *)0)
#endif
static inline int abs(int x) { return (x < 0) ? -x : x; }
static inline long labs(long x) { return (x < 0) ? -x : x; }
#endif
