// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime RV32IMC ELF32 Relocatable Module (*.pmod) Loader (REQ-MOD-001)

#include "pmod_loader.h"
#include "panotune_regs.h"

#define ET_REL      1u
#define EM_RISCV    243u
#define SHT_PROGBITS 1u
#define SHT_SYMTAB   2u
#define SHT_STRTAB   3u
#define SHT_RELA     4u
#define SHT_NOBITS   8u
#define SHF_ALLOC    2u

#define R_RISCV_32           1u
#define R_RISCV_BRANCH       16u
#define R_RISCV_JAL          17u
#define R_RISCV_CALL         18u
#define R_RISCV_CALL_PLT     19u
#define R_RISCV_PCREL_HI20   23u
#define R_RISCV_PCREL_LO12_I 24u
#define R_RISCV_PCREL_LO12_S 25u
#define R_RISCV_HI20         26u
#define R_RISCV_LO12_I       27u
#define R_RISCV_LO12_S       28u
#define R_RISCV_ALIGN        43u
#define R_RISCV_RVC_BRANCH   44u
#define R_RISCV_RVC_JUMP     45u
#define R_RISCV_RELAX        51u
#define R_RISCV_32_PCREL     57u

typedef struct __attribute__((packed)) {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} elf32_ehdr_t;

typedef struct __attribute__((packed)) {
    uint32_t sh_name;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_addr;
    uint32_t sh_offset;
    uint32_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint32_t sh_addralign;
    uint32_t sh_entsize;
} elf32_shdr_t;

typedef struct __attribute__((packed)) {
    uint32_t st_name;
    uint32_t st_value;
    uint32_t st_size;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
} elf32_sym_t;

typedef struct __attribute__((packed)) {
    uint32_t r_offset;
    uint32_t r_info;
    int32_t  r_addend;
} elf32_rela_t;

#define PMOD_MAX_PCREL 16384u
#define PMOD_MAX_SECS  64u

static pmod_mgr_t *g_active_mgr = 0;
static int         g_loading_slot = -1;
static uint32_t    g_pcrel_p[PMOD_MAX_PCREL];
static int32_t     g_pcrel_v[PMOD_MAX_PCREL];

static void *k_memcpy(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0u; i < n; i++)
        d[i] = s[i];
    return dst;
}

static void *k_memset(void *dst, int c, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (uint32_t i = 0u; i < n; i++)
        d[i] = (uint8_t)c;
    return dst;
}

static void *k_memmove(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (uint32_t i = 0u; i < n; i++)
            d[i] = s[i];
    } else if (d > s) {
        for (uint32_t i = n; i > 0u; i--)
            d[i - 1u] = s[i - 1u];
    }
    return dst;
}

static int k_memcmp(const void *a, const void *b, uint32_t n)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (uint32_t i = 0u; i < n; i++) {
        if (pa[i] != pb[i])
            return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

static void copy_name(char *dst, const char *src, uint32_t max_len)
{
    uint32_t i = 0u;
    while (src && src[i] && (i + 1u) < max_len) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return (*a == 0 && *b == 0);
}

static int str_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb)
            return 0;
    }
    return (*a == 0 && *b == 0);
}

static int csv_has_ci(const char *csv, const char *tok)
{
    if (!csv || !tok || !tok[0])
        return 0;
    const char *p = csv;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        const char *q = tok;
        int match = 1;
        while (*p && *p != ',' && *p != ' ' && *p != '\t') {
            char ca = *p++;
            char cb = *q;
            if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
            if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
            if (cb == 0 || ca != cb) {
                match = 0;
                while (*p && *p != ',' && *p != ' ' && *p != '\t')
                    p++;
                break;
            }
            q++;
        }
        if (match && *q == 0)
            return 1;
    }
    return 0;
}

static uint32_t k_time_us(void)
{
#ifndef PMOD_HOST_TEST
    return REG_TIME_US_LO;
#else
    return 0u;
#endif
}

