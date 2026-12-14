// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 9 Host Unit Test (Crypto RFC Vectors, Noise KKpsk2, 2D Kalman, Sendspin PMOD)

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pmod_loader.h"
#include "sendspin_crypto.h"

int  sendspin_pmod_init(const pmod_kernel_api_t *api);
void sendspin_pmod_exit(void);
void sendspin_test_set_pairing(const uint8_t srv_pub[32], const uint8_t psk[32], int enable_noise);
void sendspin_test_inject_ws_open(int sock_id, int mode);
uint32_t sendspin_test_slips_issued(void);
uint32_t sendspin_test_resyncs_issued(void);
int      sendspin_test_sync_state(void);
uint8_t  sendspin_test_time_burst_rem(void);
void sendspin_test_kalman_init(void *k);
void sendspin_test_kalman_update(void *k, int64_t t1, int64_t t2, int64_t t3, int64_t t4);
int64_t sendspin_test_kalman_s2l(const void *k, int64_t srv_us);

static void test_sha256_vector(void)
{
    static const uint8_t exp_abc[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
    };
    uint8_t dig[32];
    ss_sha256("abc", 3u, dig);
    assert(memcmp(dig, exp_abc, 32u) == 0);
}

static void test_rfc8439_aead_vector(void)
{
    /* RFC 8439 Section 2.8.2 test vector */
    static const uint8_t key[32] = {
        0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x8b,0x8c,0x8d,0x8e,0x8f,
        0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0x9b,0x9c,0x9d,0x9e,0x9f
    };
    static const uint8_t nonce[12] = {
        0x07,0x00,0x00,0x00,0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47
    };
    static const uint8_t aad[12] = {
        0x50,0x51,0x52,0x53,0xc0,0xc1,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7
    };
    static const char pt_str[] =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    static const uint8_t exp_ct[114] = {
        0xd3,0x1a,0x8d,0x34,0x64,0x8e,0x60,0xdb,0x7b,0x86,0xaf,0xbc,0x53,0xef,0x7e,0xc2,
        0xa4,0xad,0xed,0x51,0x29,0x6e,0x08,0xfe,0xa9,0xe2,0xb5,0xa7,0x36,0xee,0x62,0xd6,
        0x3d,0xbe,0xa4,0x5e,0x8c,0xa9,0x67,0x12,0x82,0xfa,0xfb,0x69,0xda,0x92,0x72,0x8b,
        0x1a,0x71,0xde,0x0a,0x9e,0x06,0x0b,0x29,0x05,0xd6,0xa5,0xb6,0x7e,0xcd,0x3b,0x36,
        0x92,0xdd,0xbd,0x7f,0x2d,0x77,0x8b,0x8c,0x98,0x03,0xae,0xe3,0x28,0x09,0x1b,0x58,
        0xfa,0xb3,0x24,0xe4,0xfa,0xd6,0x75,0x94,0x55,0x85,0x80,0x8b,0x48,0x31,0xd7,0xbc,
        0x3f,0xf4,0xde,0xf0,0x8e,0x4b,0x7a,0x9d,0xe5,0x76,0xd2,0x65,0x86,0xce,0xc6,0x4b,
        0x61,0x16
    };
    static const uint8_t exp_tag[16] = {
        0x1a,0xe1,0x0b,0x59,0x4f,0x09,0xe2,0x6a,0x7e,0x90,0x2e,0xcb,0xd0,0x60,0x06,0x91
    };

    uint8_t ct[130], dec[114];
    ss_aead_encrypt(key, nonce, aad, 12u, (const uint8_t *)pt_str, 114u, ct);
    assert(memcmp(ct, exp_ct, 114u) == 0);
    assert(memcmp(ct + 114u, exp_tag, 16u) == 0);
    assert(ss_aead_decrypt(key, nonce, aad, 12u, ct, 130u, dec) == 0);
    assert(memcmp(dec, pt_str, 114u) == 0);

    ct[10] ^= 1u;
    assert(ss_aead_decrypt(key, nonce, aad, 12u, ct, 130u, dec) != 0);
}

static void test_rfc7748_x25519_and_noise_kkpsk2(void)
{
    /* RFC 7748 Section 6.1 vector */
    static const uint8_t alice_priv[32] = {
        0x77,0x07,0x6d,0x0a,0x73,0x18,0xa5,0x7d,0x3c,0x16,0xc1,0x72,0x51,0xb2,0x66,0x45,
        0xdf,0x4c,0x2f,0x87,0xeb,0xc0,0x99,0x2a,0xb1,0x77,0xfb,0xa5,0x1d,0xb9,0x2c,0x2a
    };
    static const uint8_t bob_priv[32] = {
        0x5d,0xab,0x08,0x7e,0x62,0x4a,0x8a,0x4b,0x79,0xe1,0x7f,0x8b,0x83,0x80,0x0e,0xe6,
        0x6f,0x3b,0xb1,0x29,0x26,0x18,0xb6,0xfd,0x1c,0x2f,0x8b,0x27,0xff,0x88,0xe0,0xeb
    };
    static const uint8_t exp_shared[32] = {
        0x4a,0x5d,0x9d,0x5b,0xa4,0xce,0x2d,0xe1,0x72,0x8e,0x3b,0xf4,0x80,0x35,0x0f,0x25,
        0xe0,0x7e,0x21,0xc9,0x47,0xd1,0x9e,0x33,0x76,0xf0,0x9b,0x3c,0x1e,0x16,0x17,0x42
    };
    uint8_t alice_pub[32], bob_pub[32], sh1[32], sh2[32];
    ss_x25519_base(alice_pub, alice_priv);
    ss_x25519_base(bob_pub, bob_priv);
    ss_x25519(sh1, alice_priv, bob_pub);
    ss_x25519(sh2, bob_priv, alice_pub);
    assert(memcmp(sh1, exp_shared, 32u) == 0);
    assert(memcmp(sh2, exp_shared, 32u) == 0);

    /* Noise KKpsk2 handshake + encrypted transport + wrong PSK rejection */
    uint8_t psk[32], e_i[32], e_r[32];
    for (int i = 0; i < 32; i++) {
        psk[i] = (uint8_t)(0xA0 + i);
        e_i[i] = (uint8_t)(0x11 + i);
        e_r[i] = (uint8_t)(0x22 + i);
    }
    e_i[0] &= 248u; e_i[31] &= 127u; e_i[31] |= 64u;
    e_r[0] &= 248u; e_r[31] &= 127u; e_r[31] |= 64u;

    ss_noise_state_t ini, rsp;
    ss_noise_init(&ini, 1, 0, 0u, alice_priv, bob_pub, psk);
    ss_noise_init(&rsp, 0, 0, 0u, bob_priv, alice_pub, psk);

    uint8_t msg1[64], msg2[64], pay[64];
    uint32_t m1_len = 0u, m2_len = 0u, p_len = 0u;
    ss_noise_write_msg1(&ini, e_i, 0, 0u, msg1, &m1_len);
    assert(m1_len == 48u);
    assert(ss_noise_read_msg1(&rsp, msg1, m1_len, pay, &p_len) == 0 && p_len == 0u);

    ss_noise_write_msg2(&rsp, e_r, 0, 0u, msg2, &m2_len);
    assert(m2_len == 48u);
    assert(ss_noise_read_msg2(&ini, msg2, m2_len, pay, &p_len) == 0 && p_len == 0u);
    assert(ini.hs_done == 1 && rsp.hs_done == 1);
    assert(memcmp(ini.tx_key, rsp.rx_key, 32u) == 0);
    assert(memcmp(ini.rx_key, rsp.tx_key, 32u) == 0);

    const char *hello = "{\"type\":\"client/hello\"}";
    uint8_t ct[64], pt[64];
    uint32_t ct_len = 0u, pt_len = 0u;
    assert(ss_noise_encrypt(&rsp, (const uint8_t *)hello, (uint32_t)strlen(hello), ct, &ct_len) == 0);
    assert(ss_noise_decrypt(&ini, ct, ct_len, pt, &pt_len) == 0);
    assert(pt_len == strlen(hello) && memcmp(pt, hello, pt_len) == 0);

    /* Wrong PSK fails msg2 authentication cleanly */
    psk[0] ^= 0xFFu;
    ss_noise_state_t bad_ini;
    ss_noise_init(&bad_ini, 1, 0, 0u, alice_priv, bob_pub, psk);
    ss_noise_write_msg1(&bad_ini, e_i, 0, 0u, msg1, &m1_len);
    assert(ss_noise_read_msg2(&bad_ini, msg2, m2_len, pay, &p_len) != 0);
}

