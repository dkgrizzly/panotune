// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 10 Host Unit Test (mpd.pmod TCP 6600 Control Server)

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pmod_loader.h"

int  mpd_pmod_init(const pmod_kernel_api_t *api);
void mpd_pmod_exit(void);

static const pmod_proto_ops_t *g_proto = 0;
static uint16_t g_listen_port = 0u;
static void (*g_accept_cb)(int, void *) = 0;
static void *g_accept_ctx = 0;

static uint32_t g_now_ms = 5000u;

typedef struct {
    int      st;
    uint8_t  rx[4096];
    uint32_t rx_len;
    uint32_t rx_off;
    char     tx[8192];
    uint32_t tx_len;
} mock_sock_t;

static mock_sock_t g_socks[4];

static int      g_state       = 0;
static uint8_t  g_vol         = 85u;
static int      g_mute        = 0;
static uint8_t  g_usb_mounted = 1u;
static uint32_t g_frames      = 0u;
static char     g_last_uri[160];
static char     g_proto_name[24];
static char     g_title[128];

static void m_log_puts(const char *s) { (void)s; }
static uint32_t m_time_us(void) { return g_now_ms * 1000u; }
static uint64_t m_time_us64(void) { return (uint64_t)g_now_ms * 1000ULL; }
static uint32_t m_crc32(const void *d, uint32_t l) { (void)d; (void)l; return 0x11223344u; }
static uint32_t m_net_now_ms(void) { return g_now_ms; }
static void m_net_get_mac(uint8_t out[6])
{
    static const uint8_t m[6] = {0x00u, 0x1Cu, 0x02u, 0xBEu, 0xEFu, 0x99u};
    memcpy(out, m, 6u);
}

static int m_register_proto(const pmod_proto_ops_t *ops)
{
    g_proto = ops;
    return 0;
}

static int m_tcp_listen(uint16_t port, void (*accept_cb)(int, void *), void *ctx)
{
    g_listen_port = port;
    g_accept_cb   = accept_cb;
    g_accept_ctx  = ctx;
    return 0;
}

static void m_tcp_unlisten(uint16_t port)
{
    if (g_listen_port == port) {
        g_listen_port = 0u;
        g_accept_cb   = 0;
        g_accept_ctx  = 0;
    }
}

static int m_tcp_send(int sid, const void *d, uint32_t len)
{
    if (sid < 0 || sid >= 4) return -1;
    mock_sock_t *s = &g_socks[sid];
    if (s->tx_len + len >= sizeof(s->tx)) return -1;
    memcpy(s->tx + s->tx_len, d, len);
    s->tx_len += len;
    s->tx[s->tx_len] = 0;
    return (int)len;
}

static uint32_t m_tcp_avail(int sid)
{
    if (sid < 0 || sid >= 4) return 0u;
    return g_socks[sid].rx_len - g_socks[sid].rx_off;
}

static int m_tcp_recv(int sid, void *out, uint32_t max_len)
{
    uint32_t av = m_tcp_avail(sid);
    if (av == 0u) return 0;
    uint32_t n = (av < max_len) ? av : max_len;
    memcpy(out, g_socks[sid].rx + g_socks[sid].rx_off, n);
    g_socks[sid].rx_off += n;
    return (int)n;
}

static int m_tcp_state(int sid)
{
    if (sid < 0 || sid >= 4) return 0;
    return g_socks[sid].st;
}

static void m_tcp_close(int sid)
{
    if (sid >= 0 && sid < 4)
        g_socks[sid].st = 0;
}

static int m_wm_vol(uint8_t v)
{
    g_vol = (v > 100u) ? 100u : v;
    return 0;
}

static int m_wm_mute(int m)
{
    g_mute = m ? 1 : 0;
    return 0;
}

static int m_player_get_info(pmod_player_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->state         = g_state;
    out->vol           = g_vol;
    out->mute          = (uint8_t)g_mute;
    out->usb_mounted   = g_usb_mounted;
    out->bits          = 16u;
    out->channels      = 2u;
    out->sample_rate   = 48000u;
    out->frames_played = g_frames;
    snprintf(out->url, sizeof(out->url), "%s", g_last_uri);
    snprintf(out->proto, sizeof(out->proto), "%s", g_proto_name);
    snprintf(out->title, sizeof(out->title), "%s", g_title);
    return 0;
}

static int m_player_play_uri(const char *uri)
{
    if (!uri) return -1;
    snprintf(g_last_uri, sizeof(g_last_uri), "%s", uri);
    snprintf(g_title, sizeof(g_title), "%s", uri);
    snprintf(g_proto_name, sizeof(g_proto_name), "%s", (strncmp(uri, "http://", 7) == 0) ? "http" : "usb");
    g_state  = 2;
    g_frames = 96000u;
    return 0;
}

static void m_player_pause(int pause)
{
    if (pause < 0)
        g_state = (g_state == 3) ? 2 : 3;
    else if (pause)
        g_state = 3;
    else if (g_state == 3)
        g_state = 2;
}

static void m_player_stop(void)
{
    g_state = 0;
}

static int m_usb_list_dir(const char *path,
                          void (*cb)(const char *name, uint32_t size, int is_dir, void *user),
                          void *user)
{
    if (!g_usb_mounted || !cb) return -1;
    if (strcmp(path, "/") == 0) {
        cb("Rock", 0u, 1, user);
        cb("tone.wav", 64000u, 0, user);
    } else if (strcmp(path, "/Rock") == 0) {
        cb("riff.flac", 128000u, 0, user);
    } else {
        return -1;
    }
    return 0;
}

