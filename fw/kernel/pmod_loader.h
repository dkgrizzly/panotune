// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime RV32IMC ELF32 Relocatable Module (*.pmod) Loader (REQ-MOD-001)

#ifndef PMOD_LOADER_H
#define PMOD_LOADER_H

#include <stddef.h>
#include <stdint.h>

#define PMOD_MAGIC      0x444F4D50u // "PMOD"
#define PMOD_ABI_VER    1u
#define PMOD_ARENA_BASE 0x40100000u
#define PMOD_ARENA_SIZE (2u * 1024u * 1024u)
#define PMOD_MAX_SLOTS  16u
#define PMOD_MAX_PROTOS 8u
#define PMOD_MAX_CODECS 8u
#define PMOD_MAX_IMAGES 4u

#define PMOD_CODEC_F_WHOLE_FILE (1u << 0)
#define PMOD_CODEC_F_STREAMING  (1u << 1)
#define PMOD_CODEC_F_MONO_OPT   (1u << 2)

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t abi_ver;
    uint16_t flags;
    uint32_t elf_size;
    uint32_t crc32;
} pmod_header_t;

typedef struct {
    uint32_t sample_rate;
    uint8_t  channels;
    uint8_t  bits;
    uint8_t  reserved;
    uint8_t  is_eof;
    uint32_t consumed;
    uint32_t max_blk_frames;
    char     title[64];
    uint8_t  is_mono_out;
    uint8_t  reserved_mono[3];
} pmod_codec_info_t;

typedef struct {
    const char *name;
    int (*probe)(const uint8_t *hdr, uint32_t len);
    uint32_t    ops_size;
    uint32_t    flags;
    const char *exts;
    const char *fourccs;
    uint32_t    min_probe;
    int  (*init)(uint32_t sample_rate_hint, uint8_t bits_hint, uint8_t ch_hint);
    int  (*decode)(const uint8_t *in, uint32_t in_len, int eos,
                   uint32_t *out_lr, uint32_t max_frames,
                   pmod_codec_info_t *info_out);
    void (*reset)(void);
} pmod_codec_ops_t;

typedef struct {
    const char *name;
    int  (*start)(const char *arg);
    void (*stop)(void);
    void (*poll)(void);
} pmod_proto_ops_t;

typedef struct {
    const char *name; /* "jpeg", "png" */
    const char *exts; /* "jpg,jpeg", "png" */
    int (*probe)(const uint8_t *data, uint32_t len);
    int (*decode_rgb565)(const uint8_t *data, uint32_t len,
                         uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                         void *scratch, uint32_t scratch_size);
    uint32_t ops_size;
    int (*decode_begin)(const uint8_t *data, uint32_t len,
                        uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                        void *scratch, uint32_t scratch_size);
    /* Returns 1 if more steps remain, 0 on completion, <0 on error */
    int (*decode_step)(void *scratch);
} pmod_image_ops_t;

typedef struct {
    uint32_t hw_caps;
    uint32_t ca_count;
    uint32_t handshakes_ok;
    uint32_t handshakes_fail;
    uint32_t bytes_rx;
    uint32_t bytes_tx;
    int32_t  last_err;
    char     last_cipher[48];
} pmod_tls_stats_t;

typedef struct {
    const char *name;
    int      (*connect)(uint32_t ip, uint16_t port, const char *hostname);
    int      (*poll_handshake)(int handle); /* 1=pending, 0=ready, <0=error */
    int      (*send)(int handle, const void *buf, uint32_t len);
    int      (*recv)(int handle, void *buf, uint32_t max_len);
    uint32_t (*avail)(int handle);
    int      (*state)(int handle);          /* 0=closed, 1=handshaking, 2=open, 3=closing */
    void     (*close)(int handle);
    int      (*reload_ca)(void);
    void     (*get_stats)(pmod_tls_stats_t *out);
} pmod_tls_ops_t;