static void test_kalman_convergence(void)
{
    uint8_t kbuf[128];
    memset(kbuf, 0, sizeof(kbuf));
    sendspin_test_kalman_init(kbuf);

    /* Simulate +40 ppm server clock drift vs local + alternating +/- 400 us jitter */
    int64_t t0_off = 5000000LL;
    int64_t loc_us = 1000000LL;
    int32_t jitter[4] = {400, -400, 200, -200};
    for (int i = 0; i < 40; i++) {
        int64_t true_off = t0_off + (loc_us * 40LL) / 1000000LL;
        int64_t rtt = 2000LL;
        int64_t j = jitter[i & 3];
        int64_t t1 = loc_us;
        int64_t t2 = t1 + true_off + 1000LL + j;
        int64_t t3 = t2 + 100LL;
        int64_t t4 = loc_us + rtt + 100LL;
        sendspin_test_kalman_update(kbuf, t1, t2, t3, t4);
        loc_us += 500000LL;
    }
    /* Verify +64 ppm (G2 44.1kHz MCLK skew) also converges accurately within +/-150 us */
    memset(kbuf, 0, sizeof(kbuf));
    sendspin_test_kalman_init(kbuf);
    loc_us = 2000000LL;
    for (int i = 0; i < 40; i++) {
        int64_t true_off = t0_off + (loc_us * 64LL) / 1000000LL;
        int64_t t1 = loc_us;
        int64_t t2 = t1 + true_off + 1000LL + jitter[i & 3];
        int64_t t3 = t2 + 100LL;
        int64_t t4 = loc_us + 2100LL;
        sendspin_test_kalman_update(kbuf, t1, t2, t3, t4);
        loc_us += 500000LL;
    }
    int64_t g2_true = t0_off + ((loc_us - 500000LL) * 64LL) / 1000000LL;
    int64_t g2_est  = sendspin_test_kalman_s2l(kbuf, loc_us - 500000LL + g2_true);
    int64_t g2_err  = g2_est - (loc_us - 500000LL);
    assert(g2_err > -150 && g2_err < 150);
}

// -----------------------------------------------------------------------------
// Mock Kernel API for sendspin_pmod End-to-End Test
// -----------------------------------------------------------------------------
static const pmod_proto_ops_t *m_proto = 0;
static uint8_t  m_rx_buf[524288];
static uint32_t m_rx_len = 0u;
static uint8_t  m_tx_buf[32768];
static uint32_t m_tx_len = 0u;
static int      m_tcp_state = 5;
static uint64_t m_time_us = 1000000ULL;
static uint32_t m_pushed_len = 0u;
static int      m_vol = 85, m_mute = 0, m_slip_cnt = 0;
static int      m_hint_codec = -1;
static uint32_t m_hint_sr = 0u;
static char     m_title[128], m_mdns_svc[64];
static uint16_t m_mdns_port = 0u;
static uint32_t m_dma_fill = 0u;
static int      m_start_hold = 0;
static int      m_hold_calls = 0;
static int32_t  m_sync_adj_last = 0;
static int32_t  m_sync_adj_sum  = 0;
static int      m_sync_adj_calls = 0;
static uint32_t m_pipe_frames = 0u;
static uint32_t m_stream_in_free_val = 262144u;
static char     m_last_reset_proto[32];
static int      m_reset_cnt = 0;
static int      m_stop_cnt  = 0;
static int8_t   m_last_slip_dir = 0;
static int      m_has_jpeg = 1;
static int      m_has_png  = 1;
static int      m_art_calls = 0;
static int      m_art_clears = 0;
static uint8_t  m_art_last[512];
static uint32_t m_art_len = 0u;
static uint32_t m_art_full_len = 0u;

