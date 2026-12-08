// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 10: Loadable MPD Control Server Module (mpd.pmod, TCP port 6600)

#include "pmod_loader.h"

#ifdef PMOD_HOST_TEST
#define PMOD_INIT_FN mpd_pmod_init
#define PMOD_EXIT_FN mpd_pmod_exit
#else
#define PMOD_INIT_FN pmod_init
#define PMOD_EXIT_FN pmod_exit
#endif

#define MPD_PORT        6600u
#define MPD_MAX_CLIENTS 3
#define MPD_MAX_QUEUE   64
#define MPD_LINE_MAX    320u
#define MPD_MAX_ARGS    6

#define MPD_TCP_ESTABLISHED 5
#define MPD_TCP_CLOSE_WAIT  8

#define MPD_CHG_PLAYER   (1u << 0)
#define MPD_CHG_MIXER    (1u << 1)
#define MPD_CHG_PLAYLIST (1u << 2)
#define MPD_CHG_OPTIONS  (1u << 3)
#define MPD_CHG_OUTPUT   (1u << 4)
#define MPD_CHG_ALL      0x1Fu

typedef struct {
    char     uri[160];
    uint32_t id;
} mpd_qitem_t;

typedef struct {
    int      active;
    int      sock;
    int      in_idle;
    int      in_list;
    int      list_ok;
    int      list_failed;
    uint32_t list_idx;
    uint32_t idle_mask;
    uint32_t pending_chg;
    uint32_t line_len;
    char     line[MPD_LINE_MAX];
} mpd_client_t;

typedef struct {
    int  depth;
    char base[128];
} mpd_ls_ctx_t;

static const pmod_kernel_api_t *g_api = 0;

static mpd_client_t g_clients[MPD_MAX_CLIENTS];
static mpd_qitem_t  g_queue[MPD_MAX_QUEUE];
static uint32_t     g_qlen          = 0u;
static uint32_t     g_next_id       = 1u;
static uint32_t     g_pl_ver        = 1u;
static int32_t      g_cur_pos       = -1;
static int          g_repeat        = 0;
static int          g_random        = 0;
static int          g_single        = 0;
static int          g_consume       = 0;
static int          g_out_enabled   = 1;
static int          g_mpd_playing   = 0;
static uint32_t     g_boot_ms       = 0u;

static int          g_prev_state    = -1;
static int          g_prev_vol      = -1;
static int          g_prev_mute     = -1;

static char         g_tx[1536];
static uint32_t     g_tx_len        = 0u;
static int          g_tx_sock       = -1;

static void z_mem(void *dst, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (uint32_t i = 0u; i < n; i++)
        d[i] = 0u;
}

static uint32_t s_len(const char *s)
{
    uint32_t n = 0u;
    while (s && s[n])
        n++;
    return n;
}

