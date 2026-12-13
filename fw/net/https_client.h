// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Cooperative HTTP/HTTPS Client (M18 / M19 OTA Ready)

#ifndef HTTPS_CLIENT_H
#define HTTPS_CLIENT_H

#include <stdint.h>
#include "pmod_loader.h"

typedef struct {
    int      ok;
    int      http_status;
    int      err_code;
    uint8_t  used_tls;
    uint32_t bytes_received;
    uint32_t content_length;
    uint32_t crc32;
    char     cipher[48];
    char     error[48];
} https_fetch_res_t;

typedef int (*https_sink_cb_t)(const uint8_t *data, uint32_t len, void *user);

int https_fetch_stream(const pmod_mgr_t *mgr, const char *url,
                       https_sink_cb_t cb, void *user,
                       uint32_t timeout_ms, void (*yield_fn)(void),
                       https_fetch_res_t *res_out);

int https_fetch_url(const pmod_mgr_t *mgr, const char *url,
                    uint8_t *out_buf, uint32_t out_cap,
                    uint32_t timeout_ms, void (*yield_fn)(void),
                    https_fetch_res_t *res_out);

#endif
