// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime RV32IMC ELF32 Relocatable Module (*.pmod) Loader (REQ-MOD-001)

#ifndef PMOD_LOADER_H
#define PMOD_LOADER_H

#include <stdint.h>

#define PMOD_MAGIC      0x444F4D50u // "PMOD"
#define PMOD_ABI_VER    1u
#define PMOD_ARENA_BASE 0x40100000u
#define PMOD_ARENA_SIZE (2u * 1024u * 1024u)
#define PMOD_MAX_SLOTS  8u
#define PMOD_MAX_PROTOS 8u

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t abi_ver;
    uint16_t flags;
    uint32_t elf_size;
    uint32_t crc32;
} pmod_header_t;

typedef struct {
    const char *name;
    int (*probe)(const uint8_t *hdr, uint32_t len);
} pmod_codec_ops_t;

typedef struct {
    const char *name;
    int  (*start)(const char *arg);
    void (*stop)(void);
    void (*poll)(void);
} pmod_proto_ops_t;

typedef struct {
    int      state;         // 0=idle, 1=buffering, 2=playing, 3=paused
    uint8_t  vol;           // 0..100
    uint8_t  mute;          // 0|1
    uint8_t  usb_mounted;   // 0|1
    uint8_t  bits;          // 16|24
    uint8_t  channels;      // 1|2
    uint32_t sample_rate;   // Hz
    uint32_t frames_played; // decoded/played frames
    char     title[128];
    char     url[160];
    char     proto[24];
} pmod_player_info_t;

typedef struct {
    uint32_t abi_ver;
    void     (*log_puts)(const char *s);
    uint32_t (*time_us)(void);
    uint32_t (*crc32)(const void *data, uint32_t len);
    int      (*register_codec)(const pmod_codec_ops_t *ops);
    int      (*register_proto)(const pmod_proto_ops_t *ops);

    uint32_t api_size;
    uint64_t (*time_us64)(void);
    uint32_t (*net_now_ms)(void);
    void     (*net_get_mac)(uint8_t out[6]);
    int      (*net_parse_ipv4)(const char *s, uint32_t *ip_out);
    int      (*net_dns_resolve)(const char *host, uint32_t *ip_out, uint32_t timeout_ms);
    int      (*net_udp_bind)(uint16_t port, void (*cb)(uint32_t, uint16_t, const uint8_t *, uint32_t, void *), void *ctx);
    void     (*net_udp_unbind)(uint16_t port);
    int      (*net_udp_send)(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port, const uint8_t *data, uint32_t len);
    int      (*net_tcp_connect)(uint32_t dst_ip, uint16_t dst_port);
    int      (*net_tcp_listen)(uint16_t port, void (*accept_cb)(int, void *), void *ctx);
    int      (*net_tcp_send)(int sock_id, const void *data, uint32_t len);
    int      (*net_tcp_recv)(int sock_id, void *out, uint32_t max_len);
    int      (*net_tcp_peek)(int sock_id, void *out, uint32_t max_len);
    uint32_t (*net_tcp_avail)(int sock_id);
    uint32_t (*net_tcp_tx_free)(int sock_id);
    int      (*net_tcp_state)(int sock_id);
    void     (*net_tcp_close)(int sock_id);
    void     (*net_tcp_abort)(int sock_id);
    void     (*stream_reset)(const char *proto_name, const char *url);
    void     (*stream_set_title)(const char *title);
    void     (*stream_set_hint)(int codec, uint32_t sample_rate, uint8_t bits, uint8_t channels, uint8_t big_endian);
    uint32_t (*stream_push_bytes)(const uint8_t *data, uint32_t len);
    uint32_t (*stream_in_free)(void);
    void     (*stream_stop)(void);
    uint32_t (*stream_get_dma_fill)(void);
    uint32_t (*stream_get_dma_size)(void);
    int      (*audio_dma_slip)(int8_t dir);
    uint32_t (*audio_dma_frames_played)(void);
    int      (*wm8750_set_volume)(uint8_t pct);
    int      (*wm8750_set_mute)(int mute);
    void     (*net_tcp_unlisten)(uint16_t port);
    int      (*player_get_info)(pmod_player_info_t *out);
    int      (*player_play_uri)(const char *uri);
    void     (*player_pause)(int pause);
    void     (*player_stop)(void);
    int      (*usb_list_dir)(const char *path, void (*cb)(const char *name, uint32_t size, int is_dir, void *user), void *user);
    void     (*stream_set_eos)(void);
    uint32_t (*stream_in_avail)(void);
    uint32_t (*stream_get_bytes_in)(void);
    uint32_t (*net_get_ip)(void);
    void     (*net_mdns_register_svc)(const char *svc_type, uint16_t port, const char *txt);
} pmod_kernel_api_t;

typedef struct {
    uint8_t                 active;
    uint8_t                 slot_idx;
    uint8_t                 running;
    const pmod_proto_ops_t *ops;
} pmod_proto_entry_t;

typedef struct {
    uint8_t  active;
    char     name[24];
    uint32_t base_addr;
    uint32_t mem_size;
    int      (*init_fn)(const pmod_kernel_api_t *api);
    void     (*exit_fn)(void);
} pmod_slot_t;

typedef struct {
    pmod_kernel_api_t  api;
    uint32_t           arena_next;
    pmod_slot_t        slots[PMOD_MAX_SLOTS];
    pmod_proto_entry_t protos[PMOD_MAX_PROTOS];
    char               codec_name[24];
    uint32_t           codec_overrides;
    char               proto_name[24];
    uint32_t           proto_overrides;
} pmod_mgr_t;

void pmod_mgr_init(pmod_mgr_t *mgr, void (*log_puts_fn)(const char *s));
void pmod_mgr_set_net_api(pmod_mgr_t *mgr, const pmod_kernel_api_t *net_api);
int  pmod_load(pmod_mgr_t *mgr, const char *name, const uint8_t *img, uint32_t img_len);
int  pmod_unload(pmod_mgr_t *mgr, const char *name);
int  pmod_proto_start(pmod_mgr_t *mgr, const char *proto_name, const char *arg);
void pmod_proto_stop_all(pmod_mgr_t *mgr);
void pmod_proto_poll_all(pmod_mgr_t *mgr);
int  pmod_has_proto(const pmod_mgr_t *mgr, const char *proto_name);

#endif
