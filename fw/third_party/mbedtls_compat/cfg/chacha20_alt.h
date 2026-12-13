/* SPDX-License-Identifier: Apache-2.0 */
#ifndef PANOTUNE_CHACHA20_ALT_H
#define PANOTUNE_CHACHA20_ALT_H

#include <stddef.h>
#include <stdint.h>

typedef struct mbedtls_chacha20_context {
    uint32_t state[16];
    uint8_t  keystream8[64];
    size_t   keystream_bytes_used;
    uint32_t cur_ctr;
    uint8_t  hw_started;
} mbedtls_chacha20_context;

#endif