static void mock_log(const char *s) { (void)s; }
static uint32_t mock_time_us(void) { return (uint32_t)m_time_us; }
static uint64_t mock_time_us64(void) { return m_time_us; }
static uint32_t mock_now_ms(void) { return (uint32_t)(m_time_us / 1000ULL); }
static void mock_get_mac(uint8_t out[6])
{
    static const uint8_t mac[6] = {0x00, 0x1C, 0x02, 0xBE, 0xEF, 0x99};
    memcpy(out, mac, 6u);
}
static void (*m_accept_cb)(int, void *) = 0;
static int mock_reg_proto(const pmod_proto_ops_t *ops) { m_proto = ops; return 0; }
static int mock_tcp_listen(uint16_t port, void (*cb)(int, void *), void *ctx)
{
    (void)port; (void)ctx;
    m_accept_cb = cb;
    return 0;
}
static void mock_tcp_unlisten(uint16_t port) { (void)port; }
static int mock_tcp_send(int sock, const void *d, uint32_t len)
{
    (void)sock;
    if (m_tx_len + len <= sizeof(m_tx_buf)) {
        memcpy(m_tx_buf + m_tx_len, d, len);
        m_tx_len += len;
    }
    return (int)len;
}
static int mock_tcp_recv(int sock, void *out, uint32_t max_len)
{
    (void)sock;
    uint32_t n = (m_rx_len < max_len) ? m_rx_len : max_len;
    if (n > 0u) {
        memcpy(out, m_rx_buf, n);
        memmove(m_rx_buf, m_rx_buf + n, m_rx_len - n);
        m_rx_len -= n;
    }
    return (int)n;
}
static uint32_t mock_tcp_avail(int sock) { (void)sock; return m_rx_len; }
static int mock_tcp_state(int sock) { (void)sock; return m_tcp_state; }
static void mock_tcp_close(int sock) { (void)sock; m_tcp_state = 0; }
static void mock_stream_reset(const char *p, const char *u)
{
    (void)u;
    snprintf(m_last_reset_proto, sizeof(m_last_reset_proto), "%s", p ? p : "");
    m_reset_cnt++;
}
static void mock_stream_set_title(const char *t) { snprintf(m_title, sizeof(m_title), "%s", t); }
static void mock_stream_hint(int c, uint32_t sr, uint8_t b, uint8_t ch, uint8_t be)
{
    (void)b; (void)ch; (void)be;
    m_hint_codec = c; m_hint_sr = sr;
}
static uint32_t mock_push_bytes(const uint8_t *d, uint32_t len)
{
    (void)d;
    m_pushed_len += len;
    return len;
}
static uint32_t mock_stream_in_free(void) { return m_stream_in_free_val; }
static void mock_stream_stop(void) { m_stop_cnt++; }
static uint32_t mock_dma_fill(void) { return m_dma_fill; }
static uint32_t mock_dma_size(void) { return 65536u; }
static int mock_dma_slip(int8_t dir) { m_last_slip_dir = dir; m_slip_cnt++; return 0; }
static void mock_stream_set_start_hold(int hold) { m_start_hold = hold ? 1 : 0; m_hold_calls++; }
static void mock_stream_sync_adjust(int32_t delta_frames)
{
    m_sync_adj_last = delta_frames;
    m_sync_adj_sum += delta_frames;
    m_sync_adj_calls++;
}
static uint32_t mock_stream_get_pipeline_frames(void) { return m_pipe_frames; }
static uint32_t mock_audio_dma_fifo_level(void) { return 0u; }
static int mock_wm_vol(uint8_t pct) { m_vol = pct; return 0; }
static int mock_wm_mute(int mute) { m_mute = mute; return 0; }
static int mock_player_info(pmod_player_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->vol = (uint8_t)m_vol;
    out->mute = (uint8_t)m_mute;
    return 0;
}
static void mock_mdns_reg(const char *svc, uint16_t port, const char *txt)
{
    (void)txt;
    if (svc) { snprintf(m_mdns_svc, sizeof(m_mdns_svc), "%s", svc); m_mdns_port = port; }
    else { m_mdns_svc[0] = 0; m_mdns_port = 0u; }
}

static int mock_image_has(const char *name)
{
    if (!name) return 0;
    if (strcmp(name, "jpeg") == 0) return m_has_jpeg;
    if (strcmp(name, "png") == 0)  return m_has_png;
    return 0;
}
static int mock_art_decode(const uint8_t *data, uint32_t len)
{
    m_art_calls++;
    if (!data || len == 0u) {
        m_art_clears++;
        m_art_len = 0u;
        m_art_full_len = 0u;
        return 0;
    }
    m_art_full_len = len;
    m_art_len = (len < sizeof(m_art_last)) ? len : (uint32_t)sizeof(m_art_last);
    memcpy(m_art_last, data, m_art_len);
    return 0;
}

static void push_ws_frag_to_rx(uint8_t fin, uint8_t opcode, const uint8_t *pay, uint32_t len)
{
    uint32_t pos = m_rx_len;
    m_rx_buf[pos++] = (uint8_t)((fin ? 0x80u : 0x00u) | (opcode & 0x0Fu));
    if (len < 126u) {
        m_rx_buf[pos++] = (uint8_t)len;
    } else {
        m_rx_buf[pos++] = 126u;
        m_rx_buf[pos++] = (uint8_t)(len >> 8);
        m_rx_buf[pos++] = (uint8_t)(len & 0xFFu);
    }
    if (len > 0u && pay)
        memcpy(m_rx_buf + pos, pay, len);
    pos += len;
    m_rx_len = pos;
}

static void push_ws_frame_to_rx(uint8_t opcode, const uint8_t *pay, uint32_t len)
{
    push_ws_frag_to_rx(1u, opcode, pay, len);
}

static uint32_t pop_ws_frame_from_tx(uint8_t *out)
{
    assert(m_tx_len >= 2u);
    uint32_t hlen = 2u;
    uint32_t plen = m_tx_buf[1] & 0x7Fu;
    if (plen == 126u) {
        plen = ((uint32_t)m_tx_buf[2] << 8) | m_tx_buf[3];
        hlen = 4u;
    }
    assert(m_tx_len >= hlen + plen);
    memcpy(out, m_tx_buf + hlen, plen);
    memmove(m_tx_buf, m_tx_buf + hlen + plen, m_tx_len - (hlen + plen));
    m_tx_len -= (hlen + plen);
    return plen;
}

static void send_enc_json(ss_noise_state_t *ini, const char *j)
{
    uint8_t pt[512], ct[540];
    uint32_t jl = (uint32_t)strlen(j), cl = 0u;
    pt[0] = 0x00u; memcpy(pt + 1, j, jl);
    assert(ss_noise_encrypt(ini, pt, jl + 1u, ct, &cl) == 0);
    push_ws_frame_to_rx(0x02u, ct, cl);
}

