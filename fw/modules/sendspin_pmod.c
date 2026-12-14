// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 9: Loadable Sendspin Synchronized Multi-Room Player Module (sendspin.pmod)

#include "pmod_loader.h"
#include "sendspin_crypto.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN sendspin_pmod_init
#define PMOD_EXIT_FN sendspin_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define SS_DEFAULT_PORT   8927u
#define SS_TCP_ESTABLISHED 5
#define SS_TCP_CLOSE_WAIT  8

#define SS_HDR_MAX        1024u
#define SS_FRAME_MAX      196608u
#define SS_RX_RING_SIZE   262144u
#define SS_RX_RING_MASK   (SS_RX_RING_SIZE - 1u)
#define SS_PT_MAX         SS_FRAME_MAX
#define SS_TX_MAX         2048u

#define SS_MODE_IDLE      0
#define SS_MODE_LISTEN    1
#define SS_MODE_CONNECT   2

#define SS_PHASE_HTTP_REQ  0
#define SS_PHASE_HTTP_RSP  1
#define SS_PHASE_WS_OPEN   2
#define SS_PHASE_WAIT_CONN 3

#define SS_SYNC_NONE       0
#define SS_SYNC_WAIT_FIRST 1
#define SS_SYNC_HOLD       2
#define SS_SYNC_LOCKED     3

#define SS_TIME_BURST_CNT  8u
#define SS_BUFFER_CAPACITY 196608u
#define SS_HOLD_WINDOW_US  140000LL
#define SS_HARD_ERR_US     40000LL
#define SS_COARSE_MAX_FRM  48000

typedef struct {
    int64_t  offset_us;       // server_us - local_us at last_us
    int64_t  drift_ppb;       // (server_rate - local_rate) * 1e9 (1 ppm = 1000 ppb)
    int64_t  p00;             // us^2
    int64_t  p01;             // us * ppb
    int64_t  p11;             // ppb^2
    uint64_t last_us;
    int64_t  min_rtt_us;
    uint32_t count;
    uint8_t  use_drift;
} ss_kalman_t;

static const pmod_kernel_api_t *g_api = 0;

static int      g_running         = 0;
static int      g_sock            = -1;
static int      g_conn_mode       = SS_MODE_IDLE;
static int      g_phase           = SS_PHASE_HTTP_REQ;
static int      g_noise_cfg       = 0;     // 1 if pairing keys configured
static int      g_noise_active    = 0;     // 1 once Noise handshake started/done
static int      g_hello_sent      = 0;
static int      g_server_hello    = 0;
static int      g_initial_state_sent = 0;
static int      g_stream_active   = 0;
static int      g_codec_is_pcm    = 1;
static uint32_t g_sr              = 48000u;
static uint8_t  g_bits            = 16u;
static uint8_t  g_ch              = 2u;
static int32_t  g_output_delay_ms = 0;
static uint32_t g_last_time_ms    = 0u;
static uint32_t g_next_burst_ms   = 0u;
static uint8_t  g_time_burst_rem  = 0u;
static uint8_t  g_time_inflight   = 0u;
static uint8_t  g_burst_has_best  = 0u;
static int64_t  g_burst_best_err  = 0;
static int64_t  g_burst_best_meas = 0;
static uint64_t g_burst_best_t4   = 0ULL;
static uint32_t g_last_slip_ms    = 0u;
static uint32_t g_last_err_chk_ms = 0u;
static uint32_t g_last_diag_ms    = 0u;
static uint32_t g_reconn_ms       = 0u;
static int      g_sync_state      = SS_SYNC_NONE;
static int64_t  g_first_srv_ts    = 0;
static int64_t  g_phase_err_us    = 0;
static uint8_t  g_phase_valid     = 0u;
static uint32_t g_hold_start_ms   = 0u;
static uint8_t  g_big_err_streak  = 0u;
static uint32_t g_slips_issued    = 0u;
static uint32_t g_resyncs_issued  = 0u;

static uint32_t g_dst_ip         = 0u;
static uint16_t g_dst_port       = SS_DEFAULT_PORT;
static char     g_host_str[96];
static char     g_ws_path[48];
static char     g_client_id[32];
static char     g_meta_title[128];
static char     g_meta_artist[128];
static char     g_meta_album[128];

static uint8_t  g_unit_priv[32];
static uint8_t  g_unit_pub[32];
static uint8_t  g_srv_pub[32];
static uint8_t  g_psk[32];
static ss_noise_state_t g_noise;
static ss_kalman_t      g_kalman;

static uint8_t  g_hdr[SS_HDR_MAX];
static uint32_t g_hdr_len  = 0u;
static uint8_t  g_rx[SS_RX_RING_SIZE];
static uint32_t g_rx_head  = 0u;
static uint32_t g_rx_len   = 0u;
static uint8_t  g_frag[SS_FRAME_MAX];
static uint32_t g_frag_len = 0u;
static uint8_t  g_frag_op  = 0u;
static uint8_t  g_pt[SS_PT_MAX];
static char     g_tx_json[SS_TX_MAX];
static uint8_t  g_tx_enc[SS_TX_MAX + 32u];
static uint8_t  g_cdec_hdr[2048];

// -----------------------------------------------------------------------------
// Freestanding Integer & String Helpers (Zero libc / libgcc Calls)
// -----------------------------------------------------------------------------
static uint64_t ss_div_u64(uint64_t num, uint64_t den)
{
    if (den == 0u)
        return 0u;
    uint64_t q = 0u;
    uint64_t r = 0u;
    for (int i = 0; i < 64; i++) {
        uint64_t bit = (num >> 63) & 1u;
        num <<= 1;
        r = (r << 1) | bit;
        q <<= 1;
        if (r >= den) {
            r -= den;
            q |= 1u;
        }
    }
    return q;
}

static int64_t ss_div_s64(int64_t num, int64_t den)
{
    if (den == 0)
        return 0;
    int neg = 0;
    uint64_t u_num, u_den;
    if (num < 0) {
        neg ^= 1;
        u_num = (uint64_t)(-(num + 1)) + 1ULL;
    } else {
        u_num = (uint64_t)num;
    }
    if (den < 0) {
        neg ^= 1;
        u_den = (uint64_t)(-(den + 1)) + 1ULL;
    } else {
        u_den = (uint64_t)den;
    }
    uint64_t uq = ss_div_u64(u_num, u_den);
    return neg ? -(int64_t)uq : (int64_t)uq;
}

static int64_t ss_muldiv_s64(int64_t a, int64_t b, int64_t den)
{
    if (den == 0 || a == 0 || b == 0)
        return 0;
    int neg = 0;
    uint64_t ua, ub, uden;
    if (a < 0)   { neg ^= 1; ua   = (uint64_t)(-(a + 1)) + 1ULL; } else ua   = (uint64_t)a;
    if (b < 0)   { neg ^= 1; ub   = (uint64_t)(-(b + 1)) + 1ULL; } else ub   = (uint64_t)b;
    if (den < 0) { neg ^= 1; uden = (uint64_t)(-(den + 1)) + 1ULL; } else uden = (uint64_t)den;

    uint64_t a0 = (uint32_t)ua, a1 = ua >> 32;
    uint64_t b0 = (uint32_t)ub, b1 = ub >> 32;
    uint64_t p00 = a0 * b0;
    uint64_t p01 = a0 * b1;
    uint64_t p10 = a1 * b0;
    uint64_t p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    uint64_t lo  = (uint32_t)p00 | (mid << 32);
    uint64_t hi  = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);

    uint64_t q = 0ULL, r = 0ULL;
    for (int i = 0; i < 128; i++) {
        uint64_t bit = (hi >> 63) & 1ULL;
        hi = (hi << 1) | (lo >> 63);
        lo <<= 1;
        uint64_t ov = r >> 63;
        r = (r << 1) | bit;
        q <<= 1;
        if (ov || r >= uden) {
            r -= uden;
            q |= 1ULL;
        }
    }
    if (q > 9223372036854775807ULL)
        q = 9223372036854775807ULL;
    return neg ? -(int64_t)q : (int64_t)q;
}

static uint32_t s_len(const char *s)
{
    uint32_t n = 0u;
    while (s && s[n]) n++;
    return n;
}

static int s_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && (*a == *b)) { a++; b++; }
    return (*a == 0 && *b == 0);
}

