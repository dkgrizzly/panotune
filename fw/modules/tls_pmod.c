// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Loadable Hardware-Accelerated TLS 1.2 / 1.3 Client Module (tls.pmod)

#include "pmod_loader.h"
#include "mbedtls/platform.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"
#include <stddef.h>
#include <string.h>

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN tls_pmod_init
#define PMOD_EXIT_FN tls_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define TLS_TCP_CLOSED      0
#define TLS_TCP_ESTABLISHED 5
#define TLS_TCP_CLOSE_WAIT  8

#define TLS_MAX_SESSIONS    2

extern void tls_hw_alt_set_caps(uint32_t hw_caps);
extern void tls_compat_init(const pmod_kernel_api_t *api);

typedef enum {
    TLS_ST_CLOSED = 0,
    TLS_ST_HANDSHAKE,
    TLS_ST_OPEN,
    TLS_ST_CLOSING
} tls_sess_state_t;

typedef struct {
    int                 used;
    int                 sock;
    tls_sess_state_t    st;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config  conf;
} tls_sess_t;

static const pmod_kernel_api_t *g_api = 0;
static mbedtls_x509_crt g_ca_chain;
static int              g_ca_inited = 0;
static tls_sess_t       g_sess[TLS_MAX_SESSIONS];
static pmod_tls_stats_t g_stats;

static void t_scpy(char *dst, uint32_t cap, const char *src)
{
    if (!dst || cap == 0u) return;
    if (!src) src = "";
    uint32_t i = 0u;
    while (src[i] && i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static int ca_file_cb(const char *name, const uint8_t *data, uint32_t len, void *user)
{
    (void)name;
    uint32_t *cnt = (uint32_t *)user;
    if (!data || len == 0u)
        return -1;
    /* mbedtls_x509_crt_parse expects a NUL terminator for PEM bundles */
    if (data[0] == '-' || (len > 10u && memcmp(data, "-----BEGIN", 10u) == 0)) {
        int parsed_before = 0;
        for (mbedtls_x509_crt *c = &g_ca_chain; c && c->raw.p; c = c->next)
            parsed_before++;
        /* Caller provides mutable buffer in SSL_CA_STAGE; append NUL if not present via temp */
        int rc = 0;
        if (data[len - 1u] == 0u) {
            rc = mbedtls_x509_crt_parse(&g_ca_chain, data, len);
        } else {
            uint8_t *tmp = mbedtls_calloc(1u, len + 1u);
            if (!tmp)
                return -1;
            memcpy(tmp, data, len);
            tmp[len] = 0u;
            rc = mbedtls_x509_crt_parse(&g_ca_chain, tmp, len + 1u);
            mbedtls_free(tmp);
        }
        if (rc >= 0) {
            int parsed_after = 0;
            for (mbedtls_x509_crt *c = &g_ca_chain; c && c->raw.p; c = c->next)
                parsed_after++;
            if (cnt && parsed_after > parsed_before)
                *cnt += (uint32_t)(parsed_after - parsed_before);
            else if (cnt && rc == 0)
                (*cnt)++;
            return 0;
        }
        return -1;
    }
    if (mbedtls_x509_crt_parse_der(&g_ca_chain, data, len) == 0) {
        if (cnt) (*cnt)++;
        return 0;
    }
    return -1;
}

static int tls_reload_ca(void)
{
    if (!g_api)
        return -1;
    if (g_ca_inited)
        mbedtls_x509_crt_free(&g_ca_chain);
    mbedtls_x509_crt_init(&g_ca_chain);
    g_ca_inited = 1;
    g_stats.ca_count = 0u;

    if (g_api->api_size >= (uint32_t)(offsetof(pmod_kernel_api_t, ssl_enum_ca_files) + sizeof(g_api->ssl_enum_ca_files)) &&
        g_api->ssl_enum_ca_files) {
        (void)g_api->ssl_enum_ca_files(ca_file_cb, &g_stats.ca_count);
    }
    return (int)g_stats.ca_count;
}

static int tls_verify_cb(void *data, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)data;
    (void)crt;
    (void)depth;
    uint64_t utc = 0ull;
    if (g_api &&
        g_api->api_size >= (uint32_t)(offsetof(pmod_kernel_api_t, clock_now_utc) + sizeof(g_api->clock_now_utc)) &&
        g_api->clock_now_utc) {
        utc = g_api->clock_now_utc();
    }
    if (utc == 0ull)
        *flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
    return 0;
}

static int tls_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    tls_sess_t *s = (tls_sess_t *)ctx;
    if (!s || !g_api || s->sock < 0)
        return MBEDTLS_ERR_SSL_CONN_EOF;
    int ts = g_api->net_tcp_state(s->sock);
    if (ts == TLS_TCP_CLOSED)
        return MBEDTLS_ERR_SSL_CONN_EOF;
    if (ts != TLS_TCP_ESTABLISHED && ts != TLS_TCP_CLOSE_WAIT)
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (g_api->net_tcp_tx_free && g_api->net_tcp_tx_free(s->sock) == 0u)
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    int n = g_api->net_tcp_send(s->sock, buf, (uint32_t)len);
    if (n == 0)
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (n < 0)
        return MBEDTLS_ERR_SSL_CONN_EOF;
    g_stats.bytes_tx += (uint32_t)n;
    return n;
}