static void test_sendspin_pmod_session(void)
{
    pmod_kernel_api_t api;
    memset(&api, 0, sizeof(api));
    api.abi_ver              = PMOD_ABI_VER;
    api.api_size             = (uint32_t)sizeof(api);
    api.log_puts             = mock_log;
    api.time_us              = mock_time_us;
    api.time_us64            = mock_time_us64;
    api.net_now_ms           = mock_now_ms;
    api.net_get_mac          = mock_get_mac;
    api.register_proto       = mock_reg_proto;
    api.net_tcp_listen       = mock_tcp_listen;
    api.net_tcp_unlisten     = mock_tcp_unlisten;
    api.net_tcp_send         = mock_tcp_send;
    api.net_tcp_recv         = mock_tcp_recv;
    api.net_tcp_avail        = mock_tcp_avail;
    api.net_tcp_state        = mock_tcp_state;
    api.net_tcp_close        = mock_tcp_close;
    api.stream_reset         = mock_stream_reset;
    api.stream_set_title     = mock_stream_set_title;
    api.stream_set_hint      = mock_stream_hint;
    api.stream_push_bytes    = mock_push_bytes;
    api.stream_stop          = mock_stream_stop;
    api.stream_get_dma_fill  = mock_dma_fill;
    api.stream_get_dma_size  = mock_dma_size;
    api.audio_dma_slip       = mock_dma_slip;
    api.wm8750_set_volume    = mock_wm_vol;
    api.wm8750_set_mute      = mock_wm_mute;
    api.player_get_info      = mock_player_info;
    api.net_mdns_register_svc = mock_mdns_reg;
    api.image_has             = mock_image_has;
    api.art_decode            = mock_art_decode;
    m_has_jpeg = 1; m_has_png = 1; m_art_calls = 0; m_art_clears = 0; m_art_len = 0u;

    assert(sendspin_pmod_init(&api) == 0);
    assert(m_proto != 0 && strcmp(m_proto->name, "sendspin") == 0);
    assert(strcmp(m_mdns_svc, "_sendspin._tcp") == 0 && m_mdns_port == 8927u);

    uint8_t mac[6]; mock_get_mac(mac);
    uint8_t unit_priv[32], unit_pub[32];
    ss_derive_unit_key(mac, unit_priv, unit_pub);

    uint8_t srv_priv[32], srv_pub[32], psk[32], e_i[32];
    for (int i = 0; i < 32; i++) {
        srv_priv[i] = (uint8_t)(0x30 + i);
        psk[i]      = (uint8_t)(0x70 + i);
        e_i[i]      = (uint8_t)(0x55 + i);
    }
    srv_priv[0] &= 248u; srv_priv[31] &= 127u; srv_priv[31] |= 64u;
    e_i[0] &= 248u; e_i[31] &= 127u; e_i[31] |= 64u;
    ss_x25519_base(srv_pub, srv_priv);

    sendspin_test_set_pairing(srv_pub, psk, 1);
    sendspin_test_inject_ws_open(1, 1 /* LISTEN */);
    m_rx_len = m_tx_len = 0u; m_tcp_state = 5;

    ss_noise_state_t ini;
    ss_noise_init(&ini, 1, 0, 0u, srv_priv, unit_pub, psk);
    uint8_t msg1[64], msg2[64], pay[64];
    uint32_t m1l = 0u, m2l = 0u, pl = 0u;
    ss_noise_write_msg1(&ini, e_i, 0, 0u, msg1, &m1l);
    push_ws_frame_to_rx(0x02u, msg1, m1l);
    m_proto->poll();

    m2l = pop_ws_frame_from_tx(msg2);
    assert(ss_noise_read_msg2(&ini, msg2, m2l, pay, &pl) == 0);

    /* client/hello arrives encrypted in next WS frame */
    uint8_t hello_ct[2048], hello_pt[2048];
    uint32_t hcl = pop_ws_frame_from_tx(hello_ct);
    uint32_t hpl = 0u;
    assert(ss_noise_decrypt(&ini, hello_ct, hcl, hello_pt, &hpl) == 0);
    assert(hello_pt[0] == 0x00u);
    hello_pt[hpl] = 0;
    assert(strstr((char *)(hello_pt + 1), "\"type\":\"client/hello\"") != 0);
    assert(strstr((char *)(hello_pt + 1), "\"manufacturer\":\"David Kuder\"") != 0);
    assert(strstr((char *)(hello_pt + 1), "\"product_name\":\"PanoTune\"") != 0);
    assert(strstr((char *)(hello_pt + 1), "player@v1") != 0);
    assert(strstr((char *)(hello_pt + 1), "artwork@v1") != 0);
    assert(strstr((char *)(hello_pt + 1), "\"format\":\"jpeg\"") != 0);
    assert(strstr((char *)(hello_pt + 1), "\"media_width\":256") != 0);
    assert(strstr((char *)(hello_pt + 1), "\"buffer_capacity\":196608") != 0);

    /* Send server/hello, complete valid 8-probe server/time burst, then command/state/start */
    send_enc_json(&ini, "{\"type\":\"server/hello\",\"payload\":{\"server_id\":\"srv1\"}}");
    m_proto->poll();
    {
        uint8_t tc[1024], tp[1024];
        uint32_t tcl = pop_ws_frame_from_tx(tc), tpl = 0u;
        assert(ss_noise_decrypt(&ini, tc, tcl, tp, &tpl) == 0);
        tp[tpl] = 0;
        assert(strstr((char *)(tp + 1), "\"type\":\"client/time\"") != 0);
    }
    for (int bi = 0; bi < 8; bi++) {
        char stmsg[192];
        int64_t t1 = (int64_t)m_time_us;
        int64_t tsrv = t1 + 500LL;
        m_time_us += 1000ULL;
        snprintf(stmsg, sizeof(stmsg),
                 "{\"type\":\"server/time\",\"payload\":{\"client_transmitted\":%lld,\"server_received\":%lld,\"server_transmitted\":%lld}}",
                 (long long)t1, (long long)tsrv, (long long)tsrv);
        send_enc_json(&ini, stmsg);
        m_proto->poll();
        uint8_t tc[1024], tp[1024];
        uint32_t tcl = pop_ws_frame_from_tx(tc), tpl = 0u;
        assert(ss_noise_decrypt(&ini, tc, tcl, tp, &tpl) == 0);
        tp[tpl] = 0;
        if (bi < 7)
            assert(strstr((char *)(tp + 1), "\"type\":\"client/time\"") != 0);
        else
            assert(strstr((char *)(tp + 1), "\"type\":\"client/state\"") != 0);
    }
    send_enc_json(&ini, "{\"type\":\"server/command\",\"payload\":{\"player\":{\"command\":\"volume\",\"volume\":72}}}");
    send_enc_json(&ini, "{\"type\":\"server/state\",\"payload\":{\"metadata\":{\"title\":\"Sendspin Track\"}}}");
    send_enc_json(&ini, "{\"type\":\"stream/start\",\"payload\":{\"player\":{\"codec\":\"pcm\",\"sample_rate\":48000,\"channels\":2,\"bit_depth\":16}}}");
    for (int i = 0; i < 6; i++)
        m_proto->poll();

    assert(m_vol == 72);
    assert(strcmp(m_title, "Sendspin Track") == 0);
    assert(m_hint_codec == 1 && m_hint_sr == 48000u);

    /* Send binary Type 4 audio chunks with 2ms drift so Kalman + micro-slip triggers */
    m_dma_fill = 19200u;
    for (int k = 0; k < 2; k++) {
        m_time_us += 60000ULL;
        uint8_t ach[200], act[232];
        ach[0] = 0x04u;
        uint64_t ts = m_time_us + 20000ULL;
        ss_wr32be(ach + 1, (uint32_t)(ts >> 32));
        ss_wr32be(ach + 5, (uint32_t)ts);
        memset(ach + 9, 0x22, 160u);
        uint32_t acl = 0u;
        assert(ss_noise_encrypt(&ini, ach, 169u, act, &acl) == 0);
        push_ws_frame_to_rx(0x02u, act, acl);
        m_proto->poll();
    }
    assert(m_pushed_len == 320u);
    assert(sendspin_test_slips_issued() >= 1u);

    /* Send Noise-encrypted type 8 artwork chunk */
    uint8_t art[24], act[64];
    art[0] = 0x08u;
    memset(art + 1, 0, 8u);
    art[9] = 0xFFu; art[10] = 0xD8u; art[11] = 0xFFu; art[12] = 0xD9u;
    uint32_t acl = 0u;
    assert(ss_noise_encrypt(&ini, art, 13u, act, &acl) == 0);
    push_ws_frame_to_rx(0x02u, act, acl);
    m_proto->poll();
    assert(m_art_calls == 1 && m_art_len == 4u && m_art_last[0] == 0xFFu && m_art_last[3] == 0xD9u);

    sendspin_pmod_exit();
    assert(m_mdns_svc[0] == 0);
}