static int s_eq_n(const char *a, const char *b, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static char lowc(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int s_starts_ci(const char *s, const char *pfx)
{
    while (*pfx) {
        if (lowc(*s++) != lowc(*pfx++))
            return 0;
    }
    return 1;
}

static __attribute__((noinline)) uint32_t app_str(char *dst, uint32_t pos, uint32_t max_len, const char *s)
{
    if (!dst || max_len == 0u || pos >= max_len)
        return pos;
    while (s && *s && pos < (max_len - 1u))
        dst[pos++] = *s++;
    dst[pos] = 0;
    return pos;
}

static uint32_t app_u64(char *dst, uint32_t pos, uint32_t max_len, uint64_t v)
{
    char tmp[24];
    int n = 0;
    if (v == 0u) tmp[n++] = '0';
    while (v > 0u && n < 24) {
        uint64_t q = ss_div_u64(v, 10u);
        uint64_t rem = v - q * 10u;
        tmp[n++] = (char)('0' + (int)rem);
        v = q;
    }
    while (n > 0 && (pos + 1u) < max_len)
        dst[pos++] = tmp[--n];
    if (pos < max_len)
        dst[pos] = 0;
    return pos;
}

static uint32_t app_i32(char *dst, uint32_t pos, uint32_t max_len, int32_t v)
{
    if (v < 0) {
        if (pos + 1u < max_len) dst[pos++] = '-';
        v = -v;
    }
    return app_u64(dst, pos, max_len, (uint64_t)(uint32_t)v);
}

static uint32_t app_hex2(char *dst, uint32_t pos, uint32_t max_len, uint8_t v)
{
    static const char hx[] = "0123456789abcdef";
    if (pos + 2u < max_len) {
        dst[pos++] = hx[(v >> 4) & 0x0Fu];
        dst[pos++] = hx[v & 0x0Fu];
        dst[pos] = 0;
    }
    return pos;
}

static int parse_hex32(const char *s, uint8_t out[32])
{
    if (!s || s_len(s) < 64u)
        return -1;
    for (int i = 0; i < 32; i++) {
        uint8_t hi = 0u, lo = 0u;
        char c1 = lowc(s[2 * i]), c2 = lowc(s[2 * i + 1]);
        if (c1 >= '0' && c1 <= '9') hi = (uint8_t)(c1 - '0');
        else if (c1 >= 'a' && c1 <= 'f') hi = (uint8_t)(c1 - 'a' + 10);
        else return -1;
        if (c2 >= '0' && c2 <= '9') lo = (uint8_t)(c2 - '0');
        else if (c2 >= 'a' && c2 <= 'f') lo = (uint8_t)(c2 - 'a' + 10);
        else return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static uint64_t rd64be(const uint8_t *p)
{
    uint32_t hi = ss_rd32be(p);
    uint32_t lo = ss_rd32be(p + 4u);
    return ((uint64_t)hi << 32) | lo;
}

// -----------------------------------------------------------------------------
// Clean-Room SHA-1 + Base64 (for RFC 6455 Sec-WebSocket-Accept & codec_header)
// -----------------------------------------------------------------------------
static void ss_sha1(const uint8_t *msg, uint32_t len, uint8_t out[20])
{
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu,
             h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    uint8_t blk[128];
    ss_memzero(blk, sizeof(blk));
    uint32_t rem = (len > 119u) ? 119u : len;
    ss_memcpy(blk, msg, rem);
    blk[rem] = 0x80u;
    uint32_t nblks = (rem + 9u <= 64u) ? 1u : 2u;
    uint32_t lp = nblks * 64u - 8u;
    ss_wr32be(blk + lp + 4u, len * 8u);

    for (uint32_t bi = 0u; bi < nblks; bi++) {
        uint32_t w[80];
        const uint8_t *bp = blk + bi * 64u;
        for (int i = 0; i < 16; i++)
            w[i] = ss_rd32be(bp + i * 4);
        for (int i = 16; i < 80; i++)
            w[i] = ss_rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | ((~b) & d);        k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else             { f = b ^ c ^ d;                   k = 0xCA62C1D6u; }
            uint32_t t = ss_rotl32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = ss_rotl32(b, 30); b = a; a = t;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    ss_wr32be(out + 0, h0);
    ss_wr32be(out + 4, h1);
    ss_wr32be(out + 8, h2);
    ss_wr32be(out + 12, h3);
    ss_wr32be(out + 16, h4);
}

static void compute_ws_accept(const char *key, char out[32])
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    static const char b64[]  = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t in[80];
    uint32_t n = 0u;
    while (key && key[n] && n < 40u) {
        in[n] = (uint8_t)key[n];
        n++;
    }
    for (uint32_t i = 0u; guid[i] && n < sizeof(in); i++)
        in[n++] = (uint8_t)guid[i];

    uint8_t dig[20];
    ss_sha1(in, n, dig);

    uint32_t o = 0u;
    for (uint32_t i = 0u; i < 20u; i += 3u) {
        uint32_t v = ((uint32_t)dig[i] << 16) |
                     ((i + 1u < 20u) ? ((uint32_t)dig[i + 1u] << 8) : 0u) |
                     ((i + 2u < 20u) ? (uint32_t)dig[i + 2u] : 0u);
        out[o++] = b64[(v >> 18) & 0x3Fu];
        out[o++] = b64[(v >> 12) & 0x3Fu];
        out[o++] = (i + 1u < 20u) ? b64[(v >> 6) & 0x3Fu] : '=';
        out[o++] = (i + 2u < 20u) ? b64[v & 0x3Fu] : '=';
    }
    out[o] = 0;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static uint32_t b64_decode(const char *in, uint32_t in_len, uint8_t *out, uint32_t max_out)
{
    uint32_t acc = 0u, bits = 0u, o = 0u;
    for (uint32_t i = 0u; i < in_len; i++) {
        if (in[i] == '=') break;
        int v = b64_val(in[i]);
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6u;
        if (bits >= 8u) {
            bits -= 8u;
            if (o < max_out)
                out[o++] = (uint8_t)((acc >> bits) & 0xFFu);
        }
    }
    return o;
}

// -----------------------------------------------------------------------------
// 2D Kalman Filter for Sub-Millisecond Clock Sync (Sendspin Spec Section 9.1)
// -----------------------------------------------------------------------------
static void ss_kalman_init(ss_kalman_t *k)
{
    ss_memzero(k, sizeof(*k));
    k->min_rtt_us = 1000000LL;
}

static void ss_kalman_update_sample(ss_kalman_t *k, int64_t meas_off, int64_t max_err, uint64_t now_us)
{
    if (max_err <= 0)
        max_err = 1;
    int64_t rtt = max_err * 2;
    if (rtt < k->min_rtt_us)
        k->min_rtt_us = rtt;
    else
        k->min_rtt_us += ss_div_s64(rtt - k->min_rtt_us, 32);

    if (k->count > 0u && now_us <= k->last_us)
        return;

    int64_t R = ss_muldiv_s64(max_err, max_err, 4); /* (0.5 * max_error)^2 */
    if (R < 1)
        R = 1;

    if (k->count == 0u) {
        k->offset_us  = meas_off;
        k->drift_ppb  = 0;
        k->last_us    = now_us;
        k->min_rtt_us = rtt;
        k->p00        = R;
        k->p01        = 0;
        k->p11        = 0;
        k->use_drift  = 0u;
        k->count      = 1u;
        return;
    }

    int64_t dt_us = (int64_t)(now_us - k->last_us);
    if (k->count == 1u) {
        int64_t dt_floor = (dt_us < 1000LL) ? 1000LL : dt_us;
        k->drift_ppb = ss_muldiv_s64(meas_off - k->offset_us, 1000000000LL, dt_floor);
        int64_t p_sum = k->p00 + R;
        k->p11 = ss_muldiv_s64(ss_muldiv_s64(p_sum, 1000000000LL, dt_floor), 1000000000LL, dt_floor);
        if (k->p11 < 100LL)
            k->p11 = 100LL;
        if (k->p11 > 100000000000000LL)
            k->p11 = 100000000000000LL;
        k->offset_us = meas_off;
        k->p00       = R;
        k->p01       = 0;
        k->last_us   = now_us;
        k->use_drift = 0u;
        k->count     = 2u;
        return;
    }

    if (dt_us > 60000000LL)
        dt_us = 60000000LL;
    int64_t offset_p = k->offset_us + ss_muldiv_s64(k->drift_ppb, dt_us, 1000000000LL);
    int64_t p01_dt   = ss_muldiv_s64(k->p01, dt_us, 1000000000LL);
    int64_t p11_dt   = ss_muldiv_s64(k->p11, dt_us, 1000000000LL);
    int64_t p11_dt2  = ss_muldiv_s64(p11_dt, dt_us, 1000000000LL);
    int64_t q_dd     = ss_div_s64(dt_us + 5000LL, 10000LL);
    int64_t p00_pred = k->p00 + 2 * p01_dt + p11_dt2;
    int64_t p01_pred = k->p01 + p11_dt;
    int64_t p11_pred = k->p11 + q_dd;

    int64_t innov     = meas_off - offset_p;
    int64_t abs_innov = (innov < 0) ? -innov : innov;
    if (k->count < 100u) {
        k->count++;
    } else if (abs_innov > 3 * max_err) {
        p00_pred *= 4;
        p01_pred *= 4;
        p11_pred *= 4;
    }

    int64_t S = p00_pred + R;
    if (S < 1)
        S = 1;
    int64_t p00_new = p00_pred - ss_muldiv_s64(p00_pred, p00_pred, S);
    int64_t p01_new = p01_pred - ss_muldiv_s64(p00_pred, p01_pred, S);
    int64_t p11_new = p11_pred - ss_muldiv_s64(p01_pred, p01_pred, S);
    if (p00_new < 1LL)
        p00_new = 1LL;
    if (p11_new < 100LL)
        p11_new = 100LL;
    if (p11_new > 100000000000000LL)
        p11_new = 100000000000000LL;

    k->offset_us = offset_p + ss_muldiv_s64(p00_pred, innov, S);
    k->drift_ppb = k->drift_ppb + ss_muldiv_s64(p01_pred, innov, S);
    k->p00       = p00_new;
    k->p01       = p01_new;
    k->p11       = p11_new;
    k->last_us   = now_us;

    int64_t ad = (k->drift_ppb < 0) ? -k->drift_ppb : k->drift_ppb;
    if (ad > 2000000LL)
        ad = 2000000LL;
    k->use_drift = (ad * ad > 4 * k->p11) ? 1u : 0u;
}

#ifdef PMOD_HOST_TEST
static void ss_kalman_update(ss_kalman_t *k, int64_t t1_cli_tx, int64_t t2_srv_rx,
                             int64_t t3_srv_tx, int64_t t4_cli_rx)
{
    int64_t max_err  = ss_div_s64((t4_cli_rx - t1_cli_tx) - (t3_srv_tx - t2_srv_rx), 2);
    int64_t meas_off = ss_div_s64((t2_srv_rx - t1_cli_tx) + (t3_srv_tx - t4_cli_rx), 2);
    ss_kalman_update_sample(k, meas_off, max_err, (uint64_t)t4_cli_rx);
}
#endif

static int64_t ss_kalman_server_to_local(const ss_kalman_t *k, int64_t srv_us)
{
    int64_t d = k->use_drift ? k->drift_ppb : 0;
    if (d == 0)
        return srv_us - k->offset_us;
    int64_t delta = srv_us - k->offset_us - (int64_t)k->last_us;
    return (int64_t)k->last_us + ss_muldiv_s64(delta, 1000000000LL, 1000000000LL + d);
}

// -----------------------------------------------------------------------------
// Lightweight JSON Extraction Helpers
// -----------------------------------------------------------------------------
static int json_find_key(const char *json, uint32_t len, const char *key, uint32_t *val_off)
{
    uint32_t klen = s_len(key);
    for (uint32_t i = 0u; (i + klen + 3u) < len; i++) {
        if (json[i] == '"' && s_eq_n(json + i + 1u, key, klen) && json[i + 1u + klen] == '"') {
            uint32_t j = i + 2u + klen;
            while (j < len && (json[j] == ' ' || json[j] == '\t'))
                j++;
            if (j < len && json[j] == ':') {
                j++;
                while (j < len && (json[j] == ' ' || json[j] == '\t'))
                    j++;
                if (j < len) {
                    *val_off = j;
                    return 0;
                }
            }
        }
    }
    return -1;
}

static int json_get_i64(const char *json, uint32_t len, const char *key, int64_t *out)
{
    uint32_t off = 0u;
    if (json_find_key(json, len, key, &off) != 0)
        return -1;
    int neg = 0;
    if (json[off] == '-') {
        neg = 1;
        off++;
    }
    if (off >= len || json[off] < '0' || json[off] > '9')
        return -1;
    int64_t v = 0;
    while (off < len && json[off] >= '0' && json[off] <= '9') {
        v = v * 10 + (int64_t)(json[off] - '0');
        off++;
    }
    *out = neg ? -v : v;
    return 0;
}

static int json_get_bool(const char *json, uint32_t len, const char *key, int *out)
{
    uint32_t off = 0u;
    if (json_find_key(json, len, key, &off) != 0)
        return -1;
    if (off + 4u <= len && s_eq_n(json + off, "true", 4u)) {
        *out = 1;
        return 0;
    }
    if (off + 5u <= len && s_eq_n(json + off, "false", 5u)) {
        *out = 0;
        return 0;
    }
    return -1;
}

static int json_get_str(const char *json, uint32_t len, const char *key, char *out, uint32_t max_out)
{
    uint32_t off = 0u;
    if (json_find_key(json, len, key, &off) != 0 || json[off] != '"')
        return -1;
    off++;
    uint32_t p = 0u;
    while (off < len && json[off] != '"') {
        char c = json[off++];
        if (c == '\\' && off < len) c = json[off++];
        if (p + 1u < max_out) out[p++] = c;
    }
    if (max_out > 0u) out[p] = 0;
    return (int)p;
}

// -----------------------------------------------------------------------------
// WebSocket Framing & Noise Encrypted Send Helpers
// -----------------------------------------------------------------------------
static void ws_send_raw(int sock, uint8_t opcode, int mask, const uint8_t *pay, uint32_t len)
{
    if (sock < 0 || !g_api || !g_api->net_tcp_send)
        return;
    uint8_t hdr[8];
    uint32_t hlen = 2u;
    hdr[0] = (uint8_t)(0x80u | (opcode & 0x0Fu));
    uint8_t mbit = mask ? 0x80u : 0x00u;
    if (len < 126u) {
        hdr[1] = (uint8_t)(mbit | len);
    } else {
        hdr[1] = (uint8_t)(mbit | 126u);
        hdr[2] = (uint8_t)(len >> 8);
        hdr[3] = (uint8_t)(len & 0xFFu);
        hlen = 4u;
    }
    uint8_t mkey[4] = {0x50u, 0x54u, 0x53u, 0x53u};
    if (mask) {
        uint32_t tu = g_api->time_us ? g_api->time_us() : 0x12345678u;
        ss_wr32le(mkey, tu ^ 0xA55A5AA5u);
        ss_memcpy(hdr + hlen, mkey, 4u);
        hlen += 4u;
    }
    (void)g_api->net_tcp_send(sock, hdr, hlen);
    if (len > 0u && pay) {
        if (!mask) {
            (void)g_api->net_tcp_send(sock, pay, len);
        } else {
            uint8_t tmp[SS_TX_MAX + 64u];
            uint32_t n = (len < sizeof(tmp)) ? len : (uint32_t)sizeof(tmp);
            for (uint32_t i = 0u; i < n; i++)
                tmp[i] = pay[i] ^ mkey[i & 3u];
            (void)g_api->net_tcp_send(sock, tmp, n);
        }
    }
}

static void ss_send_json(const char *json, uint32_t len)
{
    if (g_sock < 0 || len == 0u)
        return;
    int client_mask = (g_conn_mode == SS_MODE_CONNECT);
    if (g_noise_active && g_noise.hs_done) {
        if (len + 1u + 16u > sizeof(g_tx_enc))
            return;
        uint8_t pt[SS_TX_MAX + 1u];
        pt[0] = 0x00u; // Type 0: UTF-8 JSON inside Noise transport
        ss_memcpy(pt + 1u, json, len);
        uint32_t clen = 0u;
        if (ss_noise_encrypt(&g_noise, pt, len + 1u, g_tx_enc, &clen) == 0)
            ws_send_raw(g_sock, 0x02u, client_mask, g_tx_enc, clen);
    } else {
        ws_send_raw(g_sock, 0x01u, client_mask, (const uint8_t *)json, len);
    }
}

static int api_has_img_hooks(void)
{
    return (g_api &&
            g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, art_decode) +
                                          sizeof(g_api->art_decode)) &&
            g_api->image_has && g_api->art_decode) ? 1 : 0;
}

static int api_has_sync_hooks(void)
{
    return (g_api &&
            g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_get_pipeline_frames) +
                                          sizeof(g_api->stream_get_pipeline_frames)) &&
            g_api->stream_set_start_hold &&
            g_api->stream_sync_adjust &&
            g_api->stream_get_pipeline_frames) ? 1 : 0;
}

static int api_has_prep_hook(void)
{
    return (g_api &&
            g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_prepare_audio) +
                                          sizeof(g_api->stream_prepare_audio)) &&
            g_api->stream_prepare_audio) ? 1 : 0;
}

