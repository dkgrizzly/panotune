// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit Tests (ASan+LSan+UBSan) for Milestone 18: tls.pmod (TLS 1.2/1.3, CA/SNI/UTC verify) & HTTPS URLs

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "pmod_loader.h"
#include "playlist.h"

typedef struct {
    char     host[96];
    uint16_t port;
    char     path[256];
    uint8_t  is_tls;
} ice_url_t;

int icecast_parse_url(const char *url, ice_url_t *out);
int icecast_extract_playlist_url(const char *text, uint32_t len, char *url_out, uint32_t max_out);
int tls_pmod_init(const pmod_kernel_api_t *api);
void tls_pmod_exit(void);

// =============================================================================
// Mock Kernel & In-Memory Loopback TCP Socket for OpenSSL Server Pairing
// =============================================================================
#define MAX_SOCKS 8
#define SOCK_BUF  65536

typedef struct {
    int      used;
    int      state; /* 0=closed, 5=established, 8=close_wait */
    uint8_t  rx[SOCK_BUF];
    uint32_t rx_len;
    uint8_t  tx[SOCK_BUF];
    uint32_t tx_len;
} mock_sock_t;

static mock_sock_t       g_socks[MAX_SOCKS];
static pmod_kernel_api_t g_api;
static pmod_tls_ops_t   *g_tls_ops = 0;
static uint64_t          g_mock_utc = 0ull;
static uint32_t          g_mock_ms  = 1000u;
static const uint8_t    *g_ca_pem   = 0;
static uint32_t          g_ca_len   = 0u;

static uint32_t m_time_us(void) { return g_mock_ms * 1000u; }
static uint64_t m_time_us64(void) { return (uint64_t)g_mock_ms * 1000ull; }
static uint32_t m_now_ms(void) { g_mock_ms += 5u; return g_mock_ms; }
static void     m_get_mac(uint8_t out[6]) { memcpy(out, "\x02\x1c\x02\xaa\xbb\x01", 6); }
static uint64_t m_clock_utc(void) { return g_mock_utc; }

static int m_enum_ca(int (*cb)(const char *, const uint8_t *, uint32_t, void *), void *user)
{
    if (!cb || !g_ca_pem || g_ca_len == 0u)
        return 0;
    return (cb("test-ca.pem", g_ca_pem, g_ca_len, user) == 0) ? 1 : 0;
}

static int m_register_tls(const pmod_tls_ops_t *ops)
{
    g_tls_ops = (pmod_tls_ops_t *)ops;
    return 0;
}

static int m_tcp_connect(uint32_t ip, uint16_t port)
{
    (void)ip;
    (void)port;
    for (int i = 0; i < MAX_SOCKS; i++) {
        if (!g_socks[i].used) {
            memset(&g_socks[i], 0, sizeof(g_socks[i]));
            g_socks[i].used  = 1;
            g_socks[i].state = 5; /* immediately established */
            return i;
        }
    }
    return -1;
}

static int m_tcp_send(int s, const void *buf, uint32_t len)
{
    if (s < 0 || s >= MAX_SOCKS || !g_socks[s].used) return -1;
    uint32_t avail = SOCK_BUF - g_socks[s].tx_len;
    uint32_t take  = (len < avail) ? len : avail;
    if (take > 0u) {
        memcpy(g_socks[s].tx + g_socks[s].tx_len, buf, take);
        g_socks[s].tx_len += take;
    }
    return (int)take;
}

static int m_tcp_recv(int s, void *out, uint32_t max_len)
{
    if (s < 0 || s >= MAX_SOCKS || !g_socks[s].used) return -1;
    uint32_t take = (max_len < g_socks[s].rx_len) ? max_len : g_socks[s].rx_len;
    if (take > 0u) {
        memcpy(out, g_socks[s].rx, take);
        if (take < g_socks[s].rx_len)
            memmove(g_socks[s].rx, g_socks[s].rx + take, g_socks[s].rx_len - take);
        g_socks[s].rx_len -= take;
    }
    return (int)take;
}