static void s_copy(char *dst, uint32_t max_len, const char *src)
{
    uint32_t i = 0u;
    if (!max_len)
        return;
    while (src && src[i] && (i + 1u) < max_len) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static int s_eq(const char *a, const char *b)
{
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return (*a == 0 && *b == 0);
}

static int s_starts(const char *s, const char *pfx)
{
    while (*pfx) {
        if (*s++ != *pfx++)
            return 0;
    }
    return 1;
}

static int parse_int(const char *s, int32_t *out)
{
    if (!s || !s[0])
        return -1;
    int neg = 0;
    uint32_t i = 0u;
    if (s[0] == '-') {
        neg = 1;
        i = 1u;
    } else if (s[0] == '+') {
        i = 1u;
    }
    if (s[i] < '0' || s[i] > '9')
        return -1;
    int32_t v = 0;
    while (s[i] >= '0' && s[i] <= '9') {
        v = v * 10 + (int32_t)(s[i] - '0');
        i++;
    }
    if (s[i] != 0)
        return -1;
    *out = neg ? -v : v;
    return 0;
}

static uint32_t parse_u32_clamped(const char *s, int *ok)
{
    int32_t v = 0;
    if (parse_int(s, &v) != 0 || v < 0) {
        *ok = 0;
        return 0u;
    }
    *ok = 1;
    return (uint32_t)v;
}

static void tx_begin(int sock)
{
    g_tx_sock = sock;
    g_tx_len  = 0u;
}

static void tx_flush(void)
{
    if (!g_api || g_tx_sock < 0 || g_tx_len == 0u || !g_api->net_tcp_send) {
        g_tx_len = 0u;
        return;
    }
    (void)g_api->net_tcp_send(g_tx_sock, g_tx, g_tx_len);
    g_tx_len = 0u;
}

static void tx_puts(const char *s)
{
    if (!s)
        return;
    while (*s) {
        if (g_tx_len >= sizeof(g_tx))
            tx_flush();
        g_tx[g_tx_len++] = *s++;
    }
}

static void tx_u32(uint32_t v)
{
    char buf[12];
    int n = 0;
    if (v == 0u) {
        tx_puts("0");
        return;
    }
    while (v > 0u) {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0) {
        char ch[2] = { buf[--n], 0 };
        tx_puts(ch);
    }
}

static void tx_u32_pad3(uint32_t v)
{
    char b[4];
    b[0] = (char)('0' + ((v / 100u) % 10u));
    b[1] = (char)('0' + ((v / 10u) % 10u));
    b[2] = (char)('0' + (v % 10u));
    b[3] = 0;
    tx_puts(b);
}

static void tx_kv_str(const char *k, const char *v)
{
    tx_puts(k);
    tx_puts(": ");
    tx_puts(v ? v : "");
    tx_puts("\n");
}

static void tx_kv_u32(const char *k, uint32_t v)
{
    tx_puts(k);
    tx_puts(": ");
    tx_u32(v);
    tx_puts("\n");
}

static void notify_change(uint32_t mask)
{
    for (int i = 0; i < MPD_MAX_CLIENTS; i++) {
        if (g_clients[i].active)
            g_clients[i].pending_chg |= mask;
    }
}

static void flush_idle_if_ready(mpd_client_t *c)
{
    if (!c->active || !c->in_idle)
        return;
    uint32_t hit = c->pending_chg & c->idle_mask;
    if (hit == 0u)
        return;

    tx_begin(c->sock);
    if (hit & MPD_CHG_PLAYER)   tx_kv_str("changed", "player");
    if (hit & MPD_CHG_MIXER)    tx_kv_str("changed", "mixer");
    if (hit & MPD_CHG_PLAYLIST) tx_kv_str("changed", "playlist");
    if (hit & MPD_CHG_OPTIONS)  tx_kv_str("changed", "options");
    if (hit & MPD_CHG_OUTPUT)   tx_kv_str("changed", "output");
    tx_puts("OK\n");
    tx_flush();

    c->pending_chg &= ~hit;
    c->in_idle      = 0;
}

static void close_client(mpd_client_t *c)
{
    if (c->active && g_api && g_api->net_tcp_close && c->sock >= 0)
        g_api->net_tcp_close(c->sock);
    z_mem(c, sizeof(*c));
    c->sock = -1;
}

static int find_pos_by_id(uint32_t id)
{
    for (uint32_t i = 0u; i < g_qlen; i++) {
        if (g_queue[i].id == id)
            return (int)i;
    }
    return -1;
}

static const char *uri_basename(const char *uri)
{
    const char *base = uri;
    for (const char *p = uri; *p; p++) {
        if (*p == '/')
            base = p + 1;
    }
    return (*base) ? base : uri;
}

static void normalize_uri(const char *in, char *out, uint32_t max_len)
{
    if (s_starts(in, "file://"))
        in += 7;
    if (s_starts(in, "http://")) {
        s_copy(out, max_len, in);
        return;
    }
    if (in[0] == '/') {
        while (in[0] == '/' && in[1] == '/')
            in++;
        s_copy(out, max_len, in + 1);
    } else {
        s_copy(out, max_len, in);
    }
}

static int play_queue_pos(int32_t pos)
{
    if (pos < 0 || (uint32_t)pos >= g_qlen || !g_api || !g_api->player_play_uri)
        return -1;
    int rc = g_api->player_play_uri(g_queue[pos].uri);
    if (rc != 0)
        return rc;
    g_cur_pos     = pos;
    g_mpd_playing = 1;
    notify_change(MPD_CHG_PLAYER);
    return 0;
}

static void emit_qitem(const mpd_qitem_t *it, uint32_t pos)
{
    tx_kv_str("file", it->uri);
    tx_kv_str("Title", uri_basename(it->uri));
    tx_kv_u32("Pos", pos);
    tx_kv_u32("Id", it->id);
}

static void mpd_ls_cb(const char *name, uint32_t size, int is_dir, void *user)
{
    mpd_ls_ctx_t *lc = (mpd_ls_ctx_t *)user;
    char full[160];
    uint32_t p = 0u;
    if (lc->base[0]) {
        s_copy(full, sizeof(full), lc->base);
        p = s_len(full);
        if ((p + 1u) < sizeof(full)) {
            full[p++] = '/';
            full[p] = 0;
        }
    }
    s_copy(full + p, sizeof(full) - p, name);

    if (is_dir) {
        tx_kv_str("directory", full);
    } else {
        tx_kv_str("file", full);
        tx_kv_u32("size", size);
    }
}

typedef struct {
    mpd_ls_ctx_t *lc;
    char        (*subdirs)[128];
    uint32_t     *nsub;
    int           with_info;
} mpd_walk_ctx_t;

static void mpd_walk_cb(const char *name, uint32_t size, int is_dir, void *user)
{
    mpd_walk_ctx_t *wc = (mpd_walk_ctx_t *)user;
    char full[128];
    uint32_t p = 0u;
    if (wc->lc->base[0]) {
        s_copy(full, sizeof(full), wc->lc->base);
        p = s_len(full);
        if ((p + 1u) < sizeof(full)) {
            full[p++] = '/';
            full[p] = 0;
        }
    }
    s_copy(full + p, sizeof(full) - p, name);
    if (is_dir) {
        if (wc->with_info)
            tx_kv_str("directory", full);
        if (*wc->nsub < 8u) {
            s_copy(wc->subdirs[*wc->nsub], 128u, full);
            (*wc->nsub)++;
        }
    } else {
        tx_kv_str("file", full);
        if (wc->with_info)
            tx_kv_u32("size", size);
    }
}

static void mpd_listall_walk(const char *rel_dir, int with_info, int depth)
{
    if (depth > 3 || !g_api || !g_api->usb_list_dir)
        return;

    char fat_path[144];
    if (!rel_dir[0]) {
        fat_path[0] = '/';
        fat_path[1] = 0;
    } else {
        fat_path[0] = '/';
        s_copy(fat_path + 1, sizeof(fat_path) - 1u, rel_dir);
    }

    mpd_ls_ctx_t lc;
    lc.depth = depth;
    s_copy(lc.base, sizeof(lc.base), rel_dir);

    char subdirs[8][128];
    uint32_t nsub = 0u;
    mpd_walk_ctx_t wc = { .lc = &lc, .subdirs = subdirs, .nsub = &nsub, .with_info = with_info };
    if (g_api->usb_list_dir(fat_path, mpd_walk_cb, &wc) == 0) {
        for (uint32_t i = 0u; i < nsub; i++)
            mpd_listall_walk(subdirs[i], with_info, depth + 1);
    }
}

static void tx_ack(int code, uint32_t idx, const char *cmd, const char *msg)
{
    tx_puts("ACK [");
    tx_u32((uint32_t)code);
    tx_puts("@");
    tx_u32(idx);
    tx_puts("] {");
    tx_puts(cmd ? cmd : "");
    tx_puts("} ");
    tx_puts(msg ? msg : "error");
    tx_puts("\n");
}

static int tokenize_line(char *line, char *argv[MPD_MAX_ARGS])
{
    int argc = 0;
    char *p = line;
    while (*p && argc < MPD_MAX_ARGS) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        if (*p == '"') {
            p++;
            char *dst = p;
            argv[argc++] = dst;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1])
                    p++;
                *dst++ = *p++;
            }
            if (*p == '"')
                p++;
            *dst = 0;
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t')
                p++;
            if (*p)
                *p++ = 0;
        }
    }
    return argc;
}

