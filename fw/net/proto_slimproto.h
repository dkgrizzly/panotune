// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Clean-Room SlimProto / Lyrion Music Server (LMS) Protocol Client

#ifndef PROTO_SLIMPROTO_H
#define PROTO_SLIMPROTO_H

#include <stdint.h>

typedef struct {
    char     event[5];
    uint32_t jiffies_ms;
    uint64_t bytes_rx;
    uint32_t elapsed_ms;
} slim_stat_info_t;

void proto_slim_build_helo(const uint8_t mac[6], uint8_t *out_pkt, uint32_t *out_len);
void proto_slim_build_stat(const char ev[4], uint32_t buf_sz, uint32_t buf_full,
                           uint64_t bytes_rx, uint32_t now_ms,
                           uint32_t out_sz, uint32_t out_full,
                           uint32_t elapsed_ms, uint32_t srv_ts,
                           uint8_t *out_pkt, uint32_t *out_len);
uint8_t proto_slim_audg_to_vol(uint32_t gain_q16_l, uint32_t gain_q16_r);

#ifndef NET_HOST_TEST
int  proto_slim_connect(const char *host, uint16_t port);
void proto_slim_stop(void);
void proto_slim_poll(void);
int  proto_slim_is_connected(void);
#endif

#endif