static uint32_t k_crc32(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static int k_register_codec(const pmod_codec_ops_t *ops)
{
    if (!g_active_mgr || !ops || !ops->name)
        return -1;
    copy_name(g_active_mgr->codec_name, ops->name, sizeof(g_active_mgr->codec_name));
    g_active_mgr->codec_overrides++;

    /* Preserve backwards compatibility with minimal V1 codecs (name + probe only). */
    if (ops->ops_size < (uint32_t)sizeof(pmod_codec_ops_t) || !ops->decode)
        return 0;

    int free_idx = -1;
    for (int i = 0; i < (int)PMOD_MAX_CODECS; i++) {
        pmod_codec_entry_t *ce = &g_active_mgr->codecs[i];
        if (ce->active && ce->ops && ce->ops->name && str_eq_ci(ce->ops->name, ops->name)) {
            if (g_active_mgr->on_codec_unload && ce->ops != ops)
                g_active_mgr->on_codec_unload(ce->ops);
            ce->ops      = ops;
            ce->slot_idx = (g_loading_slot >= 0) ? (uint8_t)g_loading_slot : 0xFFu;
            return 0;
        }
        if (!ce->active && free_idx < 0)
            free_idx = i;
    }
    if (free_idx < 0)
        return -2;
    g_active_mgr->codecs[free_idx].active   = 1u;
    g_active_mgr->codecs[free_idx].slot_idx = (g_loading_slot >= 0) ? (uint8_t)g_loading_slot : 0xFFu;
    g_active_mgr->codecs[free_idx].ops      = ops;
    return 0;
}

static int k_register_proto(const pmod_proto_ops_t *ops)
{
    if (!g_active_mgr || !ops || !ops->name)
        return -1;
    copy_name(g_active_mgr->proto_name, ops->name, sizeof(g_active_mgr->proto_name));
    g_active_mgr->proto_overrides++;

    int free_idx = -1;
    for (int i = 0; i < (int)PMOD_MAX_PROTOS; i++) {
        pmod_proto_entry_t *pe = &g_active_mgr->protos[i];
        if (pe->active && pe->ops && pe->ops->name && str_eq(pe->ops->name, ops->name)) {
            if (pe->running && pe->ops->stop)
                pe->ops->stop();
            pe->ops      = ops;
            pe->slot_idx = (g_loading_slot >= 0) ? (uint8_t)g_loading_slot : 0xFFu;
            pe->running  = (ops->start == 0) ? 1u : 0u;
            return 0;
        }
        if (!pe->active && free_idx < 0)
            free_idx = i;
    }
    if (free_idx < 0)
        return -2;
    g_active_mgr->protos[free_idx].active   = 1u;
    g_active_mgr->protos[free_idx].slot_idx = (g_loading_slot >= 0) ? (uint8_t)g_loading_slot : 0xFFu;
    g_active_mgr->protos[free_idx].running  = (ops->start == 0) ? 1u : 0u;
    g_active_mgr->protos[free_idx].ops      = ops;
    return 0;
}

static int k_register_image(const pmod_image_ops_t *ops)
{
    if (!g_active_mgr || !ops || !ops->name || !ops->probe || !ops->decode_rgb565)
        return -1;
    int free_idx = -1;
    for (int i = 0; i < (int)PMOD_MAX_IMAGES; i++) {
        pmod_image_entry_t *ie = &g_active_mgr->images[i];
        if (ie->active && ie->ops && ie->ops->name && str_eq_ci(ie->ops->name, ops->name)) {
            ie->ops      = ops;
            ie->slot_idx = (g_loading_slot >= 0) ? (uint8_t)g_loading_slot : 0xFFu;
            return 0;
        }
        if (!ie->active && free_idx < 0)
            free_idx = i;
    }
    if (free_idx < 0)
        return -2;
    g_active_mgr->images[free_idx].active   = 1u;
    g_active_mgr->images[free_idx].slot_idx = (g_loading_slot >= 0) ? (uint8_t)g_loading_slot : 0xFFu;
    g_active_mgr->images[free_idx].ops      = ops;
    return 0;
}

static int k_register_tls(const pmod_tls_ops_t *ops)
{
    if (!g_active_mgr || !ops || !ops->connect || !ops->poll_handshake ||
        !ops->send || !ops->recv || !ops->close)
        return -1;
    g_active_mgr->tls_ops      = ops;
    g_active_mgr->tls_active   = 1u;
    g_active_mgr->tls_slot_idx = (g_loading_slot >= 0) ? (uint8_t)g_loading_slot : 0xFFu;
    return 0;
}

static int k_tls_available(void)
{
    return (g_active_mgr && g_active_mgr->tls_active && g_active_mgr->tls_ops) ? 1 : 0;
}

static int k_tls_connect(uint32_t ip, uint16_t port, const char *hostname)
{
    return pmod_tls_connect(g_active_mgr, ip, port, hostname);
}

static int k_tls_poll_handshake(int handle)
{
    return pmod_tls_poll_handshake(g_active_mgr, handle);
}

static int k_tls_send(int handle, const void *buf, uint32_t len)
{
    return pmod_tls_send(g_active_mgr, handle, buf, len);
}

static int k_tls_recv(int handle, void *buf, uint32_t max_len)
{
    return pmod_tls_recv(g_active_mgr, handle, buf, max_len);
}

static uint32_t k_tls_avail(int handle)
{
    return pmod_tls_avail(g_active_mgr, handle);
}

static int k_tls_state(int handle)
{
    return pmod_tls_state(g_active_mgr, handle);
}

static void k_tls_close(int handle)
{
    pmod_tls_close(g_active_mgr, handle);
}

static uint32_t rd32_u(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32_u(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static uint16_t rd16_u(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void wr16_u(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

void pmod_mgr_init(pmod_mgr_t *mgr, void (*log_puts_fn)(const char *s))
{
    uint8_t *p = (uint8_t *)mgr;
    for (uint32_t i = 0; i < sizeof(*mgr); i++)
        p[i] = 0u;
    g_active_mgr            = mgr;
    mgr->arena_next         = PMOD_ARENA_BASE;
    mgr->api.abi_ver        = PMOD_ABI_VER;
    mgr->api.log_puts       = log_puts_fn;
    mgr->api.time_us        = k_time_us;
    mgr->api.crc32          = k_crc32;
    mgr->api.register_codec = k_register_codec;
    mgr->api.register_proto = k_register_proto;
    mgr->api.register_image = k_register_image;
    mgr->api.register_tls   = k_register_tls;
    mgr->api.tls_available  = k_tls_available;
    mgr->api.tls_connect    = k_tls_connect;
    mgr->api.tls_poll_handshake = k_tls_poll_handshake;
    mgr->api.tls_send       = k_tls_send;
    mgr->api.tls_recv       = k_tls_recv;
    mgr->api.tls_avail      = k_tls_avail;
    mgr->api.tls_state      = k_tls_state;
    mgr->api.tls_close      = k_tls_close;
    mgr->api.api_size       = (uint32_t)sizeof(mgr->api);
}

void pmod_mgr_set_net_api(pmod_mgr_t *mgr, const pmod_kernel_api_t *net_api)
{
    if (!mgr || !net_api)
        return;
    mgr->api.api_size               = (uint32_t)sizeof(mgr->api);
    mgr->api.time_us64              = net_api->time_us64;
    mgr->api.net_now_ms             = net_api->net_now_ms;
    mgr->api.net_get_mac            = net_api->net_get_mac;
    mgr->api.net_parse_ipv4         = net_api->net_parse_ipv4;
    mgr->api.net_dns_resolve        = net_api->net_dns_resolve;
    mgr->api.net_udp_bind           = net_api->net_udp_bind;
    mgr->api.net_udp_unbind         = net_api->net_udp_unbind;
    mgr->api.net_udp_send           = net_api->net_udp_send;
    mgr->api.net_tcp_connect        = net_api->net_tcp_connect;
    mgr->api.net_tcp_listen         = net_api->net_tcp_listen;
    mgr->api.net_tcp_send           = net_api->net_tcp_send;
    mgr->api.net_tcp_recv           = net_api->net_tcp_recv;
    mgr->api.net_tcp_peek           = net_api->net_tcp_peek;
    mgr->api.net_tcp_avail          = net_api->net_tcp_avail;
    mgr->api.net_tcp_tx_free        = net_api->net_tcp_tx_free;
    mgr->api.net_tcp_state          = net_api->net_tcp_state;
    mgr->api.net_tcp_close          = net_api->net_tcp_close;
    mgr->api.net_tcp_abort          = net_api->net_tcp_abort;
    mgr->api.stream_reset           = net_api->stream_reset;
    mgr->api.stream_set_title       = net_api->stream_set_title;
    mgr->api.stream_set_hint        = net_api->stream_set_hint;
    mgr->api.stream_push_bytes      = net_api->stream_push_bytes;
    mgr->api.stream_in_free         = net_api->stream_in_free;
    mgr->api.stream_stop            = net_api->stream_stop;
    mgr->api.stream_get_dma_fill    = net_api->stream_get_dma_fill;
    mgr->api.stream_get_dma_size    = net_api->stream_get_dma_size;
    mgr->api.audio_dma_slip         = net_api->audio_dma_slip;
    mgr->api.audio_dma_frames_played = net_api->audio_dma_frames_played;
    mgr->api.wm8750_set_volume      = net_api->wm8750_set_volume;
    mgr->api.wm8750_set_mute        = net_api->wm8750_set_mute;
    mgr->api.net_tcp_unlisten       = net_api->net_tcp_unlisten;
    mgr->api.player_get_info        = net_api->player_get_info;
    mgr->api.player_play_uri        = net_api->player_play_uri;
    mgr->api.player_pause           = net_api->player_pause;
    mgr->api.player_stop            = net_api->player_stop;
    mgr->api.usb_list_dir           = net_api->usb_list_dir;
    mgr->api.stream_set_eos         = net_api->stream_set_eos;
    mgr->api.stream_in_avail        = net_api->stream_in_avail;
    mgr->api.stream_get_bytes_in    = net_api->stream_get_bytes_in;
    mgr->api.net_get_ip             = net_api->net_get_ip;
    mgr->api.net_mdns_register_svc  = net_api->net_mdns_register_svc;
    mgr->api.stream_set_hint_name   = net_api->stream_set_hint_name;
    mgr->api.codec_has              = net_api->codec_has;
    mgr->api.codec_list_exts        = net_api->codec_list_exts;
    mgr->api.net_poll_rx            = net_api->net_poll_rx;
    mgr->api.codec_scratch          = net_api->codec_scratch;
    mgr->api.codec_scratch_size     = net_api->codec_scratch_size;
    mgr->api.stream_get_mono_mode   = net_api->stream_get_mono_mode;
    mgr->api.stream_set_artist      = net_api->stream_set_artist;
    mgr->api.stream_set_album       = net_api->stream_set_album;
    mgr->api.device_get_name        = net_api->device_get_name;
    mgr->api.device_get_hostname    = net_api->device_get_hostname;
    mgr->api.image_has              = net_api->image_has;
    mgr->api.art_decode             = net_api->art_decode;
    mgr->api.img_scratch            = net_api->img_scratch;
    mgr->api.img_scratch_size       = net_api->img_scratch_size;
    mgr->api.clock_now_utc          = net_api->clock_now_utc;
    mgr->api.ssl_enum_ca_files      = net_api->ssl_enum_ca_files;
    mgr->api.tls_scratch                = net_api->tls_scratch;
    mgr->api.tls_scratch_size           = net_api->tls_scratch_size;
    mgr->api.hw_crypto_caps             = net_api->hw_crypto_caps;
    mgr->api.stream_set_start_hold      = net_api->stream_set_start_hold;
    mgr->api.stream_sync_adjust         = net_api->stream_sync_adjust;
    mgr->api.stream_get_pipeline_frames = net_api->stream_get_pipeline_frames;
    mgr->api.audio_dma_fifo_level       = net_api->audio_dma_fifo_level;
    mgr->api.stream_prepare_audio       = net_api->stream_prepare_audio;
    mgr->api.stream_tag_timestamp       = net_api->stream_tag_timestamp;
    mgr->api.stream_get_sync_anchor     = net_api->stream_get_sync_anchor;
    mgr->api.stream_report_sync_diag    = net_api->stream_report_sync_diag;
}

void pmod_mgr_set_codec_unload_cb(pmod_mgr_t *mgr, void (*cb)(const pmod_codec_ops_t *ops))
{
    if (mgr)
        mgr->on_codec_unload = cb;
}

static void patch_u(uint8_t *loc, uint32_t hi20)
{
    uint32_t insn = rd32_u(loc);
    insn = (insn & 0x00000FFFu) | (hi20 << 12);
    wr32_u(loc, insn);
}

static void patch_i(uint8_t *loc, int32_t lo12)
{
    uint32_t insn = rd32_u(loc);
    insn = (insn & 0x000FFFFFu) | (((uint32_t)lo12 & 0xFFFu) << 20);
    wr32_u(loc, insn);
}

static void patch_s(uint8_t *loc, int32_t lo12)
{
    uint32_t u = (uint32_t)lo12 & 0xFFFu;
    uint32_t insn = rd32_u(loc);
    insn = (insn & 0x01FFF07Fu) | ((u & 0xFE0u) << 20) | ((u & 0x1Fu) << 7);
    wr32_u(loc, insn);
}

static void patch_b(uint8_t *loc, int32_t off)
{
    uint32_t u = (uint32_t)off;
    uint32_t insn = rd32_u(loc) & 0x01FFF07Fu;
    insn |= (((u >> 12) & 1u) << 31) |
            (((u >> 5)  & 0x3Fu) << 25) |
            (((u >> 1)  & 0x0Fu) << 8) |
            (((u >> 11) & 1u) << 7);
    wr32_u(loc, insn);
}

static void patch_j(uint8_t *loc, int32_t off)
{
    uint32_t u = (uint32_t)off;
    uint32_t insn = rd32_u(loc) & 0x00000FFFu;
    insn |= (((u >> 20) & 1u) << 31) |
            (((u >> 1)  & 0x3FFu) << 21) |
            (((u >> 11) & 1u) << 20) |
            (((u >> 12) & 0xFFu) << 12);
    wr32_u(loc, insn);
}

static void pmod_recompute_arena_next(pmod_mgr_t *mgr)
{
    uint32_t hi = PMOD_ARENA_BASE;
    for (uint32_t i = 0u; i < PMOD_MAX_SLOTS; i++) {
        if (mgr->slots[i].active) {
            uint32_t end = mgr->slots[i].base_addr + mgr->slots[i].mem_size;
            if (end > hi)
                hi = end;
        }
    }
    mgr->arena_next = hi;
}

static uint32_t pmod_find_first_fit(const pmod_mgr_t *mgr, uint32_t need_size, uint32_t align)
{
    if (align < 16u)
        align = 16u;
    uint32_t starts[PMOD_MAX_SLOTS];
    uint32_t ends[PMOD_MAX_SLOTS];
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < PMOD_MAX_SLOTS; i++) {
        if (mgr->slots[i].active && mgr->slots[i].mem_size > 0u) {
            starts[cnt] = mgr->slots[i].base_addr;
            ends[cnt]   = mgr->slots[i].base_addr + mgr->slots[i].mem_size;
            cnt++;
        }
    }
    for (uint32_t i = 0u; i < cnt; i++) {
        for (uint32_t j = i + 1u; j < cnt; j++) {
            if (starts[j] < starts[i]) {
                uint32_t ts = starts[i], te = ends[i];
                starts[i] = starts[j]; ends[i] = ends[j];
                starts[j] = ts; ends[j] = te;
            }
        }
    }
    uint32_t cursor = PMOD_ARENA_BASE;
    uint32_t limit  = PMOD_ARENA_BASE + PMOD_ARENA_SIZE;
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t cand = (cursor + align - 1u) & ~(align - 1u);
        if (cand + need_size <= starts[i] && cand + need_size <= limit)
            return cand;
        if (ends[i] > cursor)
            cursor = ends[i];
    }
    uint32_t tail = (cursor + align - 1u) & ~(align - 1u);
    if (tail + need_size <= limit)
        return tail;
    return 0u;
}

int pmod_load(pmod_mgr_t *mgr, const char *name, const uint8_t *img, uint32_t img_len)
{
    if (!mgr || !img || img_len < sizeof(pmod_header_t))
        return -1;

    const pmod_header_t *hdr = (const pmod_header_t *)img;
    if (hdr->magic != PMOD_MAGIC || hdr->abi_ver != PMOD_ABI_VER)
        return -2;
    if (hdr->elf_size == 0u || (sizeof(pmod_header_t) + hdr->elf_size) > img_len)
        return -3;

    const uint8_t *elf = img + sizeof(pmod_header_t);
    if (k_crc32(elf, hdr->elf_size) != hdr->crc32)
        return -4;

    if (hdr->elf_size < sizeof(elf32_ehdr_t))
        return -5;
    const elf32_ehdr_t *eh = (const elf32_ehdr_t *)elf;
    if (eh->e_ident[0] != 0x7Fu || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L'  || eh->e_ident[3] != 'F' ||
        eh->e_ident[4] != 1u   || eh->e_type != ET_REL ||
        eh->e_machine != EM_RISCV)
        return -6;

    if (eh->e_shnum > PMOD_MAX_SECS || eh->e_shoff + (uint32_t)eh->e_shnum * eh->e_shentsize > hdr->elf_size)
        return -7;

    if (name && name[0]) {
        for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
            if (mgr->slots[i].active && str_eq_ci(mgr->slots[i].name, name)) {
                (void)pmod_unload(mgr, name);
                break;
            }
        }
    }

    int slot_idx = -1;
    for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
        if (!mgr->slots[i].active) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx < 0)
        return -8;

    const elf32_shdr_t *shdrs = (const elf32_shdr_t *)(elf + eh->e_shoff);
    uint32_t sec_base[PMOD_MAX_SECS];
    for (uint32_t i = 0u; i < PMOD_MAX_SECS; i++)
        sec_base[i] = 0u;

    uint32_t max_align = 16u;
    uint32_t req_size  = 0u;
    for (uint16_t i = 0u; i < eh->e_shnum; i++) {
        if ((shdrs[i].sh_flags & SHF_ALLOC) == 0u || shdrs[i].sh_size == 0u)
            continue;
        uint32_t align = shdrs[i].sh_addralign ? shdrs[i].sh_addralign : 4u;
        if (align > max_align && align <= 4096u)
            max_align = align;
        req_size = (req_size + align - 1u) & ~(align - 1u);
        req_size += shdrs[i].sh_size;
    }
    if (req_size == 0u)
        req_size = 16u;

    uint32_t base = pmod_find_first_fit(mgr, req_size, max_align);
    if (base == 0u)
        return -9;
    uint32_t cur = base;

    for (uint16_t i = 0u; i < eh->e_shnum; i++) {
        if ((shdrs[i].sh_flags & SHF_ALLOC) == 0u || shdrs[i].sh_size == 0u)
            continue;
        uint32_t align = shdrs[i].sh_addralign ? shdrs[i].sh_addralign : 4u;
        cur = (cur + align - 1u) & ~(align - 1u);
        if ((cur + shdrs[i].sh_size) > (PMOD_ARENA_BASE + PMOD_ARENA_SIZE))
            return -9;
        sec_base[i] = cur;
        uint8_t *dst = (uint8_t *)(uintptr_t)cur;
        if (shdrs[i].sh_type == SHT_NOBITS) {
            for (uint32_t b = 0u; b < shdrs[i].sh_size; b++)
                dst[b] = 0u;
        } else {
            const uint8_t *src = elf + shdrs[i].sh_offset;
            for (uint32_t b = 0u; b < shdrs[i].sh_size; b++)
                dst[b] = src[b];
        }
        cur += shdrs[i].sh_size;
    }

    int sym_sec = -1;
    for (uint16_t i = 0u; i < eh->e_shnum; i++) {
        if (shdrs[i].sh_type == SHT_SYMTAB) {
            sym_sec = (int)i;
            break;
        }
    }
    if (sym_sec < 0)
        return -10;

    const elf32_sym_t *syms = (const elf32_sym_t *)(elf + shdrs[sym_sec].sh_offset);
    uint32_t nsyms = shdrs[sym_sec].sh_size / sizeof(elf32_sym_t);
    const char *strtab = (const char *)(elf + shdrs[shdrs[sym_sec].sh_link].sh_offset);

    uint32_t init_addr = 0u;
    uint32_t exit_addr = 0u;
    for (uint32_t s = 0u; s < nsyms; s++) {
        if (syms[s].st_shndx != 0u && syms[s].st_shndx < eh->e_shnum && sec_base[syms[s].st_shndx]) {
            const char *sname = strtab + syms[s].st_name;
            uint32_t addr = sec_base[syms[s].st_shndx] + syms[s].st_value;
            if (str_eq(sname, "pmod_init"))
                init_addr = addr;
            else if (str_eq(sname, "pmod_exit"))
                exit_addr = addr;
        }
    }
    if (!init_addr)
        return -11;

    uint32_t n_pcrel = 0u;

    for (uint16_t i = 0u; i < eh->e_shnum; i++) {
        if (shdrs[i].sh_type != SHT_RELA)
            continue;
        uint16_t target_sec = (uint16_t)shdrs[i].sh_info;
        if (target_sec >= eh->e_shnum || sec_base[target_sec] == 0u)
            continue;
        const elf32_rela_t *rel = (const elf32_rela_t *)(elf + shdrs[i].sh_offset);
        uint32_t nrel = shdrs[i].sh_size / sizeof(elf32_rela_t);

        for (uint32_t r = 0u; r < nrel; r++) {
            uint32_t rtype = rel[r].r_info & 0xFFu;
            uint32_t symi  = rel[r].r_info >> 8;
            if (rtype == R_RISCV_RELAX || rtype == R_RISCV_ALIGN)
                continue;
            if (symi >= nsyms)
                return -12;

            uint32_t P = sec_base[target_sec] + rel[r].r_offset;
            uint8_t *loc = (uint8_t *)(uintptr_t)P;
            uint32_t S = 0u;
            if (syms[symi].st_shndx != 0u && syms[symi].st_shndx < eh->e_shnum) {
                S = sec_base[syms[symi].st_shndx] + syms[symi].st_value;
            } else {
                const char *sname = strtab + syms[symi].st_name;
                if (str_eq(sname, "memcpy"))
                    S = (uint32_t)(uintptr_t)k_memcpy;
                else if (str_eq(sname, "memset"))
                    S = (uint32_t)(uintptr_t)k_memset;
                else if (str_eq(sname, "memmove"))
                    S = (uint32_t)(uintptr_t)k_memmove;
                else if (str_eq(sname, "memcmp"))
                    S = (uint32_t)(uintptr_t)k_memcmp;
                else
                    return -13; // Unresolved external symbol
            }

            int32_t A = rel[r].r_addend;
            int32_t SA = (int32_t)S + A;

            switch (rtype) {
                case R_RISCV_32:
                    wr32_u(loc, (uint32_t)SA);
                    break;
                case R_RISCV_32_PCREL:
                    wr32_u(loc, (uint32_t)(SA - (int32_t)P));
                    break;
                case R_RISCV_BRANCH:
                    patch_b(loc, SA - (int32_t)P);
                    break;
                case R_RISCV_JAL:
                    patch_j(loc, SA - (int32_t)P);
                    break;
                case R_RISCV_CALL:
                case R_RISCV_CALL_PLT: {
                    int32_t off = SA - (int32_t)P;
                    int32_t hi  = (off + 0x800) >> 12;
                    int32_t lo  = off - (hi << 12);
                    patch_u(loc, (uint32_t)hi);
                    patch_i(loc + 4, lo);
                    break;
                }
                case R_RISCV_HI20:
                    patch_u(loc, (uint32_t)((SA + 0x800) >> 12));
                    break;
                case R_RISCV_LO12_I: {
                    int32_t hi = (SA + 0x800) >> 12;
                    patch_i(loc, SA - (hi << 12));
                    break;
                }
                case R_RISCV_LO12_S: {
                    int32_t hi = (SA + 0x800) >> 12;
                    patch_s(loc, SA - (hi << 12));
                    break;
                }
                case R_RISCV_PCREL_HI20: {
                    int32_t off = SA - (int32_t)P;
                    int32_t hi  = (off + 0x800) >> 12;
                    patch_u(loc, (uint32_t)hi);
                    if (n_pcrel < PMOD_MAX_PCREL) {
                        g_pcrel_p[n_pcrel] = P;
                        g_pcrel_v[n_pcrel] = off;
                        n_pcrel++;
                    }
                    break;
                }
                case R_RISCV_PCREL_LO12_I:
                case R_RISCV_PCREL_LO12_S: {
                    int32_t found_off = 0;
                    int ok = 0;
                    for (uint32_t k = n_pcrel; k > 0u; k--) {
                        if (g_pcrel_p[k - 1u] == S) {
                            found_off = g_pcrel_v[k - 1u];
                            ok = 1;
                            break;
                        }
                    }
                    if (!ok)
                        return -14;
                    int32_t hi = (found_off + 0x800) >> 12;
                    int32_t lo = found_off - (hi << 12);
                    if (rtype == R_RISCV_PCREL_LO12_I)
                        patch_i(loc, lo);
                    else
                        patch_s(loc, lo);
                    break;
                }
                case R_RISCV_RVC_BRANCH: {
                    uint32_t u = (uint32_t)(SA - (int32_t)P);
                    uint16_t ins = rd16_u(loc) & 0xE383u;
                    ins |= (uint16_t)((((u >> 8) & 1u) << 12) |
                                      (((u >> 3) & 3u) << 10) |
                                      (((u >> 6) & 3u) << 5)  |
                                      (((u >> 1) & 3u) << 3)  |
                                      (((u >> 5) & 1u) << 2));
                    wr16_u(loc, ins);
                    break;
                }
                case R_RISCV_RVC_JUMP: {
                    uint32_t u = (uint32_t)(SA - (int32_t)P);
                    uint16_t ins = rd16_u(loc) & 0xE003u;
                    ins |= (uint16_t)((((u >> 11) & 1u) << 12) |
                                      (((u >> 4)  & 1u) << 11) |
                                      (((u >> 8)  & 3u) << 9)  |
                                      (((u >> 10) & 1u) << 8)  |
                                      (((u >> 6)  & 1u) << 7)  |
                                      (((u >> 7)  & 1u) << 6)  |
                                      (((u >> 1)  & 7u) << 3)  |
                                      (((u >> 5)  & 1u) << 2));
                    wr16_u(loc, ins);
                    break;
                }
                default:
                    return -15;
            }
        }
    }

#ifndef PMOD_HOST_TEST
    REG_CACHE_CTRL = CACHE_FLUSH_I | CACHE_FLUSH_D;
    __asm__ volatile ("fence.i");
#endif

    mgr->arena_next = cur;
    pmod_slot_t *sl = &mgr->slots[slot_idx];
    sl->active    = 1u;
    copy_name(sl->name, name, sizeof(sl->name));
    sl->base_addr = base;
    sl->mem_size  = cur - base;
    sl->init_fn   = (int (*)(const pmod_kernel_api_t *))(uintptr_t)init_addr;
    sl->exit_fn   = (void (*)(void))(uintptr_t)exit_addr;

    g_active_mgr   = mgr;
    g_loading_slot = slot_idx;
    int rc = sl->init_fn(&mgr->api);
    g_loading_slot = -1;
    if (rc != 0) {
        for (int i = 0; i < (int)PMOD_MAX_PROTOS; i++) {
            if (mgr->protos[i].active && mgr->protos[i].slot_idx == (uint8_t)slot_idx) {
                mgr->protos[i].active  = 0u;
                mgr->protos[i].running = 0u;
                mgr->protos[i].ops     = 0;
            }
        }
        for (int c = 0; c < (int)PMOD_MAX_CODECS; c++) {
            if (mgr->codecs[c].active && mgr->codecs[c].slot_idx == (uint8_t)slot_idx) {
                if (mgr->on_codec_unload && mgr->codecs[c].ops)
                    mgr->on_codec_unload(mgr->codecs[c].ops);
                mgr->codecs[c].active = 0u;
                mgr->codecs[c].ops    = 0;
            }
        }
        if (mgr->tls_active && mgr->tls_slot_idx == (uint8_t)slot_idx) {
            mgr->tls_active = 0u;
            mgr->tls_ops    = 0;
        }
        sl->active = 0u;
        pmod_recompute_arena_next(mgr);
        return -16;
    }
    pmod_recompute_arena_next(mgr);
    return slot_idx;
}

int pmod_unload(pmod_mgr_t *mgr, const char *name)
{
    if (!mgr || !name)
        return -1;
    for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
        if (mgr->slots[i].active && str_eq_ci(mgr->slots[i].name, name)) {
            for (int c = 0; c < (int)PMOD_MAX_CODECS; c++) {
                pmod_codec_entry_t *ce = &mgr->codecs[c];
                if (ce->active && ce->slot_idx == (uint8_t)i) {
                    if (mgr->on_codec_unload && ce->ops)
                        mgr->on_codec_unload(ce->ops);
                    ce->active = 0u;
                    ce->ops    = 0;
                }
            }
            for (int p = 0; p < (int)PMOD_MAX_PROTOS; p++) {
                pmod_proto_entry_t *pe = &mgr->protos[p];
                if (pe->active && pe->slot_idx == (uint8_t)i) {
                    if (pe->running && pe->ops && pe->ops->stop)
                        pe->ops->stop();
                    pe->active  = 0u;
                    pe->running = 0u;
                    pe->ops     = 0;
                }
            }
            for (int im = 0; im < (int)PMOD_MAX_IMAGES; im++) {
                pmod_image_entry_t *ie = &mgr->images[im];
                if (ie->active && ie->slot_idx == (uint8_t)i) {
                    ie->active = 0u;
                    ie->ops    = 0;
                }
            }
            if (mgr->tls_active && mgr->tls_slot_idx == (uint8_t)i) {
                mgr->tls_active = 0u;
                mgr->tls_ops    = 0;
            }
            if (mgr->slots[i].exit_fn)
                mgr->slots[i].exit_fn();
            mgr->slots[i].active = 0u;
            pmod_recompute_arena_next(mgr);
            return 0;
        }
    }
    return -2;
}

