// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune HTTP / Icecast / Shoutcast / M3U / PLS Streaming Client

#ifndef PROTO_HTTP_STREAM_H
#define PROTO_HTTP_STREAM_H

#include <stdint.h>

typedef struct {
    char     host[96];
    uint16_t port;
    char     path[128];
} http_url_t;

int proto_http_parse_url(const char *url, http_url_t *out);
int proto_http_extract_playlist_url(const char *text, uint32_t len, char *url_out, uint32_t max_out);

#ifndef NET_HOST_TEST
int  proto_http_start(const char *url);
void proto_http_stop(void);
void proto_http_poll(void);
int  proto_http_is_active(void);
#endif

#endif
