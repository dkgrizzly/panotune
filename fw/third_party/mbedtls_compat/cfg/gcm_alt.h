/* SPDX-License-Identifier: Apache-2.0 */
#ifndef PANOTUNE_GCM_ALT_H
#define PANOTUNE_GCM_ALT_H

#include <stddef.h>
#include <stdint.h>
#include "mbedtls/aes.h"

typedef struct mbedtls_gcm_context {
    mbedtls_aes_context aes;
    uint32_t            h_words[4];
    uint32_t            y_words[4];
    uint8_t             j0[16];
    uint8_t             ctr[16];
    uint8_t             buf[16];
    uint32_t            buf_pos;
    uint64_t            aad_len;
    uint64_t            data_len;
    uint8_t             mode;
    uint8_t             aad_done;
} mbedtls_gcm_context;

#endif