int pmod_is_loaded(const pmod_mgr_t *mgr, const char *name)
{
    if (!mgr || !name || !name[0])
        return -1;
    for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
        if (mgr->slots[i].active && str_eq_ci(mgr->slots[i].name, name))
            return i;
    }
    return -1;
}

int pmod_slot_has_proto(const pmod_mgr_t *mgr, int slot_idx, const char *proto_name)
{
    if (!mgr || slot_idx < 0 || slot_idx >= (int)PMOD_MAX_SLOTS || !proto_name)
        return 0;
    for (int p = 0; p < (int)PMOD_MAX_PROTOS; p++) {
        const pmod_proto_entry_t *pe = &mgr->protos[p];
        if (pe->active && (int)pe->slot_idx == slot_idx && pe->ops && pe->ops->name &&
            str_eq_ci(pe->ops->name, proto_name))
            return 1;
    }
    return 0;
}

const char *pmod_slot_first_proto(const pmod_mgr_t *mgr, int slot_idx)
{
    if (!mgr || slot_idx < 0 || slot_idx >= (int)PMOD_MAX_SLOTS)
        return 0;
    for (int p = 0; p < (int)PMOD_MAX_PROTOS; p++) {
        const pmod_proto_entry_t *pe = &mgr->protos[p];
        if (pe->active && (int)pe->slot_idx == slot_idx && pe->ops && pe->ops->name)
            return pe->ops->name;
    }
    return 0;
}