static uint32_t m_tcp_avail(int s)
{
    return (s >= 0 && s < MAX_SOCKS && g_socks[s].used) ? g_socks[s].rx_len : 0u;
}

static uint32_t m_tcp_tx_free(int s)
{
    return (s >= 0 && s < MAX_SOCKS && g_socks[s].used) ? (SOCK_BUF - g_socks[s].tx_len) : 0u;
}

static int m_tcp_state(int s)
{
    return (s >= 0 && s < MAX_SOCKS && g_socks[s].used) ? g_socks[s].state : 0;
}

static void m_tcp_close(int s)
{
    if (s >= 0 && s < MAX_SOCKS)
        g_socks[s].used = 0;
}

// =============================================================================
// Ephemeral X.509 Certificate Generator (OpenSSL 3.5)
// =============================================================================
static void add_ext(X509 *cert, X509 *issuer, int nid, const char *val)
{
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuer, cert, NULL, NULL, 0);
    X509_EXTENSION *ex = X509V3_EXT_conf_nid(NULL, &ctx, nid, val);
    assert(ex != NULL);
    assert(X509_add_ext(cert, ex, -1) == 1);
    X509_EXTENSION_free(ex);
}

static void make_ca(EVP_PKEY **key_out, X509 **cert_out, const char *cn)
{
    EVP_PKEY *k = EVP_EC_gen("P-256");
    assert(k != NULL);
    X509 *c = X509_new();
    assert(c != NULL);
    X509_set_version(c, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(c), 1);
    assert(ASN1_TIME_set_string(X509_getm_notBefore(c), "240101000000Z") == 1);
    assert(ASN1_TIME_set_string(X509_getm_notAfter(c),  "350101000000Z") == 1);
    X509_set_pubkey(c, k);
    X509_NAME *nm = X509_get_subject_name(c);
    X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC, (const unsigned char *)cn, -1, -1, 0);
    X509_set_issuer_name(c, nm);
    add_ext(c, c, NID_basic_constraints, "critical,CA:TRUE");
    add_ext(c, c, NID_key_usage, "critical,keyCertSign,cRLSign");
    assert(X509_sign(c, k, EVP_sha256()) > 0);
    *key_out  = k;
    *cert_out = c;
}

static void make_leaf(EVP_PKEY *ca_key, X509 *ca_cert,
                      const char *san_dns, const char *nb, const char *na,
                      EVP_PKEY **key_out, X509 **cert_out)
{
    EVP_PKEY *k = EVP_RSA_gen(2048);
    assert(k != NULL);
    X509 *c = X509_new();
    assert(c != NULL);
    X509_set_version(c, 2);
    static long serial = 10;
    ASN1_INTEGER_set(X509_get_serialNumber(c), ++serial);
    assert(ASN1_TIME_set_string(X509_getm_notBefore(c), nb) == 1);
    assert(ASN1_TIME_set_string(X509_getm_notAfter(c),  na) == 1);
    X509_set_pubkey(c, k);
    X509_NAME *nm = X509_get_subject_name(c);
    X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC, (const unsigned char *)san_dns, -1, -1, 0);
    X509_set_issuer_name(c, X509_get_subject_name(ca_cert));
    add_ext(c, ca_cert, NID_basic_constraints, "critical,CA:FALSE");
    add_ext(c, ca_cert, NID_key_usage, "critical,digitalSignature,keyEncipherment");
    char san[128];
    snprintf(san, sizeof(san), "DNS:%s", san_dns);
    add_ext(c, ca_cert, NID_subject_alt_name, san);
    assert(X509_sign(c, ca_key, EVP_sha256()) > 0);
    *key_out  = k;
    *cert_out = c;
}