static void push_cmd(int sid, const char *cmd)
{
    mock_sock_t *s = &g_socks[sid];
    s->tx_len = 0u;
    s->tx[0]  = 0;
    size_t n = strlen(cmd);
    assert(s->rx_len + n <= sizeof(s->rx));
    memcpy(s->rx + s->rx_len, cmd, n);
    s->rx_len += (uint32_t)n;
    g_proto->poll();
}

int main(void)
{
    pmod_kernel_api_t api;
    memset(&api, 0, sizeof(api));
    api.abi_ver          = PMOD_ABI_VER;
    api.api_size         = (uint32_t)sizeof(api);
    api.log_puts         = m_log_puts;
    api.time_us          = m_time_us;
    api.time_us64        = m_time_us64;
    api.crc32            = m_crc32;
    api.net_now_ms       = m_net_now_ms;
    api.net_get_mac      = m_net_get_mac;
    api.register_proto   = m_register_proto;
    api.net_tcp_listen   = m_tcp_listen;
    api.net_tcp_unlisten = m_tcp_unlisten;
    api.net_tcp_send     = m_tcp_send;
    api.net_tcp_recv     = m_tcp_recv;
    api.net_tcp_avail    = m_tcp_avail;
    api.net_tcp_state    = m_tcp_state;
    api.net_tcp_close    = m_tcp_close;
    api.wm8750_set_volume = m_wm_vol;
    api.wm8750_set_mute   = m_wm_mute;
    api.player_get_info  = m_player_get_info;
    api.player_play_uri  = m_player_play_uri;
    api.player_pause     = m_player_pause;
    api.player_stop      = m_player_stop;
    api.usb_list_dir     = m_usb_list_dir;

    assert(mpd_pmod_init(&api) == 0);
    assert(g_proto != 0 && strcmp(g_proto->name, "mpd") == 0);
    assert(g_proto->start == 0);
    assert(g_listen_port == 6600u);
    assert(g_accept_cb != 0);

    // Connect client 0
    memset(&g_socks[0], 0, sizeof(g_socks[0]));
    g_socks[0].st = 5;
    g_accept_cb(0, g_accept_ctx);
    assert(strcmp(g_socks[0].tx, "OK MPD 0.23.5\n") == 0);

    // Basic commands & directory browse
    push_cmd(0, "ping\n");
    assert(strcmp(g_socks[0].tx, "OK\n") == 0);

    push_cmd(0, "lsinfo\n");
    assert(strstr(g_socks[0].tx, "directory: Rock\n") != 0);
    assert(strstr(g_socks[0].tx, "file: tone.wav\nsize: 64000\n") != 0);

    push_cmd(0, "listallinfo\n");
    assert(strstr(g_socks[0].tx, "file: Rock/riff.flac\n") != 0);

    // Command list OK + add + setvol + play + status
    push_cmd(0, "command_list_ok_begin\n"
                "setvol 72\n"
                "add \"Rock/riff.flac\"\n"
                "addid \"http://192.0.2.1:8000/stream.mp3\"\n"
                "play 0\n"
                "status\n"
                "command_list_end\n");
    assert(g_vol == 72u);
    assert(strcmp(g_last_uri, "Rock/riff.flac") == 0);
    assert(strstr(g_socks[0].tx, "list_OK\n") != 0);
    assert(strstr(g_socks[0].tx, "Id: 2\n") != 0);
    assert(strstr(g_socks[0].tx, "volume: 72\n") != 0);
    assert(strstr(g_socks[0].tx, "state: play\n") != 0);
    assert(strstr(g_socks[0].tx, "elapsed: 2.000\n") != 0);
    assert(strstr(g_socks[0].tx, "OK\n") != 0);

    // Auto-advance when current track finishes (state drops to 0 externally)
    g_state = 0;
    g_proto->poll();
    assert(g_state == 2);
    assert(strcmp(g_last_uri, "http://192.0.2.1:8000/stream.mp3") == 0);

    push_cmd(0, "currentsong\n");
    assert(strstr(g_socks[0].tx, "file: http://192.0.2.1:8000/stream.mp3\n") != 0);
    assert(strstr(g_socks[0].tx, "Title: stream.mp3\nPos: 1\nId: 2\n") != 0);

    push_cmd(0, "pause 1\nstatus\n");
    assert(strstr(g_socks[0].tx, "state: pause\n") != 0);

    // Command list error ACK index test
    push_cmd(0, "command_list_begin\nping\nplay 99\nping\ncommand_list_end\n");
    assert(strstr(g_socks[0].tx, "ACK [2@1] {play}") != 0);
    assert(strstr(g_socks[0].tx, "OK\n") == 0);

    // First idle drains accumulated mixer event from setvol 72; next idle blocks until external change
    push_cmd(0, "idle mixer\n");
    assert(strcmp(g_socks[0].tx, "changed: mixer\nOK\n") == 0);
    push_cmd(0, "idle mixer\n");
    assert(g_socks[0].tx_len == 0u);
    g_vol = 88u;
    g_proto->poll();
    assert(strcmp(g_socks[0].tx, "changed: mixer\nOK\n") == 0);

    // Clear remaining player/playlist events then test idle + noidle
    push_cmd(0, "idle\n");
    assert(strstr(g_socks[0].tx, "OK\n") != 0);
    push_cmd(0, "idle\n");
    assert(g_socks[0].tx_len == 0u);
    push_cmd(0, "noidle\n");
    assert(strcmp(g_socks[0].tx, "OK\n") == 0);

    // Close client cleanly
    push_cmd(0, "close\n");
    assert(g_socks[0].st == 0);

    // Exit unregisters port 6600
    mpd_pmod_exit();
    assert(g_listen_port == 0u);

    printf("ALL M10 HOST UNIT TESTS PASSED (mpd.pmod)\n");
    return 0;
}