static int tls_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    tls_sess_t *s = (tls_sess_t *)ctx;
    if (!s || !g_api || s->sock < 0)
        return MBEDTLS_ERR_SSL_CONN_EOF;
    uint32_t av = g_api->net_tcp_avail ? g_api->net_tcp_avail(s->sock) : 0u;
    if (av > 0u) {
        int n = g_api->net_tcp_recv(s->sock, buf, (uint32_t)len);
        if (n > 0) {
            g_stats.bytes_rx += (uint32_t)n;
            return n;
        }
        if (n < 0)
            return MBEDTLS_ERR_SSL_CONN_EOF;
    }
    int ts = g_api->net_tcp_state(s->sock);
    if (ts == TLS_TCP_CLOSED || ts >= TLS_TCP_CLOSE_WAIT)
        return 0; /* EOF */
    return MBEDTLS_ERR_SSL_WANT_READ;
}

static void tls_close_sess(int handle)
{
    if (handle < 0 || handle >= TLS_MAX_SESSIONS || !g_sess[handle].used)
        return;
    tls_sess_t *s = &g_sess[handle];
    if (s->st == TLS_ST_OPEN)
        (void)mbedtls_ssl_close_notify(&s->ssl);
    mbedtls_ssl_free(&s->ssl);
    mbedtls_ssl_config_free(&s->conf);
    if (s->sock >= 0 && g_api && g_api->net_tcp_close)
        g_api->net_tcp_close(s->sock);
    s->sock = -1;
    s->st   = TLS_ST_CLOSED;
    s->used = 0;
}

static int tls_rng_cb(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    return (psa_generate_random(buf, len) == PSA_SUCCESS) ? 0 : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int tls_connect(uint32_t ip, uint16_t port, const char *hostname)
{
    if (!g_api || !g_api->net_tcp_connect || !hostname || !hostname[0])
        return -1;
    if (g_stats.ca_count == 0u)
        (void)tls_reload_ca();

    int slot = -1;
    for (int i = 0; i < TLS_MAX_SESSIONS; i++) {
        if (!g_sess[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -2;

    int sock = g_api->net_tcp_connect(ip, port);
    if (sock < 0)
        return -3;

    tls_sess_t *s = &g_sess[slot];
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->sock = sock;
    s->st   = TLS_ST_HANDSHAKE;
    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);

    int rc = mbedtls_ssl_config_defaults(&s->conf,
                                         MBEDTLS_SSL_IS_CLIENT,
                                         MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        g_stats.last_err = rc;
        tls_close_sess(slot);
        return -4;
    }

    mbedtls_ssl_conf_rng(&s->conf, tls_rng_cb, NULL);
    mbedtls_ssl_conf_min_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&s->conf, g_ca_inited ? &g_ca_chain : NULL, NULL);
    mbedtls_ssl_conf_verify(&s->conf, tls_verify_cb, NULL);

    rc = mbedtls_ssl_setup(&s->ssl, &s->conf);
    if (rc == 0)
        rc = mbedtls_ssl_set_hostname(&s->ssl, hostname);
    if (rc != 0) {
        g_stats.last_err = rc;
        tls_close_sess(slot);
        return -5;
    }

    mbedtls_ssl_set_bio(&s->ssl, s, tls_bio_send, tls_bio_recv, NULL);
    return slot;
}

static int tls_poll_handshake(int handle)
{
    if (handle < 0 || handle >= TLS_MAX_SESSIONS || !g_sess[handle].used || !g_api)
        return -1;
    tls_sess_t *s = &g_sess[handle];
    if (s->st == TLS_ST_OPEN)
        return 0;
    if (s->st != TLS_ST_HANDSHAKE)
        return -2;

    int ts = g_api->net_tcp_state(s->sock);
    if (ts == TLS_TCP_CLOSED) {
        g_stats.handshakes_fail++;
        g_stats.last_err = MBEDTLS_ERR_SSL_CONN_EOF;
        tls_close_sess(handle);
        return -3;
    }
    if (ts != TLS_TCP_ESTABLISHED && ts != TLS_TCP_CLOSE_WAIT)
        return 1; /* Waiting for TCP SYN-ACK */

    int rc = mbedtls_ssl_handshake(&s->ssl);
    if (rc == 0) {
        s->st = TLS_ST_OPEN;
        g_stats.handshakes_ok++;
        t_scpy(g_stats.last_cipher, sizeof(g_stats.last_cipher), mbedtls_ssl_get_ciphersuite(&s->ssl));
        return 0;
    }
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
        rc == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) {
        return 1;
    }
    g_stats.handshakes_fail++;
    g_stats.last_err = rc;
    tls_close_sess(handle);
    return (rc < 0) ? rc : -4;
}

static int tls_send(int handle, const void *buf, uint32_t len)
{
    if (handle < 0 || handle >= TLS_MAX_SESSIONS || !g_sess[handle].used || !buf)
        return -1;
    tls_sess_t *s = &g_sess[handle];
    if (s->st != TLS_ST_OPEN)
        return -2;
    if (len == 0u)
        return 0;
    int rc = mbedtls_ssl_write(&s->ssl, (const unsigned char *)buf, (size_t)len);
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE)
        return 0;
    if (rc < 0) {
        g_stats.last_err = rc;
        s->st = TLS_ST_CLOSING;
        return -3;
    }
    return rc;
}