typedef struct {
    int      state;         // 0=idle, 1=buffering, 2=playing, 3=paused, 4=standby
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
    void     (*stream_set_hint_name)(const char *codec_or_fourcc, uint32_t sample_rate,
                                     uint8_t bits, uint8_t channels, uint8_t big_endian);
    int      (*codec_has)(const char *name_or_fourcc);
    uint32_t (*codec_list_exts)(char *out, uint32_t max_len);
    void     (*net_poll_rx)(void);
    void    *codec_scratch;
    uint32_t codec_scratch_size;
    int      (*stream_get_mono_mode)(void);
    void     (*stream_set_artist)(const char *artist);
    void     (*stream_set_album)(const char *album);
    const char *(*device_get_name)(void);
    const char *(*device_get_hostname)(void);
    int      (*register_image)(const pmod_image_ops_t *ops);
    int      (*image_has)(const char *name);
    int      (*art_decode)(const uint8_t *data, uint32_t len);
    void    *img_scratch;
    uint32_t img_scratch_size;
    int      (*register_tls)(const pmod_tls_ops_t *ops);
    int      (*tls_available)(void);
    int      (*tls_connect)(uint32_t ip, uint16_t port, const char *hostname);
    int      (*tls_poll_handshake)(int handle);
    int      (*tls_send)(int handle, const void *buf, uint32_t len);
    int      (*tls_recv)(int handle, void *buf, uint32_t max_len);
    uint32_t (*tls_avail)(int handle);
    int      (*tls_state)(int handle);
    void     (*tls_close)(int handle);
    uint64_t (*clock_now_utc)(void);
    int      (*ssl_enum_ca_files)(int (*cb)(const char *name, const uint8_t *data, uint32_t len, void *user), void *user);
    void    *tls_scratch;
    uint32_t tls_scratch_size;
    uint32_t hw_crypto_caps;
    void     (*stream_set_start_hold)(int hold);
    void     (*stream_sync_adjust)(int32_t delta_frames);
    uint32_t (*stream_get_pipeline_frames)(void);
    uint32_t (*audio_dma_fifo_level)(void);
    void     (*stream_prepare_audio)(uint32_t sample_rate);
    void     (*stream_tag_timestamp)(int64_t ts_us);
    int      (*stream_get_sync_anchor)(int64_t *srv_ts_out, uint64_t *play_loc_us_out);
    void     (*stream_report_sync_diag)(int32_t kalman_cnt, int64_t offset_us,
                                        int32_t drift_ppm_x10, int32_t min_rtt_us,
                                        int32_t phase_err_us, int32_t sync_state,
                                        uint32_t resyncs, uint32_t buf_cap);
} pmod_kernel_api_t;

static inline const char *pmod_api_dev_name(const pmod_kernel_api_t *api)
{
    if (api &&
        api->api_size >= (uint32_t)(offsetof(pmod_kernel_api_t, device_get_name) + sizeof(api->device_get_name)) &&
        api->device_get_name) {
        const char *s = api->device_get_name();
        if (s && s[0])
            return s;
    }
    return "PanoTune";
}

static inline const char *pmod_api_dev_host(const pmod_kernel_api_t *api)
{
    if (api &&
        api->api_size >= (uint32_t)(offsetof(pmod_kernel_api_t, device_get_hostname) + sizeof(api->device_get_hostname)) &&
        api->device_get_hostname) {
        const char *s = api->device_get_hostname();
        if (s && s[0])
            return s;
    }
    return "panotune";
}

typedef struct {
    uint8_t                 active;
    uint8_t                 slot_idx;
    const pmod_codec_ops_t *ops;
} pmod_codec_entry_t;

typedef struct {
    uint8_t                 active;
    uint8_t                 slot_idx;
    uint8_t                 running;
    const pmod_proto_ops_t *ops;
} pmod_proto_entry_t;