int pmod_proto_start(pmod_mgr_t *mgr, const char *proto_name, const char *arg)
{
    if (!mgr || !proto_name)
        return -1;
    for (int i = 0; i < (int)PMOD_MAX_PROTOS; i++) {
        pmod_proto_entry_t *pe = &mgr->protos[i];
        if (pe->active && pe->ops && pe->ops->name && str_eq(pe->ops->name, proto_name)) {
            if (!pe->ops->start)
                return -2;
            int rc = pe->ops->start(arg ? arg : "");
            if (rc == 0)
                pe->running = 1u;
            return rc;
        }
    }
    return -3;
}

void pmod_proto_stop_all(pmod_mgr_t *mgr)
{
    if (!mgr)
        return;
    for (int i = 0; i < (int)PMOD_MAX_PROTOS; i++) {
        pmod_proto_entry_t *pe = &mgr->protos[i];
        if (pe->active && pe->ops && pe->ops->start == 0)
            continue;
        if (pe->active && pe->running && pe->ops && pe->ops->stop)
            pe->ops->stop();
        pe->running = 0u;
    }
}

void pmod_proto_poll_all(pmod_mgr_t *mgr)
{
    if (!mgr)
        return;
    for (int i = 0; i < (int)PMOD_MAX_PROTOS; i++) {
        pmod_proto_entry_t *pe = &mgr->protos[i];
        if (pe->active && pe->ops && pe->ops->poll)
            pe->ops->poll();
    }
}