static void pump_wire(int sock_id, BIO *net_bio)
{
    if (sock_id < 0 || sock_id >= MAX_SOCKS || !g_socks[sock_id].used)
        return;
    mock_sock_t *ms = &g_socks[sock_id];
    if (ms->tx_len > 0u) {
        int w = BIO_write(net_bio, ms->tx, (int)ms->tx_len);
        if (w > 0) {
            if ((uint32_t)w < ms->tx_len)
                memmove(ms->tx, ms->tx + w, ms->tx_len - (uint32_t)w);
            ms->tx_len -= (uint32_t)w;
        }
    }
    uint8_t tmp[4096];
    for (;;) {
        int r = BIO_read(net_bio, tmp, sizeof(tmp));
        if (r <= 0)
            break;
        if (ms->rx_len + (uint32_t)r <= SOCK_BUF) {
            memcpy(ms->rx + ms->rx_len, tmp, (size_t)r);
            ms->rx_len += (uint32_t)r;
        }
    }
}

static int run_tls_test(int min_ver, int max_ver, const char *ciph12, const char *ciph13,
                        X509 *srv_cert, EVP_PKEY *srv_key, const char *connect_host,
                        uint32_t payload_bytes)
{
    SSL_CTX *sctx = SSL_CTX_new(TLS_server_method());
    assert(sctx != NULL);
    assert(SSL_CTX_set_min_proto_version(sctx, min_ver) == 1);
    assert(SSL_CTX_set_max_proto_version(sctx, max_ver) == 1);
    if (ciph12) assert(SSL_CTX_set_cipher_list(sctx, ciph12) == 1);
    if (ciph13) assert(SSL_CTX_set_ciphersuites(sctx, ciph13) == 1);
    assert(SSL_CTX_use_certificate(sctx, srv_cert) == 1);
    assert(SSL_CTX_use_PrivateKey(sctx, srv_key) == 1);

    SSL *srv = SSL_new(sctx);
    BIO *int_bio = NULL, *ext_bio = NULL;
    assert(BIO_new_bio_pair(&int_bio, 32768, &ext_bio, 32768) == 1);
    SSL_set_bio(srv, int_bio, int_bio);
    SSL_set_accept_state(srv);

    int h = g_tls_ops->connect(0xC0000201u, 443u, connect_host);
    assert(h >= 0);

    /* Find active mock sock id */
    int sock_id = -1;
    for (int i = 0; i < MAX_SOCKS; i++) {
        if (g_socks[i].used) { sock_id = i; break; }
    }
    assert(sock_id >= 0);

    int hrc = 1;
    for (int iter = 0; iter < 400 && hrc == 1; iter++) {
        (void)SSL_do_handshake(srv);
        pump_wire(sock_id, ext_bio);
        hrc = g_tls_ops->poll_handshake(h);
        pump_wire(sock_id, ext_bio);
    }
    if (hrc != 0) {
        g_tls_ops->close(h);
        SSL_free(srv);
        BIO_free(ext_bio);
        SSL_CTX_free(sctx);
        return hrc;
    }

    if (payload_bytes > 0u) {
        const char *req = "GET /stream.mp3 HTTP/1.1\r\nHost: radio.example.test\r\n\r\n";
        int sent = g_tls_ops->send(h, req, (uint32_t)strlen(req));
        assert(sent == (int)strlen(req));
        pump_wire(sock_id, ext_bio);
        char sbuf[256];
        int sgot = 0;
        for (int i = 0; i < 40 && sgot <= 0; i++) {
            sgot = SSL_read(srv, sbuf, sizeof(sbuf));
            pump_wire(sock_id, ext_bio);
        }
        assert(sgot == (int)strlen(req) && memcmp(sbuf, req, (size_t)sgot) == 0);

        uint8_t *src = malloc(payload_bytes);
        uint8_t *dst = malloc(payload_bytes);
        assert(src && dst);
        for (uint32_t i = 0u; i < payload_bytes; i++)
            src[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);

        uint32_t soff = 0u, doff = 0u;
        for (int iter = 0; iter < 2000 && doff < payload_bytes; iter++) {
            if (soff < payload_bytes) {
                uint32_t chunk = (payload_bytes - soff > 2048u) ? 2048u : (payload_bytes - soff);
                int w = SSL_write(srv, src + soff, (int)chunk);
                if (w > 0) soff += (uint32_t)w;
            }
            pump_wire(sock_id, ext_bio);
            int r = g_tls_ops->recv(h, dst + doff, payload_bytes - doff);
            if (r > 0) doff += (uint32_t)r;
            pump_wire(sock_id, ext_bio);
        }
        assert(doff == payload_bytes);
        assert(memcmp(src, dst, payload_bytes) == 0);
        free(src);
        free(dst);
    }

    g_tls_ops->close(h);
    pump_wire(sock_id, ext_bio);
    SSL_free(srv);
    BIO_free(ext_bio);
    SSL_CTX_free(sctx);
    return 0;
}