static void test_sendspin_plaintext_music_assistant(void)
{
    pmod_kernel_api_t api;
    memset(&api, 0, sizeof(api));
    api.abi_ver               = PMOD_ABI_VER;
    api.api_size              = (uint32_t)sizeof(api);
    api.log_puts              = mock_log;
    api.time_us               = mock_time_us;
    api.time_us64             = mock_time_us64;
    api.net_now_ms            = mock_now_ms;
    api.net_get_mac           = mock_get_mac;
    api.register_proto        = mock_reg_proto;
    api.net_tcp_listen        = mock_tcp_listen;
    api.net_tcp_unlisten      = mock_tcp_unlisten;
    api.net_tcp_send          = mock_tcp_send;
    api.net_tcp_recv          = mock_tcp_recv;
    api.net_tcp_avail         = mock_tcp_avail;
    api.net_tcp_state         = mock_tcp_state;
    api.net_tcp_close         = mock_tcp_close;
    api.stream_reset          = mock_stream_reset;
    api.stream_set_title      = mock_stream_set_title;
    api.stream_set_hint       = mock_stream_hint;
    api.stream_push_bytes     = mock_push_bytes;
    api.stream_stop           = mock_stream_stop;
    api.wm8750_set_volume     = mock_wm_vol;
    api.wm8750_set_mute       = mock_wm_mute;
    api.player_get_info       = mock_player_info;
    api.net_mdns_register_svc = mock_mdns_reg;
    api.image_has             = mock_image_has;
    api.art_decode            = mock_art_decode;

    /* First verify PNG-only fallback + fragmented plaintext artwork + empty clear */
    m_has_jpeg = 0; m_has_png = 1; m_art_calls = 0; m_art_clears = 0; m_art_len = 0u;
    m_accept_cb = 0; m_rx_len = 0u; m_tx_len = 0u; m_tcp_state = 5; m_vol = 80; m_mute = 0;
    assert(sendspin_pmod_init(&api) == 0);
    assert(m_accept_cb != 0);

    /* Inbound server-initiated plaintext WebSocket (Music Assistant discovery) */
    m_accept_cb(2, 0);
    const char *ws_req =
        "GET /sendspin HTTP/1.1\r\nHost: 192.0.2.199:8927\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
    memcpy(m_rx_buf, ws_req, strlen(ws_req));
    m_rx_len = (uint32_t)strlen(ws_req);
    m_proto->poll();

    m_tx_buf[m_tx_len] = 0;
    char *ws_start = strstr((char *)m_tx_buf, "\r\n\r\n");
    assert(ws_start != 0 && strstr((char *)m_tx_buf, "101 Switching Protocols") != 0);
    uint32_t http_len = (uint32_t)((ws_start + 4) - (char *)m_tx_buf);
    memmove(m_tx_buf, m_tx_buf + http_len, m_tx_len - http_len);
    m_tx_len -= http_len;

    /* Verify plaintext WS client/hello emitted immediately without Noise */
    assert((m_tx_buf[0] & 0x0Fu) == 0x01u);
    uint8_t out[2048];
    uint32_t ol = pop_ws_frame_from_tx(out);
    out[ol] = 0;
    assert(strstr((char *)out, "\"type\":\"client/hello\"") != 0);
    assert(strstr((char *)out, "\"manufacturer\":\"David Kuder\"") != 0);
    assert(strstr((char *)out, "\"product_name\":\"PanoTune\"") != 0);
    assert(strstr((char *)out, "\"format\":\"png\"") != 0);

    /* Feed Music Assistant server/hello, complete valid 8-probe burst, verify client/state waits for count>=1 */
    const char *sh = "{\"type\":\"server/hello\",\"payload\":{\"server_id\":\"ma\",\"version\":1,\"active_roles\":[\"player@v1\"]}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)sh, (uint32_t)strlen(sh));
    m_proto->poll();
    ol = pop_ws_frame_from_tx(out); out[ol] = 0;
    assert(strstr((char *)out, "\"type\":\"client/time\"") != 0);
    assert(m_tx_len == 0u); /* client/state NOT sent before kalman.count >= 1 */

    for (int bi = 0; bi < 8; bi++) {
        char stmsg[192];
        int64_t t1 = (int64_t)m_time_us;
        m_time_us += 1000ULL;
        snprintf(stmsg, sizeof(stmsg),
                 "{\"type\":\"server/time\",\"payload\":{\"client_transmitted\":%lld,\"server_received\":%lld,\"server_transmitted\":%lld}}",
                 (long long)t1, (long long)(t1 + 500LL), (long long)(t1 + 500LL));
        push_ws_frame_to_rx(0x01u, (const uint8_t *)stmsg, (uint32_t)strlen(stmsg));
        m_proto->poll();
        if (bi < 7) {
            ol = pop_ws_frame_from_tx(out); out[ol] = 0;
            assert(strstr((char *)out, "\"type\":\"client/time\"") != 0);
        }
    }
    ol = pop_ws_frame_from_tx(out); out[ol] = 0;
    assert(strstr((char *)out, "\"type\":\"client/state\"") != 0);
    assert(strstr((char *)out, "\"available\":true") != 0);
    assert(strstr((char *)out, "\"state\":\"synchronized\"") != 0);
    assert(strstr((char *)out, "\"output_delay_ms\":0") != 0);
    assert(strstr((char *)out, "\"set_output_delay\"") != 0);
    assert(strstr((char *)out, "\"artwork\":{\"channels\":[{\"source\":\"album\",\"format\":\"png\",\"width\":256,\"height\":256}]}") != 0);

    const char *mc = "{\"type\":\"server/command\",\"payload\":{\"player\":{\"command\":\"mute\",\"muted\":true}}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)mc, (uint32_t)strlen(mc));
    m_proto->poll();
    assert(m_mute == 1);
    ol = pop_ws_frame_from_tx(out); out[ol] = 0;
    assert(strstr((char *)out, "\"muted\":true") != 0);

    /* Inject fragmented type 8 PNG artwork frame across 2 WS frames */
    uint8_t part1[13] = {0x08u, 0,0,0,0,0,0,0,1, 0x89u, 'P', 'N', 'G'};
    uint8_t part2[4]  = {0x0Du, 0x0Au, 0x1Au, 0x0Au};
    push_ws_frag_to_rx(0u, 0x02u, part1, sizeof(part1));
    push_ws_frag_to_rx(1u, 0x00u, part2, sizeof(part2));
    m_proto->poll();
    assert(m_art_calls == 1 && m_art_len == 8u && m_art_last[0] == 0x89u && m_art_last[7] == 0x0Au);

    /* Inject empty type 8 clear frame (len == 9) */
    uint8_t clr[9] = {0x08u, 0,0,0,0,0,0,0,2};
    push_ws_frame_to_rx(0x02u, clr, sizeof(clr));
    m_proto->poll();
    assert(m_art_clears == 1);

    /* Burst test: start stream, queue 60x4096B PCM frames + 40KB artwork frame to exercise RX cursor wrap/compact */
    const char *ss = "{\"type\":\"stream/start\",\"payload\":{\"player\":{\"codec\":\"pcm\",\"sample_rate\":44100,\"channels\":2,\"bit_depth\":16}}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)ss, (uint32_t)strlen(ss));
    m_proto->poll();

    m_pushed_len = 0u;
    static uint8_t a_frm[9u + 4096u];
    memset(a_frm, 0, sizeof(a_frm));
    a_frm[0] = 0x04u;
    for (int i = 0; i < 60; i++) {
        a_frm[9] = (uint8_t)i;
        push_ws_frame_to_rx(0x02u, a_frm, sizeof(a_frm));
    }
    static uint8_t big_art[9u + 40960u];
    memset(big_art, 0x5Au, sizeof(big_art));
    big_art[0] = 0x08u;
    big_art[9] = 0xFFu; big_art[10] = 0xD8u; big_art[11] = 0xFFu;
    push_ws_frame_to_rx(0x02u, big_art, sizeof(big_art));

    int spins = 0;
    while (m_rx_len > 0u && spins < 200) {
        m_proto->poll();
        spins++;
    }
    assert(m_rx_len == 0u);
    assert(m_pushed_len == 60u * 4096u);
    assert(m_art_calls == 3 && m_art_full_len == 40960u);
    assert(m_art_last[0] == 0xFFu && m_art_last[1] == 0xD8u && m_art_last[2] == 0xFFu);

    sendspin_pmod_exit();

    /* Also confirm artwork@v1 omitted when no image decoder pmod loaded */
    m_has_jpeg = 0; m_has_png = 0;
    m_accept_cb = 0; m_rx_len = 0u; m_tx_len = 0u; m_tcp_state = 5;
    assert(sendspin_pmod_init(&api) == 0);
    m_accept_cb(3, 0);
    memcpy(m_rx_buf, ws_req, strlen(ws_req));
    m_rx_len = (uint32_t)strlen(ws_req);
    m_proto->poll();
    ws_start = strstr((char *)m_tx_buf, "\r\n\r\n");
    assert(ws_start != 0);
    http_len = (uint32_t)((ws_start + 4) - (char *)m_tx_buf);
    memmove(m_tx_buf, m_tx_buf + http_len, m_tx_len - http_len);
    m_tx_len -= http_len;
    ol = pop_ws_frame_from_tx(out); out[ol] = 0;
    assert(strstr((char *)out, "\"manufacturer\":\"David Kuder\"") != 0);
    assert(strstr((char *)out, "artwork@v1") == 0);
    sendspin_pmod_exit();
}