int pmod_has_proto(const pmod_mgr_t *mgr, const char *proto_name)
{
    if (!mgr || !proto_name)
        return 0;
    for (int i = 0; i < (int)PMOD_MAX_PROTOS; i++) {
        const pmod_proto_entry_t *pe = &mgr->protos[i];
        if (pe->active && pe->ops && pe->ops->name && str_eq(pe->ops->name, proto_name))
            return 1;
    }
    return 0;
}

const pmod_codec_ops_t *pmod_codec_find_by_ext(const pmod_mgr_t *mgr, const char *path_or_ext)
{
    if (!mgr || !path_or_ext || !path_or_ext[0])
        return 0;
    const char *base = path_or_ext;
    for (const char *q = path_or_ext; *q; q++) {
        if (*q == '/' || *q == '\\')
            base = q + 1;
    }
    const char *dot = 0;
    for (const char *q = base; *q; q++) {
        if (*q == '.')
            dot = q + 1;
    }
    const char *ext = dot ? dot : base;
    if (!ext[0])
        return 0;
    /* Strip trailing query string if path came from an HTTP URL. */
    char clean_ext[24];
    uint32_t cl = 0u;
    while (ext[cl] && ext[cl] != '?' && ext[cl] != '#' && cl + 1u < sizeof(clean_ext)) {
        clean_ext[cl] = ext[cl];
        cl++;
    }
    clean_ext[cl] = 0;
    if (!clean_ext[0])
        return 0;

    for (int i = 0; i < (int)PMOD_MAX_CODECS; i++) {
        const pmod_codec_entry_t *ce = &mgr->codecs[i];
        if (ce->active && ce->ops && ce->ops->exts && csv_has_ci(ce->ops->exts, clean_ext))
            return ce->ops;
    }
    return 0;
}