typedef struct {
    uint8_t                 active;
    uint8_t                 slot_idx;
    const pmod_image_ops_t *ops;
} pmod_image_entry_t;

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
    pmod_codec_entry_t codecs[PMOD_MAX_CODECS];
    pmod_image_entry_t images[PMOD_MAX_IMAGES];
    void               (*on_codec_unload)(const pmod_codec_ops_t *ops);
    char               codec_name[24];
    uint32_t           codec_overrides;
    char               proto_name[24];
    uint32_t           proto_overrides;
    const pmod_tls_ops_t *tls_ops;
    uint8_t            tls_active;
    uint8_t            tls_slot_idx;
} pmod_mgr_t;

void pmod_mgr_init(pmod_mgr_t *mgr, void (*log_puts_fn)(const char *s));
void pmod_mgr_set_net_api(pmod_mgr_t *mgr, const pmod_kernel_api_t *net_api);
void pmod_mgr_set_codec_unload_cb(pmod_mgr_t *mgr, void (*cb)(const pmod_codec_ops_t *ops));
int  pmod_load(pmod_mgr_t *mgr, const char *name, const uint8_t *img, uint32_t img_len);
int  pmod_unload(pmod_mgr_t *mgr, const char *name);
int  pmod_proto_start(pmod_mgr_t *mgr, const char *proto_name, const char *arg);
void pmod_proto_stop_all(pmod_mgr_t *mgr);
void pmod_proto_poll_all(pmod_mgr_t *mgr);
int  pmod_has_proto(const pmod_mgr_t *mgr, const char *proto_name);
int  pmod_is_loaded(const pmod_mgr_t *mgr, const char *name);
int  pmod_slot_has_proto(const pmod_mgr_t *mgr, int slot_idx, const char *proto_name);
const char *pmod_slot_first_proto(const pmod_mgr_t *mgr, int slot_idx);
const pmod_codec_ops_t *pmod_codec_find_by_ext(const pmod_mgr_t *mgr, const char *path_or_ext);
const pmod_codec_ops_t *pmod_codec_find_by_fourcc(const pmod_mgr_t *mgr, const char *fourcc);
const pmod_codec_ops_t *pmod_codec_probe(const pmod_mgr_t *mgr, const uint8_t *hdr, uint32_t len, int eos);
int  pmod_has_codec(const pmod_mgr_t *mgr, const char *name_or_fourcc);
uint32_t pmod_codec_list_exts(const pmod_mgr_t *mgr, char *out, uint32_t max_len);
int  pmod_image_has(const pmod_mgr_t *mgr, const char *name);
const pmod_image_ops_t *pmod_image_find(const pmod_mgr_t *mgr, const uint8_t *data, uint32_t len);
int  pmod_image_ops_valid(const pmod_mgr_t *mgr, const pmod_image_ops_t *ops);
int  pmod_image_decode(const pmod_mgr_t *mgr, const uint8_t *data, uint32_t len,
                       uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                       void *scratch, uint32_t scratch_size);
int  pmod_image_begin(const pmod_mgr_t *mgr, const uint8_t *data, uint32_t len,
                      uint16_t *out_rgb565, uint32_t target_w, uint32_t target_h,
                      void *scratch, uint32_t scratch_size,
                      const pmod_image_ops_t **ops_out);
int  pmod_image_step(const pmod_mgr_t *mgr, const pmod_image_ops_t *ops, void *scratch);
int  pmod_has_tls(const pmod_mgr_t *mgr);
int  pmod_tls_connect(const pmod_mgr_t *mgr, uint32_t ip, uint16_t port, const char *hostname);
int  pmod_tls_poll_handshake(const pmod_mgr_t *mgr, int handle);
int  pmod_tls_send(const pmod_mgr_t *mgr, int handle, const void *buf, uint32_t len);
int  pmod_tls_recv(const pmod_mgr_t *mgr, int handle, void *buf, uint32_t max_len);
uint32_t pmod_tls_avail(const pmod_mgr_t *mgr, int handle);
int  pmod_tls_state(const pmod_mgr_t *mgr, int handle);
void pmod_tls_close(const pmod_mgr_t *mgr, int handle);
int  pmod_tls_reload_ca(const pmod_mgr_t *mgr);
void pmod_tls_get_stats(const pmod_mgr_t *mgr, pmod_tls_stats_t *out);

#endif