static int api_has_anchor_hooks(void)
{
    return (g_api &&
            g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_get_sync_anchor) +
                                          sizeof(g_api->stream_get_sync_anchor)) &&
            g_api->stream_tag_timestamp &&
            g_api->stream_get_sync_anchor) ? 1 : 0;
}

static int api_has_diag_hook(void)
{
    return (g_api &&
            g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_report_sync_diag) +
                                          sizeof(g_api->stream_report_sync_diag)) &&
            g_api->stream_report_sync_diag) ? 1 : 0;
}

static void ss_push_diag_now(uint32_t ms)
{
    if (!api_has_diag_hook())
        return;
    g_last_diag_ms = ms;
    int32_t half = (g_kalman.drift_ppb >= 0) ? 50 : -50;
    int32_t drift_x10 = (int32_t)ss_div_s64(g_kalman.drift_ppb + half, 100);
    g_api->stream_report_sync_diag((int32_t)g_kalman.count,
                                   g_kalman.offset_us,
                                   drift_x10,
                                   (int32_t)g_kalman.min_rtt_us,
                                   (int32_t)(g_phase_valid ? g_phase_err_us : 0),
                                   g_sync_state,
                                   g_resyncs_issued,
                                   SS_BUFFER_CAPACITY);
}

static uint64_t ss_now_us(void)
{
    if (!g_api)
        return 0ULL;
    return g_api->time_us64 ? g_api->time_us64()
                            : (uint64_t)(g_api->time_us ? g_api->time_us() : 0u);
}

static uint32_t ss_now_ms(void)
{
    return (g_api && g_api->net_now_ms) ? g_api->net_now_ms() : 0u;
}

static uint64_t ss_frames_to_us(uint32_t frames, uint32_t sr)
{
    if (sr == 0u || frames == 0u)
        return 0ULL;
    return ss_div_u64((uint64_t)frames * 1000000ULL, (uint64_t)sr);
}

static int64_t ss_us_to_frames(int64_t us, uint32_t sr)
{
    if (sr == 0u || us == 0)
        return 0;
    int64_t half = (us >= 0) ? 500000LL : -500000LL;
    return ss_div_s64(us * (int64_t)sr + half, 1000000LL);
}

static void ss_enter_standby(void)
{
    g_stream_active  = 0;
    g_sync_state     = SS_SYNC_NONE;
    g_big_err_streak = 0u;
    g_phase_err_us   = 0;
    g_phase_valid    = 0u;
    g_meta_album[0]  = 0;
    if (api_has_sync_hooks())
        g_api->stream_set_start_hold(0);
    if (g_api && g_api->stream_reset)
        g_api->stream_reset("sendspin", g_host_str[0] ? g_host_str : "Sendspin");
    ss_push_diag_now(ss_now_ms());
}

static const char *preferred_art_fmt(void)
{
    if (!api_has_img_hooks())
        return 0;
    if (g_api->image_has("jpeg"))
        return "jpeg";
    if (g_api->image_has("png"))
        return "png";
    return 0;
}

static void sendspin_clear_art(void)
{
    if (g_api &&
        g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, art_decode) +
                                      sizeof(g_api->art_decode)) &&
        g_api->art_decode) {
        (void)g_api->art_decode(0, 0u);
    }
}

static int json_clear_targets_role(const char *msg, uint32_t len, const char *role)
{
    uint32_t off = 0u;
    if (json_find_key(msg, len, "roles", &off) != 0)
        return 1;
    uint32_t rlen = s_len(role);
    for (uint32_t i = off; i + rlen + 2u <= len; i++) {
        if (msg[i] == '"' && s_eq_n(msg + i + 1u, role, rlen) && msg[i + 1u + rlen] == '"')
            return 1;
        if (msg[i] == ']')
            break;
    }
    return 0;
}