static int exec_single_cmd(mpd_client_t *c, int argc, char *argv[MPD_MAX_ARGS])
{
    const char *cmd = argv[0];

    if (s_eq(cmd, "ping"))
        return 0;

    if (s_eq(cmd, "close"))
        return 1;

    if (s_eq(cmd, "commands")) {
        static const char *const cmds[] = {
            "add", "addid", "clear", "close", "command_list_begin",
            "command_list_end", "command_list_ok_begin", "commands", "consume",
            "currentsong", "decoders", "delete", "deleteid", "disableoutput",
            "enableoutput", "getvol", "idle", "listall", "listallinfo", "lsinfo",
            "next", "noidle", "notcommands", "outputs", "pause", "ping", "play",
            "playid", "playlistid", "playlistinfo", "plchanges", "previous",
            "random", "repeat", "setvol", "single", "stats", "status", "stop",
            "tagtypes", "toggleoutput", "urlhandlers", "volume"
        };
        for (uint32_t i = 0u; i < (uint32_t)(sizeof(cmds) / sizeof(cmds[0])); i++)
            tx_kv_str("command", cmds[i]);
        return 0;
    }

    if (s_eq(cmd, "notcommands"))
        return 0;

    if (s_eq(cmd, "tagtypes")) {
        tx_kv_str("tagtype", "Artist");
        tx_kv_str("tagtype", "Title");
        return 0;
    }

    if (s_eq(cmd, "urlhandlers")) {
        tx_kv_str("handler", "http://");
        tx_kv_str("handler", "file://");
        return 0;
    }

    if (s_eq(cmd, "decoders")) {
        static const char *const decs[] = { "wav", "pcm", "flac", "mp3" };
        for (uint32_t i = 0u; i < 4u; i++) {
            tx_kv_str("plugin", decs[i]);
            tx_kv_str("suffix", decs[i]);
        }
        if (g_api && g_api->api_size >= (uint32_t)(__builtin_offsetof(pmod_kernel_api_t, codec_list_exts) + sizeof(void *)) &&
            g_api->codec_list_exts) {
            char exts[256];
            exts[0] = 0;
            (void)g_api->codec_list_exts(exts, sizeof(exts));
            const char *p = exts;
            while (*p) {
                while (*p == ',' || *p == ' ') p++;
                if (!*p) break;
                char tok[24];
                uint32_t tl = 0u;
                while (*p && *p != ',' && *p != ' ' && tl + 1u < sizeof(tok))
                    tok[tl++] = *p++;
                tok[tl] = 0;
                if (tl && !s_eq(tok, "wav") && !s_eq(tok, "pcm") &&
                    !s_eq(tok, "flac") && !s_eq(tok, "mp3")) {
                    tx_kv_str("plugin", tok);
                    tx_kv_str("suffix", tok);
                }
            }
        }
        return 0;
    }

    if (s_eq(cmd, "outputs")) {
        tx_kv_u32("outputid", 0u);
        tx_kv_str("outputname", "PanoTune WM8750");
        tx_kv_u32("outputenabled", (uint32_t)g_out_enabled);
        return 0;
    }

    if (s_eq(cmd, "enableoutput") || s_eq(cmd, "disableoutput") || s_eq(cmd, "toggleoutput")) {
        int32_t oid = 0;
        if (argc < 2 || parse_int(argv[1], &oid) != 0 || oid != 0) {
            tx_ack(50, c->list_idx, cmd, "No such audio output");
            return -1;
        }
        if (s_eq(cmd, "enableoutput"))
            g_out_enabled = 1;
        else if (s_eq(cmd, "disableoutput"))
            g_out_enabled = 0;
        else
            g_out_enabled = !g_out_enabled;
        if (g_api->wm8750_set_mute)
            (void)g_api->wm8750_set_mute(!g_out_enabled);
        notify_change(MPD_CHG_OUTPUT | MPD_CHG_MIXER);
        return 0;
    }

    if (s_eq(cmd, "setvol")) {
        int32_t v = 0;
        if (argc < 2 || parse_int(argv[1], &v) != 0 || v < 0 || v > 100) {
            tx_ack(2, c->list_idx, cmd, "Invalid volume");
            return -1;
        }
        if (g_api->wm8750_set_volume)
            (void)g_api->wm8750_set_volume((uint8_t)v);
        g_prev_vol = v;
        notify_change(MPD_CHG_MIXER);
        return 0;
    }

    if (s_eq(cmd, "volume")) {
        int32_t dv = 0;
        if (argc < 2 || parse_int(argv[1], &dv) != 0) {
            tx_ack(2, c->list_idx, cmd, "Invalid delta");
            return -1;
        }
        pmod_player_info_t info;
        z_mem(&info, sizeof(info));
        (void)g_api->player_get_info(&info);
        int32_t nv = (int32_t)info.vol + dv;
        if (nv < 0) nv = 0;
        if (nv > 100) nv = 100;
        if (g_api->wm8750_set_volume)
            (void)g_api->wm8750_set_volume((uint8_t)nv);
        g_prev_vol = nv;
        notify_change(MPD_CHG_MIXER);
        return 0;
    }

    if (s_eq(cmd, "getvol")) {
        pmod_player_info_t info;
        z_mem(&info, sizeof(info));
        (void)g_api->player_get_info(&info);
        tx_kv_u32("volume", info.vol);
        return 0;
    }

    if (s_eq(cmd, "status")) {
        pmod_player_info_t info;
        z_mem(&info, sizeof(info));
        (void)g_api->player_get_info(&info);
        const char *st_s = (info.state == 3) ? "pause" :
                           ((info.state == 1 || info.state == 2) ? "play" : "stop");
        tx_kv_u32("volume", info.vol);
        tx_kv_u32("repeat", (uint32_t)g_repeat);
        tx_kv_u32("random", (uint32_t)g_random);
        tx_kv_u32("single", (uint32_t)g_single);
        tx_kv_u32("consume", (uint32_t)g_consume);
        tx_kv_str("partition", "default");
        tx_kv_u32("playlist", g_pl_ver);
        tx_kv_u32("playlistlength", g_qlen);
        tx_kv_str("mixrampdb", "0");
        tx_kv_str("state", st_s);
        if (info.state != 0) {
            uint32_t sr = info.sample_rate ? info.sample_rate : 48000u;
            uint32_t sec = info.frames_played / sr;
            uint32_t rem = info.frames_played % sr;
            uint32_t ms  = (rem * 1000u) / sr;
            if (g_cur_pos >= 0 && (uint32_t)g_cur_pos < g_qlen) {
                tx_kv_u32("song", (uint32_t)g_cur_pos);
                tx_kv_u32("songid", g_queue[g_cur_pos].id);
            }
            tx_puts("time: "); tx_u32(sec); tx_puts(":0\n");
            tx_puts("elapsed: "); tx_u32(sec); tx_puts("."); tx_u32_pad3(ms); tx_puts("\n");
            tx_puts("audio: ");
            tx_u32(sr); tx_puts(":");
            tx_u32(info.bits ? info.bits : 16u); tx_puts(":");
            tx_u32(info.channels ? info.channels : 2u); tx_puts("\n");
        }
        return 0;
    }

    if (s_eq(cmd, "currentsong")) {
        pmod_player_info_t info;
        z_mem(&info, sizeof(info));
        (void)g_api->player_get_info(&info);
        if (g_cur_pos >= 0 && (uint32_t)g_cur_pos < g_qlen && info.state != 0) {
            emit_qitem(&g_queue[g_cur_pos], (uint32_t)g_cur_pos);
        } else if (info.state != 0 && info.url[0]) {
            tx_kv_str("file", info.url);
            if (info.title[0])
                tx_kv_str("Title", info.title);
        }
        return 0;
    }

    if (s_eq(cmd, "stats")) {
        uint32_t now_ms = g_api->net_now_ms ? g_api->net_now_ms() : 0u;
        uint32_t up = (now_ms >= g_boot_ms) ? ((now_ms - g_boot_ms) / 1000u) : 0u;
        tx_kv_u32("artists", 0u);
        tx_kv_u32("albums", 0u);
        tx_kv_u32("songs", g_qlen);
        tx_kv_u32("uptime", up);
        tx_kv_u32("playtime", 0u);
        tx_kv_u32("db_playtime", 0u);
        tx_kv_u32("db_update", 0u);
        return 0;
    }

    if (s_eq(cmd, "clear")) {
        g_qlen    = 0u;
        g_cur_pos = -1;
        g_pl_ver++;
        if (g_mpd_playing) {
            g_mpd_playing = 0;
            g_api->player_stop();
            notify_change(MPD_CHG_PLAYER);
        }
        notify_change(MPD_CHG_PLAYLIST);
        return 0;
    }

    if (s_eq(cmd, "add") || s_eq(cmd, "addid")) {
        if (argc < 2 || !argv[1][0]) {
            tx_ack(2, c->list_idx, cmd, "Missing URI");
            return -1;
        }
        if (g_qlen >= MPD_MAX_QUEUE) {
            tx_ack(54, c->list_idx, cmd, "Playlist is full");
            return -1;
        }
        uint32_t ins = g_qlen;
        if (s_eq(cmd, "addid") && argc >= 3) {
            int ok = 0;
            uint32_t p = parse_u32_clamped(argv[2], &ok);
            if (!ok || p > g_qlen) {
                tx_ack(2, c->list_idx, cmd, "Bad position");
                return -1;
            }
            ins = p;
        }
        for (uint32_t i = g_qlen; i > ins; i--)
            g_queue[i] = g_queue[i - 1u];
        normalize_uri(argv[1], g_queue[ins].uri, sizeof(g_queue[ins].uri));
        g_queue[ins].id = g_next_id++;
        g_qlen++;
        if (g_cur_pos >= (int32_t)ins)
            g_cur_pos++;
        g_pl_ver++;
        notify_change(MPD_CHG_PLAYLIST);
        if (s_eq(cmd, "addid"))
            tx_kv_u32("Id", g_queue[ins].id);
        return 0;
    }

    if (s_eq(cmd, "delete") || s_eq(cmd, "deleteid")) {
        if (argc < 2) {
            tx_ack(2, c->list_idx, cmd, "Missing arg");
            return -1;
        }
        int32_t idx = -1;
        if (s_eq(cmd, "delete")) {
            int ok = 0;
            uint32_t p = parse_u32_clamped(argv[1], &ok);
            if (!ok || p >= g_qlen) {
                tx_ack(2, c->list_idx, cmd, "Bad song index");
                return -1;
            }
            idx = (int32_t)p;
        } else {
            int ok = 0;
            uint32_t id = parse_u32_clamped(argv[1], &ok);
            idx = ok ? find_pos_by_id(id) : -1;
            if (idx < 0) {
                tx_ack(50, c->list_idx, cmd, "No such song");
                return -1;
            }
        }
        if (idx == g_cur_pos && g_mpd_playing) {
            g_mpd_playing = 0;
            g_api->player_stop();
            g_cur_pos = -1;
            notify_change(MPD_CHG_PLAYER);
        } else if (idx < g_cur_pos) {
            g_cur_pos--;
        }
        for (uint32_t i = (uint32_t)idx; i + 1u < g_qlen; i++)
            g_queue[i] = g_queue[i + 1u];
        g_qlen--;
        g_pl_ver++;
        notify_change(MPD_CHG_PLAYLIST);
        return 0;
    }

    if (s_eq(cmd, "playlistinfo") || s_eq(cmd, "plchanges")) {
        if (s_eq(cmd, "playlistinfo") && argc >= 2) {
            int ok = 0;
            uint32_t p = parse_u32_clamped(argv[1], &ok);
            if (!ok || p >= g_qlen) {
                tx_ack(2, c->list_idx, cmd, "Bad song index");
                return -1;
            }
            emit_qitem(&g_queue[p], p);
            return 0;
        }
        for (uint32_t i = 0u; i < g_qlen; i++)
            emit_qitem(&g_queue[i], i);
        return 0;
    }

    if (s_eq(cmd, "playlistid")) {
        if (argc < 2) {
            for (uint32_t i = 0u; i < g_qlen; i++)
                emit_qitem(&g_queue[i], i);
            return 0;
        }
        int ok = 0;
        uint32_t id = parse_u32_clamped(argv[1], &ok);
        int idx = ok ? find_pos_by_id(id) : -1;
        if (idx < 0) {
            tx_ack(50, c->list_idx, cmd, "No such song");
            return -1;
        }
        emit_qitem(&g_queue[idx], (uint32_t)idx);
        return 0;
    }

    if (s_eq(cmd, "play")) {
        pmod_player_info_t info;
        z_mem(&info, sizeof(info));
        (void)g_api->player_get_info(&info);
        if (argc < 2) {
            if (info.state == 3) {
                g_api->player_pause(0);
                notify_change(MPD_CHG_PLAYER);
                return 0;
            }
            if (g_qlen == 0u)
                return 0;
            int32_t target = (g_cur_pos >= 0 && (uint32_t)g_cur_pos < g_qlen) ? g_cur_pos : 0;
            if (play_queue_pos(target) != 0) {
                tx_ack(50, c->list_idx, cmd, "Playback failed");
                return -1;
            }
            return 0;
        }
        int ok = 0;
        uint32_t pos = parse_u32_clamped(argv[1], &ok);
        if (!ok || pos >= g_qlen) {
            tx_ack(2, c->list_idx, cmd, "Bad song index");
            return -1;
        }
        if (play_queue_pos((int32_t)pos) != 0) {
            tx_ack(50, c->list_idx, cmd, "Playback failed");
            return -1;
        }
        return 0;
    }

    if (s_eq(cmd, "playid")) {
        if (argc < 2)
            return 0;
        int ok = 0;
        uint32_t id = parse_u32_clamped(argv[1], &ok);
        int idx = ok ? find_pos_by_id(id) : -1;
        if (idx < 0) {
            tx_ack(50, c->list_idx, cmd, "No such song");
            return -1;
        }
        if (play_queue_pos((int32_t)idx) != 0) {
            tx_ack(50, c->list_idx, cmd, "Playback failed");
            return -1;
        }
        return 0;
    }

    if (s_eq(cmd, "pause")) {
        if (argc >= 2) {
            int32_t p = 0;
            if (parse_int(argv[1], &p) != 0 || (p != 0 && p != 1)) {
                tx_ack(2, c->list_idx, cmd, "Boolean expected");
                return -1;
            }
            g_api->player_pause(p);
        } else {
            g_api->player_pause(-1);
        }
        notify_change(MPD_CHG_PLAYER);
        return 0;
    }

    if (s_eq(cmd, "stop")) {
        g_mpd_playing = 0;
        g_api->player_stop();
        notify_change(MPD_CHG_PLAYER);
        return 0;
    }

    if (s_eq(cmd, "next") || s_eq(cmd, "previous")) {
        if (g_qlen == 0u)
            return 0;
        int32_t nxt = g_cur_pos;
        if (s_eq(cmd, "next")) {
            nxt = (nxt < 0) ? 0 : (nxt + 1);
            if ((uint32_t)nxt >= g_qlen) {
                if (g_repeat)
                    nxt = 0;
                else {
                    g_mpd_playing = 0;
                    g_api->player_stop();
                    notify_change(MPD_CHG_PLAYER);
                    return 0;
                }
            }
        } else {
            nxt = (nxt <= 0) ? (g_repeat ? (int32_t)(g_qlen - 1u) : 0) : (nxt - 1);
        }
        if (play_queue_pos(nxt) != 0) {
            tx_ack(50, c->list_idx, cmd, "Playback failed");
            return -1;
        }
        return 0;
    }

    if (s_eq(cmd, "repeat") || s_eq(cmd, "random") || s_eq(cmd, "single") || s_eq(cmd, "consume")) {
        int32_t b = 0;
        if (argc < 2 || parse_int(argv[1], &b) != 0 || (b != 0 && b != 1)) {
            tx_ack(2, c->list_idx, cmd, "Boolean expected");
            return -1;
        }
        if (s_eq(cmd, "repeat"))  g_repeat  = b;
        if (s_eq(cmd, "random"))  g_random  = b;
        if (s_eq(cmd, "single"))  g_single  = b;
        if (s_eq(cmd, "consume")) g_consume = b;
        notify_change(MPD_CHG_OPTIONS);
        return 0;
    }

    if (s_eq(cmd, "lsinfo") || s_eq(cmd, "listall") || s_eq(cmd, "listallinfo")) {
        pmod_player_info_t info;
        z_mem(&info, sizeof(info));
        (void)g_api->player_get_info(&info);
        if (!info.usb_mounted)
            return 0;

        char rel[128];
        rel[0] = 0;
        if (argc >= 2 && argv[1][0] && !s_eq(argv[1], "/"))
            normalize_uri(argv[1], rel, sizeof(rel));

        if (s_eq(cmd, "lsinfo")) {
            char fat_path[144];
            if (!rel[0]) {
                fat_path[0] = '/';
                fat_path[1] = 0;
            } else {
                fat_path[0] = '/';
                s_copy(fat_path + 1, sizeof(fat_path) - 1u, rel);
            }
            mpd_ls_ctx_t lc;
            lc.depth = 0;
            s_copy(lc.base, sizeof(lc.base), rel);
            (void)g_api->usb_list_dir(fat_path, mpd_ls_cb, &lc);
        } else {
            mpd_listall_walk(rel, s_eq(cmd, "listallinfo"), 0);
        }
        return 0;
    }

    tx_ack(5, c->list_idx, cmd, "unknown command");
    return -1;
}