int main(void)
{
    EVP_PKEY *ca_key = NULL, *bad_ca_key = NULL, *leaf_key = NULL, *exp_key = NULL;
    X509     *ca_cert = NULL, *bad_ca_cert = NULL, *leaf_cert = NULL, *exp_cert = NULL;

    make_ca(&ca_key, &ca_cert, "PanoTune Test Root CA");
    make_ca(&bad_ca_key, &bad_ca_cert, "Untrusted Test CA");
    make_leaf(ca_key, ca_cert, "radio.example.test", "240101000000Z", "350101000000Z", &leaf_key, &leaf_cert);
    make_leaf(ca_key, ca_cert, "radio.example.test", "200101000000Z", "210101000000Z", &exp_key, &exp_cert);

    BIO *pem_bio = BIO_new(BIO_s_mem());
    assert(PEM_write_bio_X509(pem_bio, ca_cert) == 1);
    BUF_MEM *bptr = NULL;
    BIO_get_mem_ptr(pem_bio, &bptr);
    g_ca_pem = (const uint8_t *)bptr->data;
    g_ca_len = (uint32_t)bptr->length;

    void *tls_scratch = calloc(1, 2u * 1024u * 1024u);
    assert(tls_scratch != NULL);

    memset(&g_api, 0, sizeof(g_api));
    g_api.abi_ver          = PMOD_ABI_VER;
    g_api.api_size         = (uint32_t)sizeof(g_api);
    g_api.time_us          = m_time_us;
    g_api.time_us64        = m_time_us64;
    g_api.net_now_ms       = m_now_ms;
    g_api.net_get_mac      = m_get_mac;
    g_api.net_tcp_connect  = m_tcp_connect;
    g_api.net_tcp_send     = m_tcp_send;
    g_api.net_tcp_recv     = m_tcp_recv;
    g_api.net_tcp_avail    = m_tcp_avail;
    g_api.net_tcp_tx_free  = m_tcp_tx_free;
    g_api.net_tcp_state    = m_tcp_state;
    g_api.net_tcp_close    = m_tcp_close;
    g_api.register_tls     = m_register_tls;
    g_api.clock_now_utc    = m_clock_utc;
    g_api.ssl_enum_ca_files = m_enum_ca;
    g_api.tls_scratch      = tls_scratch;
    g_api.tls_scratch_size = 2u * 1024u * 1024u;

    assert(tls_pmod_init(&g_api) == 0);
    assert(g_tls_ops != NULL);

    pmod_tls_stats_t st;
    g_tls_ops->get_stats(&st);
    assert(st.ca_count == 1u);

    g_mock_utc = 1765600000ULL; /* synced UTC */

    // 1. TLS 1.2 + ECDHE-RSA-AES128-GCM-SHA256
    assert(run_tls_test(TLS1_2_VERSION, TLS1_2_VERSION, "ECDHE-RSA-AES128-GCM-SHA256", NULL,
                        leaf_cert, leaf_key, "radio.example.test", 16384u) == 0);
    g_tls_ops->get_stats(&st);
    assert(st.handshakes_ok == 1u);
    assert(strstr(st.last_cipher, "AES-128-GCM") != NULL);

    // 2. TLS 1.3 + TLS_AES_128_GCM_SHA256
    assert(run_tls_test(TLS1_3_VERSION, TLS1_3_VERSION, NULL, "TLS_AES_128_GCM_SHA256",
                        leaf_cert, leaf_key, "radio.example.test", 32768u) == 0);
    g_tls_ops->get_stats(&st);
    assert(st.handshakes_ok == 2u);
    assert(strcmp(st.last_cipher, "TLS1-3-AES-128-GCM-SHA256") == 0);

    // 3. TLS 1.3 + TLS_CHACHA20_POLY1305_SHA256
    assert(run_tls_test(TLS1_3_VERSION, TLS1_3_VERSION, NULL, "TLS_CHACHA20_POLY1305_SHA256",
                        leaf_cert, leaf_key, "radio.example.test", 32768u) == 0);
    g_tls_ops->get_stats(&st);
    assert(st.handshakes_ok == 3u);
    assert(strstr(st.last_cipher, "CHACHA20-POLY1305") != NULL);

    // 4. Untrusted CA MUST fail
    assert(run_tls_test(TLS1_3_VERSION, TLS1_3_VERSION, NULL, "TLS_AES_128_GCM_SHA256",
                        bad_ca_cert, bad_ca_key, "Untrusted Test CA", 0u) < 0);

    // 5. Wrong Hostname MUST fail
    assert(run_tls_test(TLS1_3_VERSION, TLS1_3_VERSION, NULL, "TLS_AES_128_GCM_SHA256",
                        leaf_cert, leaf_key, "wrong.host.test", 0u) < 0);

    // 6. Expired cert: allowed only when clock_now_utc()==0, rejected when NTP synced
    g_mock_utc = 0ULL;
    assert(run_tls_test(TLS1_3_VERSION, TLS1_3_VERSION, NULL, "TLS_AES_128_GCM_SHA256",
                        exp_cert, exp_key, "radio.example.test", 0u) == 0);
    g_mock_utc = 1765600000ULL;
    assert(run_tls_test(TLS1_3_VERSION, TLS1_3_VERSION, NULL, "TLS_AES_128_GCM_SHA256",
                        exp_cert, exp_key, "radio.example.test", 0u) < 0);

    // 7. HTTPS URL & playlist parsing
    ice_url_t u;
    assert(icecast_parse_url("https://stream.example.org/live.mp3", &u) == 0);
    assert(u.is_tls == 1u && u.port == 443u && strcmp(u.host, "stream.example.org") == 0 && strcmp(u.path, "/live.mp3") == 0);
    assert(icecast_parse_url("https://radio.example.org:8443/mount", &u) == 0);
    assert(u.is_tls == 1u && u.port == 8443u);
    assert(icecast_parse_url("http://radio.example.org/stream", &u) == 0);
    assert(u.is_tls == 0u && u.port == 80u);
    assert(icecast_parse_url("ftp://bad.host/x", &u) != 0);

    char out_u[192];
    const char *pls = "[playlist]\r\nFile1=https://cdn.example.org:8443/radio.mp3\r\n";
    assert(icecast_extract_playlist_url(pls, (uint32_t)strlen(pls), out_u, sizeof(out_u)) == 0);
    assert(strcmp(out_u, "https://cdn.example.org:8443/radio.mp3") == 0);
    const char *m3u = "#EXTM3U\nhttps://ice.example.org/hi.aac\n";
    assert(icecast_extract_playlist_url(m3u, (uint32_t)strlen(m3u), out_u, sizeof(out_u)) == 0);
    assert(strcmp(out_u, "https://ice.example.org/hi.aac") == 0);
    assert(pl_is_valid_uri("https://ice.example.org/hi.mp3") == 1);

    tls_pmod_exit();
    free(tls_scratch);
    BIO_free(pem_bio);
    X509_free(ca_cert);   EVP_PKEY_free(ca_key);
    X509_free(bad_ca_cert); EVP_PKEY_free(bad_ca_key);
    X509_free(leaf_cert); EVP_PKEY_free(leaf_key);
    X509_free(exp_cert);  EVP_PKEY_free(exp_key);

    printf("PASS: test_m18_unit verified TLS 1.2/1.3 (AES-GCM & ChaCha20), CA/SNI/UTC validation, and HTTPS URLs.\n");
    return 0;
}