static void send_client_hello(void)
{
    const char *dname   = pmod_api_dev_name(g_api);
    const char *art_fmt = preferred_art_fmt();
    uint32_t p = 0u;
    p = app_str(g_tx_json, p, sizeof(g_tx_json), "{\"type\":\"client/hello\",\"payload\":{");
    p = app_str(g_tx_json, p, sizeof(g_tx_json), "\"client_id\":\"");
    p = app_str(g_tx_json, p, sizeof(g_tx_json), g_client_id);
    p = app_str(g_tx_json, p, sizeof(g_tx_json), "\",\"name\":\"");
    for (uint32_t i = 0u; dname[i] && p + 3u < sizeof(g_tx_json); i++) {
        char ch = dname[i];
        if ((uint8_t)ch < 0x20u) continue;
        if (ch == '"' || ch == '\\')
            g_tx_json[p++] = '\\';
        g_tx_json[p++] = ch;
    }
    p = app_str(g_tx_json, p, sizeof(g_tx_json), "\",\"version\":1,");
    p = app_str(g_tx_json, p, sizeof(g_tx_json),
                "\"device_info\":{\"product_name\":\"PanoTune\",\"manufacturer\":\"David Kuder\",\"software_version\":\"1.0\"},");
    p = app_str(g_tx_json, p, sizeof(g_tx_json),
                "\"supported_roles\":[\"player@v1\",\"metadata@v1\",\"controller@v1\"");
    if (art_fmt)
        p = app_str(g_tx_json, p, sizeof(g_tx_json), ",\"artwork@v1\"");
    p = app_str(g_tx_json, p, sizeof(g_tx_json), "],\"player@v1_support\":{\"supported_formats\":[");
    p = app_str(g_tx_json, p, sizeof(g_tx_json),
                "{\"codec\":\"pcm\",\"channels\":2,\"sample_rate\":48000,\"bit_depth\":16},");
    p = app_str(g_tx_json, p, sizeof(g_tx_json),
                "{\"codec\":\"pcm\",\"channels\":2,\"sample_rate\":44100,\"bit_depth\":16}");
    if (!g_api || !g_api->codec_has || g_api->codec_has("flac")) {
        p = app_str(g_tx_json, p, sizeof(g_tx_json),
                    ",{\"codec\":\"flac\",\"channels\":2,\"sample_rate\":48000,\"bit_depth\":16},");
        p = app_str(g_tx_json, p, sizeof(g_tx_json),
                    "{\"codec\":\"flac\",\"channels\":2,\"sample_rate\":44100,\"bit_depth\":16}");
    }
    p = app_str(g_tx_json, p, sizeof(g_tx_json),
                "],\"buffer_capacity\":196608,\"supported_commands\":[\"volume\",\"mute\"]}");
    if (art_fmt) {
        p = app_str(g_tx_json, p, sizeof(g_tx_json),
                    ",\"artwork@v1_support\":{\"channels\":[{\"source\":\"album\",\"format\":\"");
        p = app_str(g_tx_json, p, sizeof(g_tx_json), art_fmt);
        p = app_str(g_tx_json, p, sizeof(g_tx_json),
                    "\",\"media_width\":256,\"media_height\":256}]}");
    }
    p = app_str(g_tx_json, p, sizeof(g_tx_json), "}}");
    ss_send_json(g_tx_json, p);
    g_hello_sent = 1;
}

static void send_client_time(void)
{
    uint64_t t = g_api->time_us64 ? g_api->time_us64()
                                   : (uint64_t)(g_api->time_us ? g_api->time_us() : 0u);
    uint32_t p = 0u;
    p = app_str(g_tx_json, p, sizeof(g_tx_json),
                "{\"type\":\"client/time\",\"payload\":{\"client_transmitted\":");
    p = app_u64(g_tx_json, p, sizeof(g_tx_json), t);
    p = app_str(g_tx_json, p, sizeof(g_tx_json), "}}");
    ss_send_json(g_tx_json, p);
}

static void send_client_state(int vol, int muted)
{
    const char *art_fmt = preferred_art_fmt();
    uint32_t p = 0u;
    p = app_str(g_tx_json, p, sizeof(g_tx_json),
                "{\"type\":\"client/state\",\"payload\":{\"available\":true,\"player\":{\"state\":\"synchronized\",\"volume\":");
    p = app_i32(g_tx_json, p, sizeof(g_tx_json), vol);
    p = app_str(g_tx_json, p, sizeof(g_tx_json), ",\"muted\":");
    p = app_str(g_tx_json, p, sizeof(g_tx_json), muted ? "true" : "false");
    p = app_str(g_tx_json, p, sizeof(g_tx_json), ",\"output_delay_ms\":");
    p = app_i32(g_tx_json, p, sizeof(g_tx_json), g_output_delay_ms);
    p = app_str(g_tx_json, p, sizeof(g_tx_json),
                ",\"required_lead_time_ms\":80,\"min_buffer_ms\":50,\"supported_commands\":[\"volume\",\"mute\",\"set_output_delay\"]}");
    if (art_fmt) {
        p = app_str(g_tx_json, p, sizeof(g_tx_json),
                    ",\"artwork\":{\"channels\":[{\"source\":\"album\",\"format\":\"");
        p = app_str(g_tx_json, p, sizeof(g_tx_json), art_fmt);
        p = app_str(g_tx_json, p, sizeof(g_tx_json), "\",\"width\":256,\"height\":256}]}");
    }
    p = app_str(g_tx_json, p, sizeof(g_tx_json), "}}");
    ss_send_json(g_tx_json, p);
}

static void emit_current_client_state(void)
{
    if (g_api && g_api->player_get_info) {
        pmod_player_info_t info;
        if (g_api->player_get_info(&info) == 0) {
            send_client_state((int)info.vol, info.mute ? 1 : 0);
            return;
        }
    }
    send_client_state(75, 0);
}

static void start_time_burst(uint32_t ms)
{
    g_time_burst_rem  = SS_TIME_BURST_CNT;
    g_burst_has_best  = 0u;
    g_burst_best_err  = 0;
    g_burst_best_meas = 0;
    g_burst_best_t4   = 0ULL;
    g_time_inflight   = 1u;
    g_last_time_ms    = ms;
    send_client_time();
}

// -----------------------------------------------------------------------------
// Sendspin Application Handlers (JSON & Binary Audio Chunks)
// -----------------------------------------------------------------------------
static void handle_sendspin_json(const char *msg, uint32_t len)
{
    char mtype[32];
    mtype[0] = 0;
    if (json_get_str(msg, len, "type", mtype, sizeof(mtype)) < 0)
        return;

    if (s_eq(mtype, "server/hello")) {
        g_server_hello = 1;
        if (g_api->log_puts)
            g_api->log_puts("SENDSPIN HELLO OK\n");
        start_time_burst(ss_now_ms());
        return;
    }

    if (s_eq(mtype, "server/activate")) {
        if (g_kalman.count >= 1u) {
            emit_current_client_state();
            g_initial_state_sent = 1;
        }
        return;
    }

    if (s_eq(mtype, "server/time")) {
        int64_t t1 = 0, t2 = 0, t3 = 0;
        if (json_get_i64(msg, len, "client_transmitted", &t1) == 0 &&
            json_get_i64(msg, len, "server_received", &t2) == 0 &&
            json_get_i64(msg, len, "server_transmitted", &t3) == 0) {
            uint64_t t4  = ss_now_us();
            uint32_t now = ss_now_ms();
            int64_t rtt      = (int64_t)t4 - t1 - (t3 - t2);
            int64_t max_err  = ss_div_s64(rtt, 2);
            int64_t meas_off = ss_div_s64((t2 - t1) + (t3 - (int64_t)t4), 2);
            g_time_inflight = 0u;
            if (!g_burst_has_best ||
                (max_err > 0 && (g_burst_best_err <= 0 || max_err < g_burst_best_err))) {
                g_burst_has_best  = 1u;
                g_burst_best_err  = max_err;
                g_burst_best_meas = meas_off;
                g_burst_best_t4   = t4;
            }
            if (g_time_burst_rem > 0u)
                g_time_burst_rem--;
            if (g_time_burst_rem > 0u) {
                g_time_inflight = 1u;
                g_last_time_ms  = now;
                send_client_time();
            } else {
                if (g_burst_has_best) {
                    ss_kalman_update_sample(&g_kalman, g_burst_best_meas, g_burst_best_err, g_burst_best_t4);
                    g_burst_has_best = 0u;
                    if (!g_initial_state_sent && g_kalman.count >= 1u) {
                        emit_current_client_state();
                        g_initial_state_sent = 1;
                    }
                    ss_push_diag_now(now);
                }
                g_next_burst_ms = now + ((g_kalman.count < 4u) ? 1000u : 5000u);
            }
        }
        return;
    }

    if (s_eq(mtype, "stream/start")) {
        char codec[16] = "pcm";
        int64_t sr = 48000, ch = 2, bits = 16;
        (void)json_get_str(msg, len, "codec", codec, sizeof(codec));
        (void)json_get_i64(msg, len, "sample_rate", &sr);
        (void)json_get_i64(msg, len, "channels", &ch);
        (void)json_get_i64(msg, len, "bit_depth", &bits);
        g_sr   = (sr > 0) ? (uint32_t)sr : 48000u;
        g_ch   = (ch == 1) ? 1u : 2u;
        g_bits = (bits == 24) ? 24u : 16u;
        g_codec_is_pcm   = s_eq(codec, "flac") ? 0 : 1;
        g_stream_active  = 1;
        g_big_err_streak = 0u;
        g_phase_err_us   = 0;
        g_phase_valid    = 0u;
        g_sync_state     = api_has_sync_hooks() ? SS_SYNC_WAIT_FIRST : SS_SYNC_LOCKED;

        if (g_api->stream_reset)
            g_api->stream_reset("sendspin", g_host_str[0] ? g_host_str : "Sendspin");
        if (g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_set_artist) + sizeof(void *)) &&
            g_api->stream_set_artist)
            g_api->stream_set_artist(g_meta_artist);
        if (g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_set_album) + sizeof(void *)) &&
            g_api->stream_set_album)
            g_api->stream_set_album(g_meta_album);
        if (g_api->stream_set_title)
            g_api->stream_set_title(g_meta_title[0] ? g_meta_title : "Sendspin Multi-Room");
        if (g_api->stream_set_hint) {
            int ctype = g_codec_is_pcm ? 1 /* PCM */ : 3 /* FLAC */;
            g_api->stream_set_hint(ctype, g_sr, g_bits, g_ch, 0u);
        }
        if (api_has_prep_hook())
            g_api->stream_prepare_audio(g_sr);
        if (api_has_sync_hooks())
            g_api->stream_set_start_hold(1);
        char chdr_b64[1024];
        int bl = json_get_str(msg, len, "codec_header", chdr_b64, sizeof(chdr_b64));
        if (bl > 0 && g_api->stream_push_bytes) {
            uint32_t dlen = b64_decode(chdr_b64, (uint32_t)bl, g_cdec_hdr, sizeof(g_cdec_hdr));
            if (dlen > 0u)
                (void)g_api->stream_push_bytes(g_cdec_hdr, dlen);
        }
        ss_push_diag_now(ss_now_ms());
        return;
    }

    if (s_eq(mtype, "stream/end")) {
        ss_enter_standby();
        sendspin_clear_art();
        return;
    }

    if (s_eq(mtype, "stream/clear")) {
        if (json_clear_targets_role(msg, len, "player"))
            ss_enter_standby();
        if (json_clear_targets_role(msg, len, "artwork"))
            sendspin_clear_art();
        return;
    }

    if (s_eq(mtype, "server/command")) {
        int64_t vol = -1, od = -1;
        int muted = -1;
        if (json_get_i64(msg, len, "volume", &vol) == 0) {
            if (vol < 0) vol = 0;
            if (vol > 100) vol = 100;
            if (g_api->wm8750_set_volume)
                (void)g_api->wm8750_set_volume((uint8_t)vol);
        }
        if (json_get_bool(msg, len, "mute", &muted) == 0 ||
            json_get_bool(msg, len, "muted", &muted) == 0) {
            if (g_api->wm8750_set_mute)
                (void)g_api->wm8750_set_mute(muted ? 1 : 0);
        }
        if (json_get_i64(msg, len, "output_delay_ms", &od) == 0 ||
            json_get_i64(msg, len, "static_delay_ms", &od) == 0) {
            if (od < 0) od = 0;
            if (od > 5000) od = 5000;
            g_output_delay_ms = (int32_t)od;
        }
        if (g_initial_state_sent || g_kalman.count >= 1u) {
            emit_current_client_state();
            g_initial_state_sent = 1;
        }
        return;
    }

    if (s_eq(mtype, "server/state")) {
        char title[128];
        char artist[128];
        char album[128];
        title[0] = 0;
        artist[0] = 0;
        album[0] = 0;
        if (json_get_str(msg, len, "artist", artist, sizeof(artist)) > 0) {
            (void)app_str(g_meta_artist, 0u, sizeof(g_meta_artist), artist);
            if (g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_set_artist) + sizeof(void *)) &&
                g_api->stream_set_artist)
                g_api->stream_set_artist(g_meta_artist);
        }
        if (json_get_str(msg, len, "album", album, sizeof(album)) >= 0) {
            (void)app_str(g_meta_album, 0u, sizeof(g_meta_album), album);
            if (g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, stream_set_album) + sizeof(void *)) &&
                g_api->stream_set_album)
                g_api->stream_set_album(g_meta_album);
        }
        if (json_get_str(msg, len, "title", title, sizeof(title)) > 0) {
            (void)app_str(g_meta_title, 0u, sizeof(g_meta_title), title);
            if (g_api->stream_set_title)
                g_api->stream_set_title(g_meta_title);
        }
    }
}