const pmod_codec_ops_t *pmod_codec_find_by_fourcc(const pmod_mgr_t *mgr, const char *fourcc)
{
    if (!mgr || !fourcc || !fourcc[0])
        return 0;
    for (int i = 0; i < (int)PMOD_MAX_CODECS; i++) {
        const pmod_codec_entry_t *ce = &mgr->codecs[i];
        if (!ce->active || !ce->ops)
            continue;
        if (ce->ops->name && str_eq_ci(ce->ops->name, fourcc))
            return ce->ops;
        if (ce->ops->fourccs && csv_has_ci(ce->ops->fourccs, fourcc))
            return ce->ops;
    }
    return 0;
}

const pmod_codec_ops_t *pmod_codec_probe(const pmod_mgr_t *mgr, const uint8_t *hdr, uint32_t len, int eos)
{
    if (!mgr || !hdr || len == 0u)
        return 0;
    const pmod_codec_ops_t *best = 0;
    int best_score = 0;
    for (int i = 0; i < (int)PMOD_MAX_CODECS; i++) {
        const pmod_codec_entry_t *ce = &mgr->codecs[i];
        if (!ce->active || !ce->ops || !ce->ops->probe)
            continue;
        if (!eos && ce->ops->min_probe > len)
            continue;
        int sc = ce->ops->probe(hdr, len);
        if (sc > best_score) {
            best_score = sc;
            best = ce->ops;
        }
    }
    return best;
}

