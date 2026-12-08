// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune HTTP/1.0 REST + Server-Sent Events (SSE) & Gzipped Web UI Server

#ifndef HTTP_SERVER_H
#define HTTP_SERVER_H

#include <stdint.h>

#define HTTP_MAX_CONNS       4u
#define HTTP_HDR_BUF_SIZE    1024u
#define HTTP_STAGING_ADDR    0x40380000u
#define HTTP_MAX_BODY_SIZE   (256u * 1024u)

typedef struct {
    int  (*get_status_json)(char *out, uint32_t max_len, void *ctx);
    int  (*handle_api)(const char *method, const char *path, const char *query,
                       const uint8_t *body, uint32_t body_len,
                       int *status_code_out, char *json_out, uint32_t max_json, void *ctx);
    const uint8_t *index_gz;
    uint32_t       index_gz_len;
    void          *ctx;
} http_app_ops_t;

void http_server_init(const http_app_ops_t *ops);
void http_server_poll(void);

// Reusable JSON field helpers (for compact bare-metal REST handlers)
int http_json_get_str(const char *json, const char *key, char *out, uint32_t max_out);
int http_json_get_int(const char *json, const char *key, int32_t *out);
int http_query_get_param(const char *query, const char *key, char *out, uint32_t max_out);

#endif