static void handle_artwork_chunk(const uint8_t *pay, uint32_t len)
{
    if (len < 9u || !api_has_img_hooks())
        return;
    (void)g_api->art_decode((len > 9u) ? (pay + 9u) : 0, len - 9u);
}

static void ss_record_phase_err(int64_t err, uint32_t ms)
{
    int64_t abs_err = (err < 0) ? -err : err;
    int     has_sync = api_has_sync_hooks();
    if (has_sync && abs_err > SS_HARD_ERR_US) {
        if ((uint32_t)(ms - g_last_err_chk_ms) >= 10u || g_big_err_streak == 0u) {
            g_last_err_chk_ms = ms;
            g_big_err_streak++;
            if (g_big_err_streak >= 2u) {
                int64_t delta = ss_us_to_frames(-err, g_sr);
                if (delta > SS_COARSE_MAX_FRM)  delta = SS_COARSE_MAX_FRM;
                if (delta < -SS_COARSE_MAX_FRM) delta = -SS_COARSE_MAX_FRM;
                if (delta != 0) {
                    g_api->stream_sync_adjust((int32_t)delta);
                    g_resyncs_issued++;
                }
                g_big_err_streak = 0u;
                g_phase_err_us   = 0;
                g_phase_valid    = 0u;
                ss_push_diag_now(ms);
            }
        }
        return;
    }

    g_big_err_streak = 0u;
    if (!g_phase_valid) {
        g_phase_err_us = err;
        g_phase_valid  = 1u;
    } else {
        int64_t diff = err - g_phase_err_us;
        if (diff > 10000LL || diff < -10000LL)
            g_phase_err_us = err;
        else
            g_phase_err_us = (g_phase_err_us * 3 + err) >> 2;
    }
}

static void ss_service_sync(uint32_t ms)
{
    if (!g_stream_active || g_sync_state != SS_SYNC_LOCKED || g_kalman.count == 0u || g_sr == 0u)
        return;

    if (api_has_anchor_hooks()) {
        int64_t  anc_srv_ts  = 0;
        uint64_t anc_play_us = 0ULL;
        if (g_api->stream_get_sync_anchor(&anc_srv_ts, &anc_play_us) == 1) {
            int64_t target_loc = ss_kalman_server_to_local(&g_kalman, anc_srv_ts);
            ss_record_phase_err((int64_t)anc_play_us - target_loc, ms);
        }
    }

    if (g_phase_valid && g_api->audio_dma_slip) {
        int64_t abs_err = (g_phase_err_us < 0) ? -g_phase_err_us : g_phase_err_us;
        if (abs_err >= 100LL) {
            uint32_t cadence_ms = 150u;
            if (abs_err >= 5000LL)      cadence_ms = 6u;
            else if (abs_err >= 1000LL) cadence_ms = 15u;
            else if (abs_err >= 250LL)  cadence_ms = 50u;
            if ((uint32_t)(ms - g_last_slip_ms) >= cadence_ms) {
                g_last_slip_ms = ms;
                int64_t step_us = (int64_t)ss_div_u64(1000000ULL, (uint64_t)g_sr);
                if (step_us < 10LL) step_us = 10LL;
                if (g_phase_err_us > 0) {
                    (void)g_api->audio_dma_slip(-1); /* Late -> drop 1 sample */
                    g_phase_err_us -= step_us;
                } else {
                    (void)g_api->audio_dma_slip(+1); /* Early -> insert 1 sample */
                    g_phase_err_us += step_us;
                }
                g_slips_issued++;
            }
        }
    }

    if ((uint32_t)(ms - g_last_diag_ms) >= 100u)
        ss_push_diag_now(ms);
}

static void maybe_release_startup_hold(uint64_t now_u, uint32_t ms)
{
    if (g_sync_state != SS_SYNC_HOLD || !api_has_sync_hooks())
        return;

    uint32_t held_ms = (uint32_t)(ms - g_hold_start_ms);
    if (g_kalman.count == 0u) {
        if (held_ms < 500u)
            return;
        g_api->stream_set_start_hold(0);
        g_sync_state     = SS_SYNC_LOCKED;
        g_last_slip_ms   = ms;
        g_big_err_streak = 0u;
        ss_push_diag_now(ms);
        return;
    }

    int64_t target_loc = ss_kalman_server_to_local(&g_kalman, g_first_srv_ts);
    int64_t lead_us    = target_loc - (int64_t)now_u;
    uint32_t in_free   = g_api->stream_in_free ? g_api->stream_in_free() : 262144u;
    if (lead_us > SS_HOLD_WINDOW_US && in_free >= 16384u)
        return;

    int64_t delta_frames = ss_us_to_frames(lead_us, g_sr);
    if (delta_frames != 0)
        g_api->stream_sync_adjust((int32_t)delta_frames);
    g_api->stream_set_start_hold(0);
    g_sync_state     = SS_SYNC_LOCKED;
    g_last_slip_ms   = ms;
    g_big_err_streak = 0u;
    g_phase_valid    = 0u;
    ss_push_diag_now(ms);
}

static void handle_audio_chunk(const uint8_t *pay, uint32_t len)
{
    if (len < 9u || !g_stream_active)
        return;
    int64_t raw_srv_ts = (int64_t)rd64be(pay + 1u);
    int64_t eff_srv_ts = raw_srv_ts - (int64_t)g_output_delay_ms * 1000LL;
    const uint8_t *audio = pay + 9u;
    uint32_t alen = len - 9u;

    uint64_t now_u = ss_now_us();
    uint32_t ms    = ss_now_ms();
    int      has_sync   = api_has_sync_hooks();
    int      has_anchor = api_has_anchor_hooks();

    if ((g_sync_state == SS_SYNC_WAIT_FIRST || g_sync_state == SS_SYNC_HOLD) &&
        g_codec_is_pcm && g_kalman.count > 0u && g_sr > 0u) {
        int64_t  target_loc = ss_kalman_server_to_local(&g_kalman, eff_srv_ts);
        uint32_t bps        = (g_bits == 24u) ? 3u : 2u;
        uint32_t bpf        = bps * (g_ch ? g_ch : 2u);
        uint32_t cfrm       = (bpf > 0u) ? (alen / bpf) : 0u;
        int64_t  dur_us     = (int64_t)ss_frames_to_us(cfrm, g_sr);
        if (target_loc + dur_us <= (int64_t)now_u)
            return;
    }

    uint32_t pipe_frames = 0u;
    if (!has_anchor) {
        if (has_sync)
            pipe_frames = g_api->stream_get_pipeline_frames();
        else if (g_api->stream_get_dma_fill)
            pipe_frames = g_api->stream_get_dma_fill() >> 2;
    }

    if (has_anchor && alen > 0u)
        g_api->stream_tag_timestamp(eff_srv_ts);
    if (g_api->stream_push_bytes && alen > 0u)
        (void)g_api->stream_push_bytes(audio, alen);

    if (g_sync_state == SS_SYNC_WAIT_FIRST) {
        g_first_srv_ts  = eff_srv_ts;
        g_hold_start_ms = ms;
        g_sync_state    = SS_SYNC_HOLD;
    }
    if (g_sync_state == SS_SYNC_HOLD) {
        maybe_release_startup_hold(now_u, ms);
        return;
    }

    if (g_kalman.count > 0u && g_sr > 0u) {
        if (!has_anchor) {
            if (g_api->audio_dma_slip || has_sync) {
                int64_t target_loc   = ss_kalman_server_to_local(&g_kalman, eff_srv_ts);
                int64_t buf_us       = (int64_t)ss_frames_to_us(pipe_frames, g_sr);
                int64_t pred_play_us = (int64_t)now_u + buf_us;
                ss_record_phase_err(pred_play_us - target_loc, ms);
            }
        }
        ss_service_sync(ms);
    }
}