static void test_sendspin_sync_and_standby(void)
{
    pmod_kernel_api_t api;
    memset(&api, 0, sizeof(api));
    api.abi_ver                    = PMOD_ABI_VER;
    api.api_size                   = (uint32_t)sizeof(api);
    api.log_puts                   = mock_log;
    api.time_us                    = mock_time_us;
    api.time_us64                  = mock_time_us64;
    api.net_now_ms                 = mock_now_ms;
    api.net_get_mac                = mock_get_mac;
    api.register_proto             = mock_reg_proto;
    api.net_tcp_listen             = mock_tcp_listen;
    api.net_tcp_unlisten           = mock_tcp_unlisten;
    api.net_tcp_send               = mock_tcp_send;
    api.net_tcp_recv               = mock_tcp_recv;
    api.net_tcp_avail              = mock_tcp_avail;
    api.net_tcp_state              = mock_tcp_state;
    api.net_tcp_close              = mock_tcp_close;
    api.stream_reset               = mock_stream_reset;
    api.stream_set_title           = mock_stream_set_title;
    api.stream_set_hint            = mock_stream_hint;
    api.stream_push_bytes          = mock_push_bytes;
    api.stream_in_free             = mock_stream_in_free;
    api.stream_stop                = mock_stream_stop;
    api.stream_get_dma_fill        = mock_dma_fill;
    api.stream_get_dma_size        = mock_dma_size;
    api.audio_dma_slip             = mock_dma_slip;
    api.wm8750_set_volume          = mock_wm_vol;
    api.wm8750_set_mute            = mock_wm_mute;
    api.player_get_info            = mock_player_info;
    api.net_mdns_register_svc      = mock_mdns_reg;
    api.stream_set_start_hold      = mock_stream_set_start_hold;
    api.stream_sync_adjust         = mock_stream_sync_adjust;
    api.stream_get_pipeline_frames = mock_stream_get_pipeline_frames;
    api.audio_dma_fifo_level       = mock_audio_dma_fifo_level;

    m_accept_cb = 0; m_rx_len = m_tx_len = 0u; m_tcp_state = 5;
    m_time_us = 10000000ULL;
    m_start_hold = 0; m_hold_calls = 0;
    m_sync_adj_last = 0; m_sync_adj_sum = 0; m_sync_adj_calls = 0;
    m_pipe_frames = 0u; m_stream_in_free_val = 262144u;
    m_reset_cnt = 0; m_stop_cnt = 0; m_slip_cnt = 0;
    m_last_reset_proto[0] = 0;

    assert(sendspin_pmod_init(&api) == 0);
    m_accept_cb(4, 0);
    const char *ws_req =
        "GET /sendspin HTTP/1.1\r\nHost: 192.0.2.199:8927\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
    memcpy(m_rx_buf, ws_req, strlen(ws_req));
    m_rx_len = (uint32_t)strlen(ws_req);
    m_proto->poll();

    uint8_t out[2048];
    m_tx_buf[m_tx_len] = 0;
    char *ws_start = strstr((char *)m_tx_buf, "\r\n\r\n");
    assert(ws_start != 0);
    uint32_t http_len = (uint32_t)((ws_start + 4) - (char *)m_tx_buf);
    memmove(m_tx_buf, m_tx_buf + http_len, m_tx_len - http_len);
    m_tx_len -= http_len;
    assert(pop_ws_frame_from_tx(out) > 0u); /* client/hello */

    /* 1) Initial 8-probe valid client/time burst (200 ms timeout drops partial burst & retries in 200 ms;
     *    back-to-back replies select lowest max_error > 0 and schedule next burst in 1000 ms) */
    const char *sh = "{\"type\":\"server/hello\",\"payload\":{\"server_id\":\"srv\",\"version\":1,\"active_roles\":[\"player@v1\"]}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)sh, (uint32_t)strlen(sh));
    m_proto->poll();
    uint32_t tl = pop_ws_frame_from_tx(out);
    out[tl] = 0;
    assert(strstr((char *)out, "\"type\":\"client/time\"") != 0);
    assert(m_tx_len == 0u); /* client/state waits for valid burst */
    assert(sendspin_test_time_burst_rem() == 8u);

    /* Before 200 ms timeout: no retry; at 200 ms: partial burst dropped -> new burst 200 ms later */
    m_time_us += 199000ULL;
    m_proto->poll();
    assert(m_tx_len == 0u);
    m_time_us += 1000ULL; /* 200 ms timeout fires -> burst dropped */
    m_proto->poll();
    assert(m_tx_len == 0u);
    m_time_us += 200000ULL; /* +200 ms -> new burst emitted */
    m_proto->poll();
    assert(m_tx_len > 0u);
    tl = pop_ws_frame_from_tx(out); out[tl] = 0;
    assert(strstr((char *)out, "\"type\":\"client/time\"") != 0);
    assert(sendspin_test_time_burst_rem() == 8u);

    /* Answer all 8 probes back-to-back selecting lowest max_error > 0 (+1,000,000 us exact offset) */
    const int64_t srv_off = 1000000LL;
    for (int i = 0; i < 8; i++) {
        char stime[192];
        int64_t rtt = (i == 3) ? 400LL : 4000LL; /* Probe #3 has lowest max_error = 200 us */
        int64_t t1 = (int64_t)m_time_us;
        int64_t tsrv = t1 + srv_off + rtt / 2;
        m_time_us += (uint64_t)rtt;
        snprintf(stime, sizeof(stime),
                 "{\"type\":\"server/time\",\"payload\":{\"client_transmitted\":%lld,\"server_received\":%lld,\"server_transmitted\":%lld}}",
                 (long long)t1, (long long)tsrv, (long long)tsrv);
        push_ws_frame_to_rx(0x01u, (const uint8_t *)stime, (uint32_t)strlen(stime));
        m_proto->poll();
        assert(sendspin_test_time_burst_rem() == (uint8_t)(7 - i));
        tl = pop_ws_frame_from_tx(out); out[tl] = 0;
        if (i < 7)
            assert(strstr((char *)out, "\"type\":\"client/time\"") != 0);
        else
            assert(strstr((char *)out, "\"type\":\"client/state\"") != 0);
    }
    assert(sendspin_test_time_burst_rem() == 0u);
    /* Fast burst cadence = 1000 ms for initial bursts */
    m_time_us += 990000ULL;
    m_proto->poll();
    assert(m_tx_len == 0u);
    m_time_us += 10000ULL;
    m_proto->poll();
    tl = pop_ws_frame_from_tx(out); out[tl] = 0;
    assert(strstr((char *)out, "\"type\":\"client/time\"") != 0);
    /* Answer second burst cleanly so bursts don't time out during sync checks below */
    for (int i = 0; i < 8; i++) {
        char stime[192];
        int64_t t1 = (int64_t)m_time_us;
        int64_t tsrv = t1 + srv_off + 200LL;
        m_time_us += 400ULL;
        snprintf(stime, sizeof(stime),
                 "{\"type\":\"server/time\",\"payload\":{\"client_transmitted\":%lld,\"server_received\":%lld,\"server_transmitted\":%lld}}",
                 (long long)t1, (long long)tsrv, (long long)tsrv);
        push_ws_frame_to_rx(0x01u, (const uint8_t *)stime, (uint32_t)strlen(stime));
        m_proto->poll();
        if (i < 7) (void)pop_ws_frame_from_tx(out);
    }

    /* 2) Startup hold on +600 ms early stream, release at +100 ms with exact 4800-frame silence pad */
    const char *ss = "{\"type\":\"stream/start\",\"payload\":{\"player\":{\"codec\":\"pcm\",\"sample_rate\":48000,\"channels\":2,\"bit_depth\":16}}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)ss, (uint32_t)strlen(ss));
    m_proto->poll();
    assert(m_start_hold == 1 && sendspin_test_sync_state() == 1);

    uint8_t ach[200];
    ach[0] = 0x04u;
    memset(ach + 9, 0x11, 160u);
    int64_t first_srv_ts = (int64_t)m_time_us + srv_off + 600000LL;
    ss_wr32be(ach + 1, (uint32_t)((uint64_t)first_srv_ts >> 32));
    ss_wr32be(ach + 5, (uint32_t)(uint64_t)first_srv_ts);
    push_ws_frame_to_rx(0x02u, ach, 169u);
    m_proto->poll();
    assert(m_start_hold == 1 && sendspin_test_sync_state() == 2); /* Still held at +600 ms lead */

    m_time_us += 400000ULL; /* +200 ms lead > 140 ms */
    m_proto->poll();
    assert(m_start_hold == 1);

    m_time_us += 100000ULL; /* +100 ms lead <= 140 ms -> pad +4800 frames & release */
    m_proto->poll();
    assert(m_start_hold == 0 && sendspin_test_sync_state() == 3);
    assert(m_sync_adj_calls == 1 && m_sync_adj_last == 4800);

    /* Confirm JSON control frames STILL pump immediately when stream_in_free == 0 */
    m_stream_in_free_val = 0u;
    const char *ping_json = "{\"type\":\"server/command\",\"payload\":{\"player\":{\"command\":\"set_output_delay\",\"output_delay_ms\":0}}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)ping_json, (uint32_t)strlen(ping_json));
    m_proto->poll();
    tl = pop_ws_frame_from_tx(out); out[tl] = 0;
    assert(strstr((char *)out, "\"output_delay_ms\":0") != 0);
    m_stream_in_free_val = 262144u;

    /* 3) stream/end -> STREAM_STANDBY via stream_reset("sendspin", ...) */
    int prev_rst = m_reset_cnt;
    const char *se = "{\"type\":\"stream/end\",\"payload\":{}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)se, (uint32_t)strlen(se));
    m_proto->poll();
    assert(m_reset_cnt == prev_rst + 1 && strcmp(m_last_reset_proto, "sendspin") == 0);

    /* 4) Entirely-past short chunk dropped during WAIT_FIRST; partial-past (-120 ms, 150 ms long) drops -5760 frames */
    m_sync_adj_calls = 0; m_sync_adj_last = 0;
    push_ws_frame_to_rx(0x01u, (const uint8_t *)ss, (uint32_t)strlen(ss));
    m_proto->poll();
    assert(m_start_hold == 1);
    int64_t stale_ts = (int64_t)m_time_us + srv_off - 120000LL;
    ss_wr32be(ach + 1, (uint32_t)((uint64_t)stale_ts >> 32));
    ss_wr32be(ach + 5, (uint32_t)(uint64_t)stale_ts);
    push_ws_frame_to_rx(0x02u, ach, 169u); /* only 833 us long -> completely past -> dropped */
    m_proto->poll();
    assert(m_start_hold == 1 && sendspin_test_sync_state() == 1);

    static uint8_t long_ach[9u + 28800u]; /* 150 ms @ 48k stereo 16-bit */
    long_ach[0] = 0x04u;
    memset(long_ach + 9u, 0x33, 28800u);
    int64_t late_srv_ts = (int64_t)m_time_us + srv_off - 120000LL;
    ss_wr32be(long_ach + 1, (uint32_t)((uint64_t)late_srv_ts >> 32));
    ss_wr32be(long_ach + 5, (uint32_t)(uint64_t)late_srv_ts);
    push_ws_frame_to_rx(0x02u, long_ach, sizeof(long_ach));
    m_proto->poll();
    assert(m_start_hold == 0 && sendspin_test_sync_state() == 3);
    assert(m_sync_adj_calls == 1 && m_sync_adj_last == -5760);

    /* 5) Proportional poll-driven micro-slip (15 ms for >=1 ms, 50 ms for >=250 us) & >40 ms one-shot resync */
    m_pipe_frames = 4800u; /* 100 ms pipeline */
    m_slip_cnt = 0;
    m_time_us += 15000ULL;
    int64_t err2ms_ts = (int64_t)m_time_us + srv_off + 98000LL; /* +2 ms late */
    ss_wr32be(ach + 1, (uint32_t)((uint64_t)err2ms_ts >> 32));
    ss_wr32be(ach + 5, (uint32_t)(uint64_t)err2ms_ts);
    push_ws_frame_to_rx(0x02u, ach, 169u);
    m_proto->poll();
    assert(m_slip_cnt == 1 && m_last_slip_dir == -1);

    /* Poll-only continuous micro-slip WITHOUT pushing another chunk (next 15 ms triggers slip #2) */
    m_time_us += 15000ULL;
    m_proto->poll();
    assert(m_slip_cnt == 2 && m_last_slip_dir == -1);

    /* 500 us error uses 50 ms cadence (does not slip at +10 ms, slips at +50 ms) */
    m_time_us += 10000ULL;
    int64_t err500us_ts = (int64_t)m_time_us + srv_off + 99500LL;
    ss_wr32be(ach + 1, (uint32_t)((uint64_t)err500us_ts >> 32));
    ss_wr32be(ach + 5, (uint32_t)(uint64_t)err500us_ts);
    push_ws_frame_to_rx(0x02u, ach, 169u);
    m_proto->poll();
    assert(m_slip_cnt == 2);

    m_time_us += 45000ULL;
    m_proto->poll();
    assert(m_slip_cnt == 3 && m_last_slip_dir == -1);

    /* Sustained +60 ms (>40 ms) error over 2 consecutive checks triggers one-shot stream_sync_adjust(-2880) */
    m_sync_adj_calls = 0; m_sync_adj_last = 0;
    for (int k = 0; k < 2; k++) {
        m_time_us += 15000ULL;
        int64_t big_ts = (int64_t)m_time_us + srv_off + 40000LL; /* pred=now+100ms, err=+60ms */
        ss_wr32be(ach + 1, (uint32_t)((uint64_t)big_ts >> 32));
        ss_wr32be(ach + 5, (uint32_t)(uint64_t)big_ts);
        push_ws_frame_to_rx(0x02u, ach, 169u);
        m_proto->poll();
    }
    assert(sendspin_test_resyncs_issued() == 1u);
    assert(m_sync_adj_calls == 1 && m_sync_adj_last == -2880);

    /* Test set_output_delay command propagates to client/state */
    const char *odc = "{\"type\":\"server/command\",\"payload\":{\"player\":{\"command\":\"set_output_delay\",\"output_delay_ms\":40}}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)odc, (uint32_t)strlen(odc));
    m_proto->poll();
    tl = pop_ws_frame_from_tx(out); out[tl] = 0;
    assert(strstr((char *)out, "\"output_delay_ms\":40") != 0);

    /* 6) stream/clear(player) -> standby reset; exit -> stream_stop */
    prev_rst = m_reset_cnt;
    const char *sc = "{\"type\":\"stream/clear\",\"payload\":{\"roles\":[\"player\"]}}";
    push_ws_frame_to_rx(0x01u, (const uint8_t *)sc, (uint32_t)strlen(sc));
    m_proto->poll();
    assert(m_reset_cnt == prev_rst + 1 && strcmp(m_last_reset_proto, "sendspin") == 0);

    int prev_stop = m_stop_cnt;
    sendspin_pmod_exit();
    assert(m_stop_cnt >= prev_stop + 1);
}

