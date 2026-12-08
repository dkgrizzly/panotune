#ifndef _TREMOR_COMPAT_ALLOCA_H
#define _TREMOR_COMPAT_ALLOCA_H
#ifndef alloca
#define alloca(sz) __builtin_alloca(sz)
#endif
#endif