static uint32_t parse_idle_subsys(const char *s)
{
    if (s_eq(s, "player"))   return MPD_CHG_PLAYER;
    if (s_eq(s, "mixer"))    return MPD_CHG_MIXER;
    if (s_eq(s, "playlist")) return MPD_CHG_PLAYLIST;
    if (s_eq(s, "options"))  return MPD_CHG_OPTIONS;
    if (s_eq(s, "output"))   return MPD_CHG_OUTPUT;
    return 0u;
}

static void handle_line(mpd_client_t *c, char *line)
{
    char *argv[MPD_MAX_ARGS];
    int argc = tokenize_line(line, argv);
    if (argc == 0)
        return;

    const char *cmd = argv[0];

    if (c->in_idle) {
        if (s_eq(cmd, "noidle")) {
            c->in_idle = 0;
            tx_begin(c->sock);
            tx_puts("OK\n");
            tx_flush();
        } else {
            close_client(c);
        }
        return;
    }

    if (c->in_list) {
        if (s_eq(cmd, "command_list_end")) {
            int failed = c->list_failed;
            c->in_list     = 0;
            c->list_ok     = 0;
            c->list_failed = 0;
            c->list_idx    = 0u;
            if (!failed) {
                tx_begin(c->sock);
                tx_puts("OK\n");
                tx_flush();
            }
            return;
        }
        if (c->list_failed)
            return;
        tx_begin(c->sock);
        int rc = exec_single_cmd(c, argc, argv);
        if (rc > 0) {
            tx_flush();
            close_client(c);
            return;
        }
        if (rc < 0) {
            tx_flush();
            c->list_failed = 1;
            return;
        }
        if (c->list_ok)
            tx_puts("list_OK\n");
        tx_flush();
        c->list_idx++;
        return;
    }

    if (s_eq(cmd, "command_list_begin") || s_eq(cmd, "command_list_ok_begin")) {
        c->in_list     = 1;
        c->list_ok     = s_eq(cmd, "command_list_ok_begin") ? 1 : 0;
        c->list_failed = 0;
        c->list_idx    = 0u;
        return;
    }

    if (s_eq(cmd, "idle")) {
        uint32_t mask = 0u;
        if (argc <= 1) {
            mask = MPD_CHG_ALL;
        } else {
            for (int i = 1; i < argc; i++)
                mask |= parse_idle_subsys(argv[i]);
        }
        c->in_idle   = 1;
        c->idle_mask = mask;
        flush_idle_if_ready(c);
        return;
    }

    tx_begin(c->sock);
    int rc = exec_single_cmd(c, argc, argv);
    if (rc == 0)
        tx_puts("OK\n");
    tx_flush();
    if (rc > 0)
        close_client(c);
}