static void test_wm8750_reverse_log_lut(void)
{
    FILE *fp = fopen("fw/drivers/wm8750.c", "r");
    assert(fp != 0);
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    assert(sz > 0 && sz < 131072);
    rewind(fp);
    char *src = (char *)malloc((size_t)sz + 1u);
    assert(src != 0);
    size_t nr = fread(src, 1u, (size_t)sz, fp);
    fclose(fp);
    src[nr] = 0;

    const char *p = strstr(src, "k_vol_lut[101]");
    assert(p != 0);
    p = strchr(p, '{');
    assert(p != 0);
    p++;

    uint8_t lut[101];
    int idx = 0;
    while (*p && *p != '}' && idx < 101) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            lut[idx++] = (uint8_t)strtoul(p, (char **)&p, 16);
        } else {
            p++;
        }
    }
    free(src);
    assert(idx == 101);
    assert(lut[0] == 0x00u);
    for (int i = 0; i < 100; i++)
        assert(lut[i] <= lut[i + 1]);
    assert(lut[1] == 0x37u);
    assert(lut[10] == 0x58u);
    assert(lut[25] == 0x65u);
    assert(lut[50] == 0x6Fu);
    assert(lut[75] == 0x75u);
    assert(lut[100] == 0x79u);
}

int main(void)
{
    test_sha256_vector();
    test_rfc8439_aead_vector();
    test_rfc7748_x25519_and_noise_kkpsk2();
    test_kalman_convergence();
    test_sendspin_pmod_session();
    test_sendspin_plaintext_music_assistant();
    test_sendspin_sync_and_standby();
    test_wm8750_reverse_log_lut();
    printf("ALL M9 HOST UNIT TESTS PASSED (Crypto, Noise KKpsk2, Kalman, Sync/Standby, Vol LUT, sendspin.pmod)\n");
    return 0;
}
