/* SPDX-License-Identifier: Apache-2.0 */
#ifndef PANOTUNE_AES_ALT_H
#define PANOTUNE_AES_ALT_H

#include <stdint.h>

typedef struct mbedtls_aes_context {
    int      nr;
    uint32_t key_words[8];
    uint32_t key_bits;
    uint32_t sw_rk[68];
    uint8_t  dir;
    uint8_t  sw_ready;
} mbedtls_aes_context;

#endif
