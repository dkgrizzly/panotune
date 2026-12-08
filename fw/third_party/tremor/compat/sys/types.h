#ifndef _TREMOR_COMPAT_SYS_TYPES_H
#define _TREMOR_COMPAT_SYS_TYPES_H
#include <stddef.h>
#include <stdint.h>
#ifndef LITTLE_ENDIAN
#define LITTLE_ENDIAN 1234
#endif
#ifndef BIG_ENDIAN
#define BIG_ENDIAN 4321
#endif
#ifndef BYTE_ORDER
#define BYTE_ORDER LITTLE_ENDIAN
#endif
#endif
