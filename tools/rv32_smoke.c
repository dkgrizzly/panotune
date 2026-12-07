// SPDX-License-Identifier: GPL-3.0-or-later
// Milestone 0 RV32IMC compiler & picolibc sanity check.

#include <stdint.h>
#ifdef USE_PICOLIBC
#include <string.h>
#endif

static volatile uint32_t sink;

static inline uint32_t mul_acc(uint32_t a, uint32_t b, uint32_t c)
{
    return a * b + c;
}

#ifdef USE_PICOLIBC
int main(void)
{
    char buf[16];
    memset(buf, 0x5A, sizeof(buf));
    uint32_t acc = (uint8_t)buf[0];
    for (uint32_t i = 0; i < 16; i++) {
        acc = mul_acc(acc, 3u, i);
    }
    sink = acc;
    return 0;
}
#else
void _start(void)
{
    uint32_t acc = 0;
    for (uint32_t i = 0; i < 16; i++) {
        acc = mul_acc(acc, 3u, i);
    }
    sink = acc;
    for (;;) {
    }
}
#endif