static void mpd_on_accept(int sock_id, void *ctx)
{
    (void)ctx;
    int free_idx = -1;
    for (int i = 0; i < MPD_MAX_CLIENTS; i++) {
        if (!g_clients[i].active) {
            free_idx = i;
            break;
        }
    }
    if (free_idx < 0) {
        if (g_api && g_api->net_tcp_close)
            g_api->net_tcp_close(sock_id);
        return;
    }
    mpd_client_t *c = &g_clients[free_idx];
    z_mem(c, sizeof(*c));
    c->active = 1;
    c->sock   = sock_id;
    tx_begin(sock_id);
    tx_puts("OK MPD 0.23.5\n");
    tx_flush();
}

static void mpd_stop(void)
{
    if (g_api && g_api->net_tcp_unlisten)
        g_api->net_tcp_unlisten(MPD_PORT);
    for (int i = 0; i < MPD_MAX_CLIENTS; i++)
        close_client(&g_clients[i]);
}

static void mpd_poll(void)
{
    if (!g_api || !g_api->player_get_info)
        return;

    pmod_player_info_t info;
    z_mem(&info, sizeof(info));
    (void)g_api->player_get_info(&info);

    if (g_prev_vol >= 0 && (int)info.vol != g_prev_vol)
        notify_change(MPD_CHG_MIXER);
    if (g_prev_mute >= 0 && (int)info.mute != g_prev_mute)
        notify_change(MPD_CHG_MIXER);
    if (g_prev_state >= 0 && info.state != g_prev_state)
        notify_change(MPD_CHG_PLAYER);

    g_prev_vol   = (int)info.vol;
    g_prev_mute  = (int)info.mute;
    g_prev_state = info.state;

    if (g_mpd_playing && info.state == 0) {
        g_mpd_playing = 0;
        if (g_consume && g_cur_pos >= 0 && (uint32_t)g_cur_pos < g_qlen) {
            for (uint32_t i = (uint32_t)g_cur_pos; i + 1u < g_qlen; i++)
                g_queue[i] = g_queue[i + 1u];
            g_qlen--;
            g_pl_ver++;
            notify_change(MPD_CHG_PLAYLIST);
            g_cur_pos--;
        }
        if (!g_single && g_qlen > 0u) {
            int32_t nxt = g_cur_pos + 1;
            if ((uint32_t)nxt < g_qlen) {
                (void)play_queue_pos(nxt);
            } else if (g_repeat) {
                (void)play_queue_pos(0);
            }
        } else if (g_single && g_repeat && g_cur_pos >= 0 && (uint32_t)g_cur_pos < g_qlen) {
            (void)play_queue_pos(g_cur_pos);
        }
    }

    for (int i = 0; i < MPD_MAX_CLIENTS; i++) {
        mpd_client_t *c = &g_clients[i];
        if (!c->active)
            continue;

        int st = g_api->net_tcp_state ? g_api->net_tcp_state(c->sock) : 0;
        if (st != MPD_TCP_ESTABLISHED && st != MPD_TCP_CLOSE_WAIT) {
            close_client(c);
            continue;
        }

        uint8_t rx[128];
        while (c->active && g_api->net_tcp_avail && g_api->net_tcp_avail(c->sock) > 0u) {
            int got = g_api->net_tcp_recv(c->sock, rx, sizeof(rx));
            if (got <= 0)
                break;
            for (int k = 0; k < got && c->active; k++) {
                char ch = (char)rx[k];
                if (ch == '\r')
                    continue;
                if (ch == '\n') {
                    c->line[c->line_len] = 0;
                    c->line_len = 0u;
                    handle_line(c, c->line);
                } else if ((c->line_len + 1u) < MPD_LINE_MAX) {
                    c->line[c->line_len++] = ch;
                }
            }
        }

        if (!c->active)
            continue;

        flush_idle_if_ready(c);

        st = g_api->net_tcp_state ? g_api->net_tcp_state(c->sock) : 0;
        if (st == MPD_TCP_CLOSE_WAIT && g_api->net_tcp_avail(c->sock) == 0u)
            close_client(c);
    }
}