static void handle_ws_frame_payload(uint8_t opcode, const uint8_t *pay, uint32_t plen)
{
    if (opcode == 0x08u) { // Close
        if (g_api->net_tcp_close)
            g_api->net_tcp_close(g_sock);
        g_sock = -1;
        return;
    }
    if (opcode == 0x09u) { // Ping -> Pong
        ws_send_raw(g_sock, 0x0Au, (g_conn_mode == SS_MODE_CONNECT), pay, plen);
        return;
    }
    if (opcode == 0x01u) { // Plaintext JSON frame
        handle_sendspin_json((const char *)pay, plen);
        return;
    }
    if (opcode == 0x02u) {
        if (!g_hello_sent && plen == 48u && !g_noise.hs_done) {
            /* Noise KKpsk2 msg1 arrived right after WS upgrade -> Responder handshake */
            if (!g_noise_cfg) {
                /* Default fallback zero PSK / peer if not pre-paired via /api/stream/sendspin */
                ss_memzero(g_psk, 32u);
            }
            ss_noise_init(&g_noise, 0, 0, 0u, g_unit_priv, g_srv_pub, g_psk);
            uint32_t pt_len = 0u;
            if (ss_noise_read_msg1(&g_noise, pay, plen, g_pt, &pt_len) == 0) {
                uint8_t e_priv[32], msg2[64];
                uint32_t tu = g_api->time_us ? g_api->time_us() : 0x55AA3311u;
                uint8_t seed[36];
                ss_memcpy(seed, g_unit_priv, 32u);
                ss_wr32le(seed + 32u, tu);
                ss_sha256(seed, 36u, e_priv);
                e_priv[0] &= 248u; e_priv[31] &= 127u; e_priv[31] |= 64u;
                uint32_t m2_len = 0u;
                ss_noise_write_msg2(&g_noise, e_priv, 0, 0u, msg2, &m2_len);
                g_noise_active = 1;
                ws_send_raw(g_sock, 0x02u, (g_conn_mode == SS_MODE_CONNECT), msg2, m2_len);
                send_client_hello();
            } else {
                if (g_api->net_tcp_close)
                    g_api->net_tcp_close(g_sock);
                g_sock = -1;
            }
            return;
        }

        if (g_noise_active && g_noise.hs_done) {
            if (plen < 16u || (plen - 16u) > sizeof(g_pt))
                return;
            uint32_t pt_len = 0u;
            if (ss_noise_decrypt(&g_noise, pay, plen, g_pt, &pt_len) != 0 || pt_len == 0u)
                return;
            if (g_pt[0] == 0x00u && pt_len > 1u)
                handle_sendspin_json((const char *)(g_pt + 1u), pt_len - 1u);
            else if (g_pt[0] == '{')
                handle_sendspin_json((const char *)g_pt, pt_len);
            else if (g_pt[0] == 0x04u)
                handle_audio_chunk(g_pt, pt_len);
            else if (g_pt[0] == 0x08u)
                handle_artwork_chunk(g_pt, pt_len);
        } else {
            if (plen >= 1u && pay[0] == 0x04u)
                handle_audio_chunk(pay, plen);
            else if (plen >= 1u && pay[0] == 0x08u)
                handle_artwork_chunk(pay, plen);
            else if (plen >= 1u && pay[0] == '{')
                handle_sendspin_json((const char *)pay, plen);
        }
    }
}

// -----------------------------------------------------------------------------
// TCP Connection Accept, HTTP/WS Upgrade & Frame Pump
// -----------------------------------------------------------------------------
static void ss_copy_fast(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    if (n >= 16u) {
        while (((uintptr_t)dst & 3u) != 0u) {
            *dst++ = *src++;
            n--;
        }
        typedef uint32_t __attribute__((may_alias)) ss_u32_a_t;
        ss_u32_a_t *dw = (ss_u32_a_t *)dst;
        uint32_t s_off = (uint32_t)((uintptr_t)src & 3u);
        if (s_off == 0u) {
            const ss_u32_a_t *sw = (const ss_u32_a_t *)src;
            while (n >= 4u) {
                *dw++ = *sw++;
                n -= 4u;
            }
            src = (const uint8_t *)sw;
        } else {
            uint32_t lead = 4u - s_off;
            uint32_t w0 = 0u;
            for (uint32_t k = 0u; k < lead; k++)
                w0 |= ((uint32_t)src[k]) << ((s_off + k) * 8u);
            const ss_u32_a_t *sw = (const ss_u32_a_t *)(src + lead);
            uint32_t sbits = s_off * 8u;
            uint32_t lbits = 32u - sbits;
            while (n >= 8u) {
                uint32_t w1 = *sw++;
                *dw++ = (w0 >> sbits) | (w1 << lbits);
                w0 = w1;
                src += 4u;
                n -= 4u;
            }
        }
        dst = (uint8_t *)dw;
    }
    while (n > 0u) {
        *dst++ = *src++;
        n--;
    }
}

static inline uint8_t rx_peek(uint32_t off)
{
    return g_rx[(g_rx_head + off) & SS_RX_RING_MASK];
}

static void rx_copy_out(uint8_t *dst, uint32_t off, uint32_t n)
{
    if (n == 0u)
        return;
    uint32_t pos   = (g_rx_head + off) & SS_RX_RING_MASK;
    uint32_t first = SS_RX_RING_SIZE - pos;
    if (first > n)
        first = n;
    ss_copy_fast(dst, g_rx + pos, first);
    if (n > first)
        ss_copy_fast(dst + first, g_rx, n - first);
}

static void reset_conn_state(void)
{
    g_hdr_len            = 0u;
    g_rx_head            = 0u;
    g_rx_len             = 0u;
    g_frag_len           = 0u;
    g_frag_op            = 0u;
    g_noise_active       = 0;
    g_hello_sent         = 0;
    g_server_hello       = 0;
    g_initial_state_sent = 0;
    g_sync_state         = SS_SYNC_NONE;
    g_big_err_streak     = 0u;
    g_phase_err_us       = 0;
    g_phase_valid        = 0u;
    g_time_burst_rem     = 0u;
    g_time_inflight      = 0u;
    g_burst_has_best     = 0u;
    g_last_time_ms       = 0u;
    g_next_burst_ms      = 0u;
    g_last_slip_ms       = 0u;
    g_last_err_chk_ms    = 0u;
    g_last_diag_ms       = 0u;
    g_meta_title[0]      = 0;
    ss_memzero(&g_noise, sizeof(g_noise));
    ss_kalman_init(&g_kalman);
    ss_push_diag_now(0u);
}

static void on_ws_accept(int sock_id, void *ctx)
{
    (void)ctx;
    if (g_sock >= 0 && g_api && g_api->net_tcp_close)
        g_api->net_tcp_close(g_sock);
    g_sock      = sock_id;
    g_conn_mode = SS_MODE_LISTEN;
    g_phase     = SS_PHASE_HTTP_REQ;
    reset_conn_state();
}

static int find_hdr_end(const uint8_t *b, uint32_t len)
{
    for (uint32_t i = 0u; i + 3u < len; i++) {
        if (b[i] == '\r' && b[i + 1u] == '\n' && b[i + 2u] == '\r' && b[i + 3u] == '\n')
            return (int)(i + 4u);
    }
    return -1;
}

static int extract_ws_key(const char *hdr, uint32_t len, char *key_out, uint32_t max_out)
{
    for (uint32_t i = 0u; i < len; i++) {
        if ((i == 0u || hdr[i - 1u] == '\n') && (i + 18u) < len &&
            s_starts_ci(hdr + i, "sec-websocket-key:")) {
            uint32_t j = i + 18u;
            while (j < len && (hdr[j] == ' ' || hdr[j] == '\t')) j++;
            uint32_t p = 0u;
            while (j < len && hdr[j] != '\r' && hdr[j] != '\n') {
                if (p + 1u < max_out) key_out[p++] = hdr[j];
                j++;
            }
            if (max_out > 0u) key_out[p] = 0;
            return (p > 0u) ? 0 : -1;
        }
    }
    return -1;
}

static void pump_http_req(void)
{
    while (g_hdr_len < sizeof(g_hdr) - 1u && g_api->net_tcp_avail(g_sock) > 0u) {
        int n = g_api->net_tcp_recv(g_sock, g_hdr + g_hdr_len, sizeof(g_hdr) - 1u - g_hdr_len);
        if (n <= 0) break;
        g_hdr_len += (uint32_t)n;
        g_hdr[g_hdr_len] = 0;
    }
    int hend = find_hdr_end(g_hdr, g_hdr_len);
    if (hend < 0)
        return;

    char key[48], acc[32];
    key[0] = 0; acc[0] = 0;
    if (extract_ws_key((const char *)g_hdr, (uint32_t)hend, key, sizeof(key)) != 0) {
        static const char bad[] = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n";
        (void)g_api->net_tcp_send(g_sock, bad, (uint32_t)(sizeof(bad) - 1u));
        g_api->net_tcp_close(g_sock);
        g_sock = -1;
        return;
    }
    compute_ws_accept(key, acc);
    char rsp[256];
    uint32_t p = 0u;
    p = app_str(rsp, p, sizeof(rsp),
                "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ");
    p = app_str(rsp, p, sizeof(rsp), acc);
    p = app_str(rsp, p, sizeof(rsp), "\r\n\r\n");
    (void)g_api->net_tcp_send(g_sock, rsp, p);

    uint32_t rem = g_hdr_len - (uint32_t)hend;
    ss_copy_fast(g_rx, g_hdr + (uint32_t)hend, rem);
    g_rx_head = 0u;
    g_rx_len  = rem;
    g_phase   = SS_PHASE_WS_OPEN;
    if (!g_noise_cfg && !g_hello_sent)
        send_client_hello();
}