int pmod_has_codec(const pmod_mgr_t *mgr, const char *name_or_fourcc)
{
    return pmod_codec_find_by_fourcc(mgr, name_or_fourcc) ? 1 : 0;
}

uint32_t pmod_codec_list_exts(const pmod_mgr_t *mgr, char *out, uint32_t max_len)
{
    if (!out || max_len == 0u)
        return 0u;
    uint32_t pos = 0u;
    out[0] = 0;
    if (!mgr)
        return 0u;
    for (int i = 0; i < (int)PMOD_MAX_CODECS; i++) {
        const pmod_codec_entry_t *ce = &mgr->codecs[i];
        if (!ce->active || !ce->ops || !ce->ops->exts)
            continue;
        const char *p = ce->ops->exts;
        while (*p) {
            while (*p == ',' || *p == ' ' || *p == '\t')
                p++;
            if (!*p)
                break;
            char tok[24];
            uint32_t tl = 0u;
            while (*p && *p != ',' && *p != ' ' && *p != '\t' && tl + 1u < sizeof(tok)) {
                char c = *p++;
                if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
                tok[tl++] = c;
            }
            while (*p && *p != ',' && *p != ' ' && *p != '\t')
                p++;
            tok[tl] = 0;
            if (!tl || csv_has_ci(out, tok))
                continue;
            uint32_t need = tl + (pos > 0u ? 1u : 0u);
            if (pos + need + 1u > max_len)
                return pos;
            if (pos > 0u)
                out[pos++] = ',';
            for (uint32_t k = 0u; k < tl; k++)
                out[pos++] = tok[k];
            out[pos] = 0;
        }
    }
    return pos;
}