static int tls_recv(int handle, void *buf, uint32_t max_len)
{
    if (handle < 0 || handle >= TLS_MAX_SESSIONS || !g_sess[handle].used || !buf || max_len == 0u)
        return -1;
    tls_sess_t *s = &g_sess[handle];
    if (s->st != TLS_ST_OPEN)
        return -1;
    int rc = mbedtls_ssl_read(&s->ssl, (unsigned char *)buf, (size_t)max_len);
    if (rc > 0)
        return rc;
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE ||
        rc == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
        return 0;
    if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || rc == MBEDTLS_ERR_SSL_CONN_EOF) {
        s->st = TLS_ST_CLOSING;
        return -2; /* clean EOF */
    }
    g_stats.last_err = rc;
    s->st = TLS_ST_CLOSING;
    return -3;
}

static uint32_t tls_avail(int handle)
{
    if (handle < 0 || handle >= TLS_MAX_SESSIONS || !g_sess[handle].used || !g_api)
        return 0u;
    tls_sess_t *s = &g_sess[handle];
    if (s->st != TLS_ST_OPEN)
        return 0u;
    uint32_t ssl_av = (uint32_t)mbedtls_ssl_get_bytes_avail(&s->ssl);
    uint32_t tcp_av = g_api->net_tcp_avail ? g_api->net_tcp_avail(s->sock) : 0u;
    return ssl_av + tcp_av;
}

static int tls_state(int handle)
{
    if (handle < 0 || handle >= TLS_MAX_SESSIONS || !g_sess[handle].used)
        return TLS_ST_CLOSED;
    return (int)g_sess[handle].st;
}

static void tls_get_stats(pmod_tls_stats_t *out)
{
    if (out)
        *out = g_stats;
}

static const pmod_tls_ops_t g_tls_ops = {
    .name           = "mbedtls",
    .connect        = tls_connect,
    .poll_handshake = tls_poll_handshake,
    .send           = tls_send,
    .recv           = tls_recv,
    .avail          = tls_avail,
    .state          = tls_state,
    .close          = tls_close_sess,
    .reload_ca      = tls_reload_ca,
    .get_stats      = tls_get_stats
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    if (api->api_size < (uint32_t)(offsetof(pmod_kernel_api_t, hw_crypto_caps) + sizeof(api->hw_crypto_caps)) ||
        !api->register_tls || !api->tls_scratch || api->tls_scratch_size < 65536u)
        return -2;

    g_api = api;
    memset(&g_stats, 0, sizeof(g_stats));
    memset(g_sess, 0, sizeof(g_sess));
    for (int i = 0; i < TLS_MAX_SESSIONS; i++)
        g_sess[i].sock = -1;

    g_stats.hw_caps = api->hw_crypto_caps;
    tls_hw_alt_set_caps(api->hw_crypto_caps);
    tls_compat_init(api);

    psa_status_t st = psa_crypto_init();
    if (st != PSA_SUCCESS) {
        g_stats.last_err = (int32_t)st;
        return -3;
    }

    (void)tls_reload_ca();
    if (api->log_puts)
        api->log_puts("TLS_PMOD INIT OK\n");
    return api->register_tls(&g_tls_ops);
}

void PMOD_EXIT_FN(void)
{
    for (int i = 0; i < TLS_MAX_SESSIONS; i++)
        tls_close_sess(i);
    if (g_ca_inited) {
        mbedtls_x509_crt_free(&g_ca_chain);
        g_ca_inited = 0;
    }
    mbedtls_psa_crypto_free();
    g_api = 0;
}