static const pmod_proto_ops_t g_mpd_proto = {
    .name  = "mpd",
    .start = 0,
    .stop  = mpd_stop,
    .poll  = mpd_poll
};

int PMOD_INIT_FN(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    if (api->api_size < sizeof(pmod_kernel_api_t) ||
        !api->net_tcp_listen || !api->net_tcp_unlisten ||
        !api->player_get_info || !api->player_play_uri)
        return -2;

    g_api = api;
    z_mem(g_clients, sizeof(g_clients));
    for (int i = 0; i < MPD_MAX_CLIENTS; i++)
        g_clients[i].sock = -1;
    z_mem(g_queue, sizeof(g_queue));
    g_qlen        = 0u;
    g_next_id     = 1u;
    g_pl_ver      = 1u;
    g_cur_pos     = -1;
    g_repeat      = 0;
    g_random      = 0;
    g_single      = 0;
    g_consume     = 0;
    g_out_enabled = 1;
    g_mpd_playing = 0;
    g_boot_ms     = api->net_now_ms ? api->net_now_ms() : 0u;
    g_prev_state  = -1;
    g_prev_vol    = -1;
    g_prev_mute   = -1;

    if (api->net_tcp_listen(MPD_PORT, mpd_on_accept, 0) != 0)
        return -3;
    if (api->register_proto(&g_mpd_proto) != 0) {
        if (api->net_tcp_unlisten)
            api->net_tcp_unlisten(MPD_PORT);
        return -4;
    }
    if (api->log_puts)
        api->log_puts("MPD_PMOD INIT OK\n");
    return 0;
}

void PMOD_EXIT_FN(void)
{
    mpd_stop();
    g_api = 0;
}