int pmod_image_has(const pmod_mgr_t *mgr, const char *name)
{
    if (!mgr || !name || !name[0])
        return 0;
    for (int i = 0; i < (int)PMOD_MAX_IMAGES; i++) {
        const pmod_image_entry_t *ie = &mgr->images[i];
        if (!ie->active || !ie->ops)
            continue;
        if (ie->ops->name && str_eq_ci(ie->ops->name, name))
            return 1;
        if (ie->ops->exts && csv_has_ci(ie->ops->exts, name))
            return 1;
    }
    return 0;
}

const pmod_image_ops_t *pmod_image_find(const pmod_mgr_t *mgr, const uint8_t *data, uint32_t len)
{
    if (!mgr || !data || len == 0u)
        return 0;
    for (int i = 0; i < (int)PMOD_MAX_IMAGES; i++) {
        const pmod_image_entry_t *ie = &mgr->images[i];
        if (!ie->active || !ie->ops || !ie->ops->probe)
            continue;
        if (ie->ops->probe(data, len))
            return ie->ops;
    }
    return 0;
}

int pmod_image_ops_valid(const pmod_mgr_t *mgr, const pmod_image_ops_t *ops)
{
    if (!mgr || !ops)
        return 0;
    for (int i = 0; i < (int)PMOD_MAX_IMAGES; i++) {
        const pmod_image_entry_t *ie = &mgr->images[i];
        if (ie->active && ie->ops == ops)
            return 1;
    }
    return 0;
}

int pmod_image_decode(const pmod_mgr_t *mgr, const uint8_t *data, uint32_t len,
                      uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                      void *scratch, uint32_t scratch_size)
{
    if (!mgr || !data || len == 0u || !out_rgb565 || target_w == 0u || target_h == 0u)
        return -1;
    const pmod_image_ops_t *ops = pmod_image_find(mgr, data, len);
    if (!ops || !ops->decode_rgb565)
        return -2;
    return ops->decode_rgb565(data, len, out_rgb565, target_w, target_h, scratch, scratch_size);
}

int pmod_image_begin(const pmod_mgr_t *mgr, const uint8_t *data, uint32_t len,
                     uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                     void *scratch, uint32_t scratch_size,
                     const pmod_image_ops_t **ops_out)
{
    if (ops_out)
        *ops_out = 0;
    if (!mgr || !data || len == 0u || !out_rgb565 || target_w == 0u || target_h == 0u)
        return -1;
    const pmod_image_ops_t *ops = pmod_image_find(mgr, data, len);
    if (!ops)
        return -2;
    if (ops->ops_size >= (uint32_t)sizeof(pmod_image_ops_t) && ops->decode_begin && ops->decode_step) {
        int rc = ops->decode_begin(data, len, out_rgb565, target_w, target_h, scratch, scratch_size);
        if (rc != 0)
            return (rc < 0) ? rc : -3;
        if (ops_out)
            *ops_out = ops;
        return 1;
    }
    if (!ops->decode_rgb565)
        return -2;
    return ops->decode_rgb565(data, len, out_rgb565, target_w, target_h, scratch, scratch_size);
}

int pmod_image_step(const pmod_mgr_t *mgr, const pmod_image_ops_t *ops, void *scratch)
{
    if (!mgr || !scratch || !pmod_image_ops_valid(mgr, ops))
        return -3;
    if (ops->ops_size < (uint32_t)sizeof(pmod_image_ops_t) || !ops->decode_step)
        return -4;
    return ops->decode_step(scratch);
}

int pmod_has_tls(const pmod_mgr_t *mgr)
{
    return (mgr && mgr->tls_active && mgr->tls_ops) ? 1 : 0;
}

int pmod_tls_connect(const pmod_mgr_t *mgr, uint32_t ip, uint16_t port, const char *hostname)
{
    if (!pmod_has_tls(mgr) || !mgr->tls_ops->connect)
        return -1;
    return mgr->tls_ops->connect(ip, port, hostname);
}

int pmod_tls_poll_handshake(const pmod_mgr_t *mgr, int handle)
{
    if (!pmod_has_tls(mgr) || !mgr->tls_ops->poll_handshake)
        return -1;
    return mgr->tls_ops->poll_handshake(handle);
}

int pmod_tls_send(const pmod_mgr_t *mgr, int handle, const void *buf, uint32_t len)
{
    if (!pmod_has_tls(mgr) || !mgr->tls_ops->send)
        return -1;
    return mgr->tls_ops->send(handle, buf, len);
}

int pmod_tls_recv(const pmod_mgr_t *mgr, int handle, void *buf, uint32_t max_len)
{
    if (!pmod_has_tls(mgr) || !mgr->tls_ops->recv)
        return -1;
    return mgr->tls_ops->recv(handle, buf, max_len);
}

uint32_t pmod_tls_avail(const pmod_mgr_t *mgr, int handle)
{
    if (!pmod_has_tls(mgr) || !mgr->tls_ops->avail)
        return 0u;
    return mgr->tls_ops->avail(handle);
}

int pmod_tls_state(const pmod_mgr_t *mgr, int handle)
{
    if (!pmod_has_tls(mgr) || !mgr->tls_ops->state)
        return 0;
    return mgr->tls_ops->state(handle);
}

void pmod_tls_close(const pmod_mgr_t *mgr, int handle)
{
    if (pmod_has_tls(mgr) && mgr->tls_ops->close)
        mgr->tls_ops->close(handle);
}

int pmod_tls_reload_ca(const pmod_mgr_t *mgr)
{
    if (!pmod_has_tls(mgr) || !mgr->tls_ops->reload_ca)
        return -1;
    return mgr->tls_ops->reload_ca();
}

void pmod_tls_get_stats(const pmod_mgr_t *mgr, pmod_tls_stats_t *out)
{
    if (!out)
        return;
    k_memset(out, 0, sizeof(*out));
    if (pmod_has_tls(mgr) && mgr->tls_ops->get_stats)
        mgr->tls_ops->get_stats(out);
}