static void pump_http_rsp(void)
{
    while (g_hdr_len < sizeof(g_hdr) - 1u && g_api->net_tcp_avail(g_sock) > 0u) {
        int n = g_api->net_tcp_recv(g_sock, g_hdr + g_hdr_len, sizeof(g_hdr) - 1u - g_hdr_len);
        if (n <= 0) break;
        g_hdr_len += (uint32_t)n;
        g_hdr[g_hdr_len] = 0;
    }
    int hend = find_hdr_end(g_hdr, g_hdr_len);
    if (hend < 0)
        return;
    if (!s_starts_ci((const char *)g_hdr, "HTTP/1.1 101")) {
        g_api->net_tcp_close(g_sock);
        g_sock = -1;
        return;
    }
    uint32_t rem = g_hdr_len - (uint32_t)hend;
    ss_copy_fast(g_rx, g_hdr + (uint32_t)hend, rem);
    g_rx_head = 0u;
    g_rx_len  = rem;
    g_phase   = SS_PHASE_WS_OPEN;
    if (!g_noise_cfg && !g_hello_sent)
        send_client_hello();
}

static void rx_pull_bounded(uint32_t max_pull)
{
    uint32_t pulled = 0u;
    while (pulled < max_pull && g_rx_len < SS_RX_RING_SIZE && g_api->net_tcp_avail(g_sock) > 0u) {
        uint32_t wr_pos  = (g_rx_head + g_rx_len) & SS_RX_RING_MASK;
        uint32_t free_sp = SS_RX_RING_SIZE - g_rx_len;
        uint32_t contig  = SS_RX_RING_SIZE - wr_pos;
        uint32_t want    = max_pull - pulled;
        if (want > free_sp) want = free_sp;
        if (want > contig)  want = contig;
        int n = g_api->net_tcp_recv(g_sock, g_rx + wr_pos, want);
        if (n <= 0)
            break;
        g_rx_len += (uint32_t)n;
        pulled   += (uint32_t)n;
    }
}

static void unmask_buf(uint8_t *buf, uint32_t plen, const uint8_t mk[4])
{
    uint32_t i = 0u;
    if (plen >= 16u) {
        while (i < plen && (((uintptr_t)(buf + i) & 3u) != 0u)) {
            buf[i] ^= mk[i & 3u];
            i++;
        }
        uint32_t m32 = (uint32_t)mk[i & 3u] |
                       ((uint32_t)mk[(i + 1u) & 3u] << 8) |
                       ((uint32_t)mk[(i + 2u) & 3u] << 16) |
                       ((uint32_t)mk[(i + 3u) & 3u] << 24);
        typedef uint32_t __attribute__((may_alias)) ss_u32_a_t;
        ss_u32_a_t *dw = (ss_u32_a_t *)(buf + i);
        uint32_t rem = plen - i;
        while (rem >= 4u) {
            *dw++ ^= m32;
            i += 4u;
            rem -= 4u;
        }
    }
    for (; i < plen; i++)
        buf[i] ^= mk[i & 3u];
}

static void pump_ws_rx(void)
{
    if (g_sock < 0)
        return;
    for (int f = 0; f < 8 && g_sock >= 0; f++) {
        if (g_rx_len == 0u)
            g_rx_head = 0u;
        if (g_rx_len < 14u)
            rx_pull_bounded(16384u);
        if (g_rx_len < 2u)
            return;

        uint8_t  b0     = rx_peek(0u);
        uint8_t  b1     = rx_peek(1u);
        int      fin    = (b0 & 0x80u) != 0u;
        uint8_t  opcode = b0 & 0x0Fu;
        int      masked = (b1 & 0x80u) != 0u;
        uint32_t plen   = b1 & 0x7Fu;
        uint32_t hlen   = 2u;
        if (plen == 126u) {
            if (g_rx_len < 4u) return;
            plen = ((uint32_t)rx_peek(2u) << 8) | rx_peek(3u);
            hlen = 4u;
        } else if (plen == 127u) {
            if (g_rx_len < 10u) return;
            plen = ((uint32_t)rx_peek(6u) << 24) | ((uint32_t)rx_peek(7u) << 16) |
                   ((uint32_t)rx_peek(8u) << 8)  |  (uint32_t)rx_peek(9u);
            hlen = 10u;
        }
        if (masked) hlen += 4u;
        uint32_t tot = hlen + plen;
        if (plen > SS_FRAME_MAX || tot > SS_RX_RING_SIZE) {
            g_api->net_tcp_close(g_sock);
            g_sock = -1;
            return;
        }

        /* Hold only binary media frames on input-ring backpressure; never starve JSON/time/control frames */
        if ((opcode == 0x02u || (opcode == 0x00u && g_frag_op == 0x02u)) &&
            (plen >= 512u || !g_noise_active) &&
            g_stream_active && g_api->stream_in_free) {
            uint32_t in_free = g_api->stream_in_free();
            if (in_free < 8192u || (plen > 9u && plen <= 65536u && in_free < (plen - 9u)))
                return;
        }
        if (g_rx_len < tot) {
            uint32_t missing = tot - g_rx_len;
            uint32_t want = missing;
            if (want < 8192u)  want = 8192u;
            if (want > 16384u) want = 16384u;
            rx_pull_bounded(want);
            if (g_rx_len < tot)
                return;
        }

        uint8_t mk[4] = {0u, 0u, 0u, 0u};
        if (masked) {
            for (uint32_t k = 0u; k < 4u; k++)
                mk[k] = rx_peek((hlen - 4u) + k);
        }

        uint32_t pay_off = (g_rx_head + hlen) & SS_RX_RING_MASK;
        if (pay_off + plen <= SS_RX_RING_SIZE) {
            /* Zero-copy contiguous payload in ring */
            uint8_t *pay = g_rx + pay_off;
            if (masked)
                unmask_buf(pay, plen, mk);
            if (opcode >= 0x08u) {
                handle_ws_frame_payload(opcode, pay, plen);
            } else if (fin && opcode != 0x00u) {
                g_frag_op  = 0u;
                g_frag_len = 0u;
                handle_ws_frame_payload(opcode, pay, plen);
            } else if (!fin && opcode != 0x00u) {
                if (plen <= sizeof(g_frag)) {
                    g_frag_op  = opcode;
                    g_frag_len = plen;
                    ss_copy_fast(g_frag, pay, plen);
                } else {
                    g_frag_op  = 0u;
                    g_frag_len = 0u;
                }
            } else if (opcode == 0x00u && g_frag_op != 0u) {
                if (g_frag_len + plen <= sizeof(g_frag)) {
                    ss_copy_fast(g_frag + g_frag_len, pay, plen);
                    g_frag_len += plen;
                    if (fin) {
                        uint8_t  fop  = g_frag_op;
                        uint32_t flen = g_frag_len;
                        g_frag_op  = 0u;
                        g_frag_len = 0u;
                        handle_ws_frame_payload(fop, g_frag, flen);
                    }
                } else {
                    g_frag_op  = 0u;
                    g_frag_len = 0u;
                }
            }
        } else {
            /* Wrap boundary: linearize only this single wrapping frame across the seam */
            if (opcode >= 0x08u) {
                uint8_t ctrl[128];
                uint32_t cl = (plen > 125u) ? 125u : plen;
                rx_copy_out(ctrl, hlen, cl);
                if (masked) unmask_buf(ctrl, cl, mk);
                handle_ws_frame_payload(opcode, ctrl, cl);
            } else if (fin && opcode != 0x00u) {
                g_frag_op  = 0u;
                g_frag_len = 0u;
                if (plen <= sizeof(g_frag)) {
                    rx_copy_out(g_frag, hlen, plen);
                    if (masked) unmask_buf(g_frag, plen, mk);
                    handle_ws_frame_payload(opcode, g_frag, plen);
                }
            } else if (!fin && opcode != 0x00u) {
                if (plen <= sizeof(g_frag)) {
                    g_frag_op  = opcode;
                    g_frag_len = plen;
                    rx_copy_out(g_frag, hlen, plen);
                    if (masked) unmask_buf(g_frag, plen, mk);
                } else {
                    g_frag_op  = 0u;
                    g_frag_len = 0u;
                }
            } else if (opcode == 0x00u && g_frag_op != 0u) {
                if (g_frag_len + plen <= sizeof(g_frag)) {
                    rx_copy_out(g_frag + g_frag_len, hlen, plen);
                    if (masked) unmask_buf(g_frag + g_frag_len, plen, mk);
                    g_frag_len += plen;
                    if (fin) {
                        uint8_t  fop  = g_frag_op;
                        uint32_t flen = g_frag_len;
                        g_frag_op  = 0u;
                        g_frag_len = 0u;
                        handle_ws_frame_payload(fop, g_frag, flen);
                    }
                } else {
                    g_frag_op  = 0u;
                    g_frag_len = 0u;
                }
            }
        }
        if (g_sock < 0)
            return;

        g_rx_head = (g_rx_head + tot) & SS_RX_RING_MASK;
        g_rx_len -= tot;
        if (g_rx_len == 0u)
            g_rx_head = 0u;
    }
}

// -----------------------------------------------------------------------------
// Config Parsing, Start / Stop / Poll & Module Entry Points
// -----------------------------------------------------------------------------
static void parse_start_arg(const char *arg)
{
    g_host_str[0] = 0;
    g_dst_ip      = 0u;
    g_dst_port    = SS_DEFAULT_PORT;
    g_noise_cfg   = 0;
    ss_memzero(g_srv_pub, 32u);
    ss_memzero(g_psk, 32u);
    (void)app_str(g_ws_path, 0u, sizeof(g_ws_path), "/sendspin");
    if (!arg || !arg[0])
        return;

    /* Format: [host[:port]][|path=/sendspin][|psk=<64hex>][|srvpk=<64hex>] */
    uint32_t i = 0u;
    char hp[112];
    while (arg[i] && arg[i] != '|' && i + 1u < sizeof(hp)) {
        hp[i] = arg[i];
        i++;
    }
    hp[i] = 0;

    if (hp[0]) {
        uint32_t colon = 0u;
        int has_colon = 0;
        for (uint32_t k = 0u; hp[k]; k++) {
            if (hp[k] == ':') { colon = k; has_colon = 1; break; }
        }
        uint32_t hlen = has_colon ? colon : s_len(hp);
        if (hlen >= sizeof(g_host_str)) hlen = sizeof(g_host_str) - 1u;
        for (uint32_t k = 0u; k < hlen; k++) g_host_str[k] = hp[k];
        g_host_str[hlen] = 0;
        if (has_colon) {
            uint32_t p = 0u;
            for (uint32_t k = colon + 1u; hp[k] >= '0' && hp[k] <= '9'; k++)
                p = p * 10u + (uint32_t)(hp[k] - '0');
            if (p > 0u && p <= 65535u) g_dst_port = (uint16_t)p;
        }
    }

    while (arg[i] == '|') {
        i++;
        char kv[160];
        uint32_t p = 0u;
        while (arg[i] && arg[i] != '|' && p + 1u < sizeof(kv))
            kv[p++] = arg[i++];
        kv[p] = 0;
        if (s_starts_ci(kv, "path=")) {
            (void)app_str(g_ws_path, 0u, sizeof(g_ws_path), kv + 5u);
        } else if (s_starts_ci(kv, "psk=")) {
            if (parse_hex32(kv + 4u, g_psk) == 0)
                g_noise_cfg = 1;
        } else if (s_starts_ci(kv, "srvpk=")) {
            if (parse_hex32(kv + 6u, g_srv_pub) == 0)
                g_noise_cfg = 1;
        }
    }
}

static void sendspin_send_ws_upgrade(void)
{
    if (!g_api || g_sock < 0 || !g_api->net_tcp_send)
        return;
    char req[288];
    uint32_t p = 0u;
    p = app_str(req, p, sizeof(req), "GET ");
    p = app_str(req, p, sizeof(req), g_ws_path);
    p = app_str(req, p, sizeof(req), " HTTP/1.1\r\nHost: ");
    p = app_str(req, p, sizeof(req), g_host_str);
    p = app_str(req, p, sizeof(req), ":");
    p = app_u64(req, p, sizeof(req), (uint64_t)g_dst_port);
    p = app_str(req, p, sizeof(req),
                "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n");
    (void)g_api->net_tcp_send(g_sock, req, p);
}

static int sendspin_open_outbound(void)
{
    if (!g_api || !g_host_str[0])
        return -1;
    if (g_dst_ip == 0u) {
        if (!g_api->net_dns_resolve || g_api->net_dns_resolve(g_host_str, &g_dst_ip, 3000u) != 0)
            return -2;
    }
    int s = g_api->net_tcp_connect ? g_api->net_tcp_connect(g_dst_ip, g_dst_port) : -1;
    if (s < 0)
        return -3;

    g_sock      = s;
    g_conn_mode = SS_MODE_CONNECT;
    g_phase     = SS_PHASE_WAIT_CONN;
    g_running   = 1;
    g_reconn_ms = g_api->net_now_ms ? g_api->net_now_ms() : 0u;
    reset_conn_state();
    if (g_api->stream_reset)
        g_api->stream_reset("sendspin", g_host_str);
    if (g_api->stream_set_title)
        g_api->stream_set_title(g_host_str);
    return 0;
}

static int sendspin_start(const char *arg)
{
    if (!g_api)
        return -1;
    if (g_sock >= 0 && g_api->net_tcp_close)
        g_api->net_tcp_close(g_sock);
    g_sock = -1;
    reset_conn_state();
    parse_start_arg(arg);

    if (!g_host_str[0]) {
        /* Server-initiated listen mode with optional updated pairing keys */
        g_conn_mode = SS_MODE_LISTEN;
        g_running   = 1;
        return 0;
    }

    return sendspin_open_outbound();
}

static void sendspin_stop(void)
{
    g_running       = 0;
    g_stream_active = 0;
    if (api_has_sync_hooks())
        g_api->stream_set_start_hold(0);
    if (g_api && g_api->stream_stop)
        g_api->stream_stop();
    if (g_api && g_sock >= 0 && g_api->net_tcp_close)
        g_api->net_tcp_close(g_sock);
    g_sock = -1;
    g_conn_mode = SS_MODE_IDLE;
    reset_conn_state();
    sendspin_clear_art();
}

static void sendspin_poll(void)
{
    if (!g_api)
        return;

    if (g_sock < 0) {
        if (g_running && g_conn_mode == SS_MODE_CONNECT && g_host_str[0]) {
            uint32_t now = ss_now_ms();
            if ((uint32_t)(now - g_reconn_ms) >= 2000u && g_api->net_tcp_connect) {
                g_reconn_ms = now;
                (void)sendspin_open_outbound();
            }
        }
        return;
    }

    int st = g_api->net_tcp_state ? g_api->net_tcp_state(g_sock) : 0;
    if (st == 0 || (st >= SS_TCP_CLOSE_WAIT && (!g_api->net_tcp_avail || g_api->net_tcp_avail(g_sock) == 0u))) {
        if (g_api->net_tcp_close)
            g_api->net_tcp_close(g_sock);
        g_sock = -1;
        if (g_running)
            ss_enter_standby();
        else
            g_stream_active = 0;
        return;
    }
    if (st != SS_TCP_ESTABLISHED && st != SS_TCP_CLOSE_WAIT)
        return;

    if (g_phase == SS_PHASE_WAIT_CONN) {
        sendspin_send_ws_upgrade();
        g_phase = SS_PHASE_HTTP_RSP;
    } else if (g_phase == SS_PHASE_HTTP_REQ) {
        pump_http_req();
    } else if (g_phase == SS_PHASE_HTTP_RSP) {
        pump_http_rsp();
    } else {
        pump_ws_rx();
    }

    if (g_sync_state == SS_SYNC_HOLD)
        maybe_release_startup_hold(ss_now_us(), ss_now_ms());
    else if (g_sync_state == SS_SYNC_LOCKED)
        ss_service_sync(ss_now_ms());

    if (g_sock >= 0 && g_phase == SS_PHASE_WS_OPEN && g_server_hello) {
        uint32_t now = ss_now_ms();
        if (g_time_inflight) {
            if ((uint32_t)(now - g_last_time_ms) >= 200u) {
                /* Drop timed-out burst per Sendspin Spec Section 9 and retry cleanly */
                g_time_inflight  = 0u;
                g_time_burst_rem = 0u;
                g_burst_has_best = 0u;
                g_next_burst_ms  = now + 200u;
            }
        } else if (g_time_burst_rem == 0u && (int32_t)(now - g_next_burst_ms) >= 0) {
            start_time_burst(now);
        }
    }
}

#ifdef PMOD_HOST_TEST
void sendspin_test_set_pairing(const uint8_t srv_pub[32], const uint8_t psk[32], int enable_noise)
{
    if (srv_pub) ss_memcpy(g_srv_pub, srv_pub, 32u);
    if (psk)     ss_memcpy(g_psk, psk, 32u);
    g_noise_cfg = enable_noise ? 1 : 0;
}

void sendspin_test_inject_ws_open(int sock_id, int mode)
{
    g_sock      = sock_id;
    g_conn_mode = mode;
    g_phase     = SS_PHASE_WS_OPEN;
    reset_conn_state();
}

const ss_kalman_t *sendspin_test_kalman(void) { return &g_kalman; }
uint32_t sendspin_test_slips_issued(void) { return g_slips_issued; }
uint32_t sendspin_test_resyncs_issued(void) { return g_resyncs_issued; }
int      sendspin_test_sync_state(void) { return g_sync_state; }
uint8_t  sendspin_test_time_burst_rem(void) { return g_time_burst_rem; }
void sendspin_test_kalman_init(ss_kalman_t *k) { ss_kalman_init(k); }
void sendspin_test_kalman_update(ss_kalman_t *k, int64_t t1, int64_t t2, int64_t t3, int64_t t4)
{
    ss_kalman_update(k, t1, t2, t3, t4);
}
int64_t sendspin_test_kalman_s2l(const ss_kalman_t *k, int64_t srv_us)
{
    return ss_kalman_server_to_local(k, srv_us);
}
#endif

static const pmod_proto_ops_t g_sendspin_proto = {
    .name  = "sendspin",
    .start = sendspin_start,
    .stop  = sendspin_stop,
    .poll  = sendspin_poll
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    if (api->api_size < (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, net_tcp_unlisten) +
                                   sizeof(api->net_tcp_unlisten)) ||
        !api->stream_reset || !api->stream_push_bytes ||
        !api->net_tcp_listen || !api->net_tcp_unlisten)
        return -2;

    g_api           = api;
    g_running       = 0;
    g_sock          = -1;
    g_conn_mode     = SS_MODE_IDLE;
    g_phase         = SS_PHASE_HTTP_REQ;
    g_noise_cfg     = 0;
    g_stream_active = 0;
    g_slips_issued  = 0u;
    g_host_str[0]   = 0;
    (void)app_str(g_ws_path, 0u, sizeof(g_ws_path), "/sendspin");
    ss_memzero(g_srv_pub, 32u);
    ss_memzero(g_psk, 32u);

    uint8_t mac[6] = {0x00u, 0x1Cu, 0x02u, 0xBEu, 0xEFu, 0x99u};
    if (api->net_get_mac)
        api->net_get_mac(mac);
    ss_derive_unit_key(mac, g_unit_priv, g_unit_pub);

    uint32_t cp = app_str(g_client_id, 0u, sizeof(g_client_id), "panotune-");
    for (int i = 0; i < 6; i++)
        cp = app_hex2(g_client_id, cp, sizeof(g_client_id), mac[i]);

    if (api->net_tcp_listen(SS_DEFAULT_PORT, on_ws_accept, 0) != 0)
        return -3;
    if (api->register_proto(&g_sendspin_proto) != 0) {
        api->net_tcp_unlisten(SS_DEFAULT_PORT);
        return -4;
    }
    if (api->net_mdns_register_svc)
        api->net_mdns_register_svc("_sendspin._tcp", SS_DEFAULT_PORT, "path=/sendspin");
    if (api->log_puts)
        api->log_puts("SENDSPIN_PMOD INIT OK\n");
    return 0;
}

void PMOD_EXIT_FN(void)
{
    sendspin_stop();
    if (g_api && g_api->net_tcp_unlisten)
        g_api->net_tcp_unlisten(SS_DEFAULT_PORT);
    if (g_api && g_api->net_mdns_register_svc)
        g_api->net_mdns_register_svc(0, 0u, 0);
    g_api = 0;
}
