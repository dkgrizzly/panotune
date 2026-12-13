// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit + Sanitizer Tests for M15 FAT32 /pmods Storage & Exclusive Speaker Protocol Manager

#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fat32.h"
#include "pmod_loader.h"
#include "pmod_usb_mgr.h"

#define TEST_PART_LBA   2048u
#define TEST_TOT_SECS   67584u
#define TEST_DISK_SECS  (TEST_PART_LBA + TEST_TOT_SECS)
#define TEST_FAT_SECS   520u
#define TEST_RSVD_SECS  32u

typedef struct {
    uint8_t *img;
    uint32_t total_secs;
} ram_disk_t;

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static int ram_read(void *ctx, uint32_t lba, uint32_t count, void *buf)
{
    ram_disk_t *d = (ram_disk_t *)ctx;
    if (!d || lba + count > d->total_secs)
        return -1;
    memcpy(buf, d->img + (size_t)lba * 512u, (size_t)count * 512u);
    return 0;
}

static int ram_write(void *ctx, uint32_t lba, uint32_t count, const void *buf)
{
    ram_disk_t *d = (ram_disk_t *)ctx;
    if (!d || lba + count > d->total_secs)
        return -1;
    memcpy(d->img + (size_t)lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

static void format_fat32_ram(ram_disk_t *d)
{
    memset(d->img, 0, (size_t)d->total_secs * 512u);

    /* MBR (sector 0) */
    uint8_t *mbr = d->img;
    uint8_t *pe  = mbr + 446u;
    pe[4] = 0x0Cu; /* FAT32 LBA */
    wr32(pe + 8u, TEST_PART_LBA);
    wr32(pe + 12u, TEST_TOT_SECS);
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;

    /* FAT32 VBR (sector TEST_PART_LBA) */
    uint8_t *vbr = d->img + (size_t)TEST_PART_LBA * 512u;
    vbr[0] = 0xEBu;
    vbr[1] = 0x58u;
    vbr[2] = 0x90u;
    memcpy(vbr + 3, "PANOTUNE", 8);
    wr16(vbr + 11, 512u);
    vbr[13] = 1u; /* 1 sector per cluster */
    wr16(vbr + 14, TEST_RSVD_SECS);
    vbr[16] = 2u; /* num FATs */
    wr16(vbr + 17, 0u);
    wr16(vbr + 19, 0u);
    vbr[21] = 0xF8u;
    wr16(vbr + 22, 0u);
    wr32(vbr + 32, TEST_TOT_SECS);
    wr32(vbr + 36, TEST_FAT_SECS);
    wr32(vbr + 44, 2u); /* root cluster */
    wr16(vbr + 48, 1u);
    wr16(vbr + 50, 6u);
    vbr[66] = 0x29u;
    memcpy(vbr + 82, "FAT32   ", 8);
    vbr[510] = 0x55u;
    vbr[511] = 0xAAu;

    /* FAT0 and FAT1 initial clusters 0, 1, 2 */
    for (uint32_t f = 0; f < 2u; f++) {
        uint8_t *fat = d->img + (size_t)(TEST_PART_LBA + TEST_RSVD_SECS + f * TEST_FAT_SECS) * 512u;
        wr32(fat + 0u, 0x0FFFFFF8u);
        wr32(fat + 4u, 0x0FFFFFFFu);
        wr32(fat + 8u, 0x0FFFFFFFu);
    }
}

/* Mock registered proto & codec tables so pointers live statically */
static const char *const k_mock_protos[] = {
    "slimproto", "snapcast", "sendspin", "mpd", "rtp_udp", "icecast"
};

static int  mock_proto_start(const char *arg) { (void)arg; return 0; }
static void mock_proto_stop(void) {}
static void mock_proto_poll(void) {}

static pmod_proto_ops_t g_mock_proto_ops[6] = {
    { "slimproto", mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "snapcast",  mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "sendspin",  mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "mpd",       mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "rtp_udp",   mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "icecast",   mock_proto_start, mock_proto_stop, mock_proto_poll },
};

static int mock_codec_probe(const uint8_t *hdr, uint32_t len) { (void)hdr; (void)len; return 0; }
static int mock_codec_init(uint32_t sr, uint8_t bits, uint8_t ch) { (void)sr; (void)bits; (void)ch; return 0; }
static int mock_codec_decode(const uint8_t *in, uint32_t in_len, int eos,
                             uint32_t *out_lr, uint32_t max_frames, pmod_codec_info_t *info_out)
{
    (void)in; (void)in_len; (void)eos; (void)out_lr; (void)max_frames; (void)info_out;
    return 0;
}
static void mock_codec_reset(void) {}

static pmod_codec_ops_t g_mock_codec_ops = {
    .name = "flac",
    .probe = mock_codec_probe,
    .ops_size = sizeof(pmod_codec_ops_t),
    .flags = PMOD_CODEC_F_STREAMING,
    .exts = "flac",
    .fourccs = "FLAC",
    .min_probe = 4u,
    .init = mock_codec_init,
    .decode = mock_codec_decode,
    .reset = mock_codec_reset,
};

static void mock_exit_fn(void) {}

static int mock_img_probe(const uint8_t *d, uint32_t l) { (void)d; (void)l; return 0; }
static const pmod_image_ops_t g_mock_img_ops = {
    .name = "mockimg",
    .exts = "mock",
    .probe = mock_img_probe,
};

static int str_eq_ci_local(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return 0;
        a++;
        b++;
    }
    return (*a == 0 && *b == 0);
}

static void strip_pmod_ext(const char *in, char *out, size_t cap)
{
    size_t n = strlen(in);
    if (n > 5u && str_eq_ci_local(in + n - 5u, ".pmod"))
        n -= 5u;
    if (n >= cap)
        n = cap - 1u;
    memcpy(out, in, n);
    out[n] = '\0';
}

static int mock_pmod_load(pmod_mgr_t *mgr, const char *name, const uint8_t *img, uint32_t img_len)
{
    if (!mgr || !name || !img || img_len < 16u)
        return -1;
    if (memcmp(img, "PMOD", 4) != 0)
        return -2;

    char base[32];
    strip_pmod_ext(name, base, sizeof(base));
    if (pmod_is_loaded(mgr, name) >= 0 || pmod_is_loaded(mgr, base) >= 0)
        return -3;

    int slot_idx = -1;
    for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
        if (!mgr->slots[i].active) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx < 0)
        return -4;

    uint32_t sz = (img_len + 4095u) & ~4095u;
    uint32_t addr = PMOD_ARENA_BASE + (uint32_t)slot_idx * 4096u;
    if (addr + sz > PMOD_ARENA_BASE + PMOD_ARENA_SIZE)
        return -5;
    if (addr + sz > mgr->arena_next)
        mgr->arena_next = addr + sz;

    pmod_slot_t *s = &mgr->slots[slot_idx];
    memset(s, 0, sizeof(*s));
    s->active = 1u;
    strncpy(s->name, name, sizeof(s->name) - 1u);
    s->base_addr = addr;
    s->mem_size  = sz;
    s->exit_fn   = mock_exit_fn;

    int matched_proto = -1;
    for (int p = 0; p < 6; p++) {
        if (str_eq_ci_local(base, k_mock_protos[p])) {
            matched_proto = p;
            break;
        }
    }

    if (matched_proto >= 0) {
        for (uint32_t i = 0; i < PMOD_MAX_PROTOS; i++) {
            if (!mgr->protos[i].active) {
                mgr->protos[i].active   = 1u;
                mgr->protos[i].slot_idx = (uint8_t)slot_idx;
                mgr->protos[i].running  = 0u;
                mgr->protos[i].ops      = &g_mock_proto_ops[matched_proto];
                break;
            }
        }
    } else if (str_eq_ci_local(base, "flac")) {
        for (uint32_t i = 0; i < PMOD_MAX_CODECS; i++) {
            if (!mgr->codecs[i].active) {
                mgr->codecs[i].active   = 1u;
                mgr->codecs[i].slot_idx = (uint8_t)slot_idx;
                mgr->codecs[i].ops      = &g_mock_codec_ops;
                break;
            }
        }
    } else if (str_eq_ci_local(base, "jpeg") || str_eq_ci_local(base, "future_img")) {
        for (uint32_t i = 0; i < PMOD_MAX_IMAGES; i++) {
            if (!mgr->images[i].active) {
                mgr->images[i].active   = 1u;
                mgr->images[i].slot_idx = (uint8_t)slot_idx;
                mgr->images[i].ops      = &g_mock_img_ops;
                break;
            }
        }
    }
    return slot_idx;
}

static char g_last_unloaded[64];
static void on_before_unload_cb(const char *slot_name)
{
    snprintf(g_last_unloaded, sizeof(g_last_unloaded), "%s", slot_name ? slot_name : "");
}

static size_t make_fake_pmod(uint8_t *buf, size_t cap, const char *label, size_t target_len)
{
    assert(target_len <= cap && target_len >= 64u);
    memset(buf, 0, target_len);
    memcpy(buf, "PMOD", 4);
    for (size_t i = 16; i < target_len; i++)
        buf[i] = (uint8_t)((i * 131u + (unsigned char)label[i % strlen(label)]) & 0xFFu);
    snprintf((char *)buf + 16, target_len - 16u, "%s", label);
    return target_len;
}

typedef struct {
    const char *needle;
    int         found;
    uint32_t    size;
} dir_find_t;

static int dir_find_cb(const fat32_dirent_t *ent, void *user)
{
    dir_find_t *f = (dir_find_t *)user;
    if (str_eq_ci_local(ent->name, f->needle)) {
        f->found = 1;
        f->size  = ent->size;
        return 1;
    }
    return 0;
}

static int fs_has_file(fat32_fs_t *fs, const char *dir, const char *name, uint32_t *size_out)
{
    dir_find_t f = { name, 0, 0u };
    fat32_list_dir(fs, dir, dir_find_cb, &f);
    if (size_out)
        *size_out = f.size;
    return f.found;
}

static const pmod_usb_item_t *find_item(const pmod_usb_item_t *items, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++) {
        if (str_eq_ci_local(items[i].name, name))
            return &items[i];
    }
    return NULL;
}

static int count_loaded_speakers(const pmod_mgr_t *mgr)
{
    int cnt = 0;
    for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
        if (pmod_slot_is_speaker_proto(mgr, i))
            cnt++;
    }
    return cnt;
}

static int write_fat_file(fat32_fs_t *fs, const char *path, const uint8_t *data, uint32_t len)
{
    fat32_file_t f;
    int rc = fat32_create(fs, path, &f);
    if (rc < 0)
        return rc;
    if (len > 0u) {
        rc = fat32_write(fs, &f, data, len);
        if (rc < 0) {
            fat32_close(fs, &f);
            return rc;
        }
    }
    return fat32_close(fs, &f);
}

int main(void)
{
    ram_disk_t disk;
    disk.total_secs = TEST_DISK_SECS;
    disk.img = (uint8_t *)calloc(TEST_DISK_SECS, 512u);
    assert(disk.img != NULL);
    format_fat32_ram(&disk);

    fat32_fs_t fs;
    assert(fat32_mount(&fs, ram_read, &disk) == 0);
    fat32_set_write_fn(&fs, ram_write);

    /* 1. Test fat32_mkdir and fat32_move with LFN filenames */
    assert(fat32_mkdir(&fs, "/pmods") == 0);
    assert(fat32_mkdir(&fs, "/pmods-disabled") == 0);

    uint8_t mod_buf[8192];
    uint8_t rd_buf[8192];
    size_t len1 = make_fake_pmod(mod_buf, sizeof(mod_buf), "snapcast-test", 2345u);
    assert(write_fat_file(&fs, "/pmods/snapcast.pmod", mod_buf, (uint32_t)len1) == 0);
    assert(fs_has_file(&fs, "/pmods", "snapcast.pmod", NULL) == 1);

    assert(fat32_move(&fs, "/pmods/snapcast.pmod", "/pmods-disabled/snapcast.pmod") == 0);
    assert(fs_has_file(&fs, "/pmods", "snapcast.pmod", NULL) == 0);
    uint32_t mv_sz = 0u;
    assert(fs_has_file(&fs, "/pmods-disabled", "snapcast.pmod", &mv_sz) == 1);
    assert(mv_sz == (uint32_t)len1);

    fat32_file_t rf;
    assert(fat32_open(&fs, "/pmods-disabled/snapcast.pmod", &rf) == 0);
    assert(fat32_read(&fs, &rf, rd_buf, sizeof(rd_buf)) == (int)len1);
    assert(memcmp(rd_buf, mod_buf, len1) == 0);

    /* Clean directory back out before mgr tests */
    assert(fat32_delete_recursive(&fs, "/pmods-disabled/snapcast.pmod") == 0);

    /* 2. Test pmod_usb_handle_upload & exclusive speaker protocol enforcement */
    static uint8_t stage_buf[32768];
    pmod_mgr_t mgr;
    pmod_mgr_init(&mgr, NULL);

    pmod_usb_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    vfs_fs_t vfs;
    vfs_init(&vfs, &fs);
    ctx.mgr              = &mgr;
    ctx.fs               = &vfs;
    ctx.stage_buf        = stage_buf;
    ctx.stage_cap        = sizeof(stage_buf);
    ctx.load_fn          = mock_pmod_load;
    ctx.on_before_unload = on_before_unload_cb;

    size_t ice_len = make_fake_pmod(mod_buf, sizeof(mod_buf), "icecast", 1800u);
    assert(pmod_usb_handle_upload(&ctx, "icecast.pmod", mod_buf, (uint32_t)ice_len) >= 0);
    size_t flac_len = make_fake_pmod(mod_buf, sizeof(mod_buf), "flac", 2100u);
    assert(pmod_usb_handle_upload(&ctx, "flac.pmod", mod_buf, (uint32_t)flac_len) >= 0);
    size_t send_len = make_fake_pmod(mod_buf, sizeof(mod_buf), "sendspin", 2600u);
    assert(pmod_usb_handle_upload(&ctx, "sendspin.pmod", mod_buf, (uint32_t)send_len) >= 0);

    assert(pmod_is_loaded(&mgr, "icecast.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "flac.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "sendspin.pmod") >= 0);
    assert(count_loaded_speakers(&mgr) == 1);

    /* Uploading snapcast.pmod must automatically disable+unload sendspin.pmod while keeping icecast+flac */
    g_last_unloaded[0] = '\0';
    size_t snap_len = make_fake_pmod(mod_buf, sizeof(mod_buf), "snapcast", 2400u);
    assert(pmod_usb_handle_upload(&ctx, "snapcast.pmod", mod_buf, (uint32_t)snap_len) >= 0);
    assert(strcmp(g_last_unloaded, "sendspin.pmod") == 0);
    assert(pmod_is_loaded(&mgr, "snapcast.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "sendspin.pmod") < 0);
    assert(pmod_is_loaded(&mgr, "icecast.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "flac.pmod") >= 0);
    assert(fs_has_file(&fs, "/pmods", "snapcast.pmod", NULL) == 1);
    assert(fs_has_file(&fs, "/pmods-disabled", "sendspin.pmod", NULL) == 1);
    assert(fs_has_file(&fs, "/pmods", "icecast.pmod", NULL) == 1);
    assert(fs_has_file(&fs, "/pmods", "flac.pmod", NULL) == 1);

    /* Upload mpd.pmod -> snapcast.pmod disabled */
    size_t mpd_len = make_fake_pmod(mod_buf, sizeof(mod_buf), "mpd", 1900u);
    assert(pmod_usb_handle_upload(&ctx, "mpd.pmod", mod_buf, (uint32_t)mpd_len) >= 0);
    assert(pmod_is_loaded(&mgr, "mpd.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "snapcast.pmod") < 0);
    assert(fs_has_file(&fs, "/pmods-disabled", "snapcast.pmod", NULL) == 1);
    assert(count_loaded_speakers(&mgr) == 1);

    /* 3. Enable/disable toggle moves between /pmods and /pmods-disabled */
    assert(pmod_usb_set_enabled(&ctx, "sendspin.pmod", 1) == 0);
    assert(pmod_is_loaded(&mgr, "sendspin.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "mpd.pmod") < 0);
    assert(fs_has_file(&fs, "/pmods", "sendspin.pmod", NULL) == 1);
    assert(fs_has_file(&fs, "/pmods-disabled", "mpd.pmod", NULL) == 1);

    /* Non-speaker module disable/enable */
    assert(pmod_usb_set_enabled(&ctx, "flac.pmod", 0) == 0);
    assert(pmod_is_loaded(&mgr, "flac.pmod") < 0);
    assert(fs_has_file(&fs, "/pmods-disabled", "flac.pmod", NULL) == 1);
    assert(pmod_usb_set_enabled(&ctx, "flac.pmod", 1) == 0);
    assert(pmod_is_loaded(&mgr, "flac.pmod") >= 0);
    assert(fs_has_file(&fs, "/pmods", "flac.pmod", NULL) == 1);

    /* 4. Temporary Load of a disabled speaker protocol MUST NOT disable active boot protocol */
    g_last_unloaded[0] = '\0';
    assert(pmod_usb_temp_load(&ctx, "snapcast.pmod") == 0);
    assert(strcmp(g_last_unloaded, "sendspin.pmod") == 0);

    pmod_usb_item_t items[PMOD_USB_MAX_LIST];
    uint32_t cnt = pmod_usb_list(&ctx, items, PMOD_USB_MAX_LIST);
    assert(cnt == 5u);

    const pmod_usb_item_t *it_snap = find_item(items, cnt, "snapcast.pmod");
    const pmod_usb_item_t *it_send = find_item(items, cnt, "sendspin.pmod");
    const pmod_usb_item_t *it_ice  = find_item(items, cnt, "icecast.pmod");
    const pmod_usb_item_t *it_flac = find_item(items, cnt, "flac.pmod");
    assert(it_snap && it_send && it_ice && it_flac);
    assert(it_snap->loaded == 1u && it_snap->enabled == 0u && it_snap->on_usb == 1u &&
           it_snap->speaker_proto == 1u && it_snap->kind == PMOD_KIND_SPEAKER);
    assert(it_send->loaded == 0u && it_send->enabled == 1u && it_send->on_usb == 1u &&
           it_send->speaker_proto == 1u && it_send->kind == PMOD_KIND_SPEAKER);
    assert(it_ice->loaded == 1u && it_ice->enabled == 1u &&
           it_ice->speaker_proto == 0u && it_ice->kind == PMOD_KIND_STREAM);
    assert(it_flac->loaded == 1u && it_flac->enabled == 1u &&
           it_flac->speaker_proto == 0u && it_flac->kind == PMOD_KIND_CODEC);
    assert(fs_has_file(&fs, "/pmods", "sendspin.pmod", NULL) == 1);
    assert(fs_has_file(&fs, "/pmods-disabled", "snapcast.pmod", NULL) == 1);

    /* 5. Simulated reboot: boot autoload must load sendspin (in /pmods), NOT snapcast (in /pmods-disabled) */
    pmod_mgr_init(&mgr, NULL);
    pmod_usb_autoload(&ctx);
    assert(pmod_is_loaded(&mgr, "sendspin.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "icecast.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "flac.pmod") >= 0);
    assert(pmod_is_loaded(&mgr, "snapcast.pmod") < 0);
    assert(pmod_is_loaded(&mgr, "mpd.pmod") < 0);
    assert(count_loaded_speakers(&mgr) == 1);

    /* 6. Temporary unload of sendspin keeps it enabled in /pmods */
    assert(pmod_usb_temp_unload(&ctx, "sendspin.pmod") == 0);
    assert(pmod_is_loaded(&mgr, "sendspin.pmod") < 0);
    assert(fs_has_file(&fs, "/pmods", "sendspin.pmod", NULL) == 1);

    /* 7. 20 cycles of temp load/unload verifying no slot/arena leaks */
    uint32_t base_arena = mgr.arena_next;
    for (int cyc = 0; cyc < 20; cyc++) {
        assert(pmod_usb_temp_load(&ctx, "sendspin.pmod") == 0);
        assert(pmod_is_loaded(&mgr, "sendspin.pmod") >= 0);
        assert(pmod_usb_temp_unload(&ctx, "sendspin.pmod") == 0);
        assert(pmod_is_loaded(&mgr, "sendspin.pmod") < 0);
        assert(mgr.arena_next == base_arena);
    }

    /* 8. If two speaker protocols were manually placed in /pmods externally, autoload enforces single active */
    size_t slim_len = make_fake_pmod(mod_buf, sizeof(mod_buf), "slimproto", 2000u);
    assert(write_fat_file(&fs, "/pmods/slimproto.pmod", mod_buf, (uint32_t)slim_len) == 0);
    pmod_mgr_init(&mgr, NULL);
    pmod_usb_autoload(&ctx);
    assert(count_loaded_speakers(&mgr) == 1);

    /* 9. Artwork image decoders (loaded arbitrary image module + unloaded jpeg/png) classify as PMOD_KIND_ARTWORK */
    size_t fimg_len = make_fake_pmod(mod_buf, sizeof(mod_buf), "future_img", 1500u);
    assert(pmod_usb_handle_upload(&ctx, "future_img.pmod", mod_buf, (uint32_t)fimg_len) >= 0);
    size_t png_len = make_fake_pmod(mod_buf, sizeof(mod_buf), "png", 1500u);
    assert(write_fat_file(&fs, "/pmods-disabled/png.pmod", mod_buf, (uint32_t)png_len) == 0);
    cnt = pmod_usb_list(&ctx, items, PMOD_USB_MAX_LIST);
    const pmod_usb_item_t *it_fimg = find_item(items, cnt, "future_img.pmod");
    const pmod_usb_item_t *it_png  = find_item(items, cnt, "png.pmod");
    assert(it_fimg && it_fimg->loaded == 1u && it_fimg->kind == PMOD_KIND_ARTWORK);
    assert(it_png  && it_png->loaded == 0u  && it_png->kind == PMOD_KIND_ARTWORK);

    free(disk.img);
    printf("PASS test_m15_unit: FAT32 /pmods storage, toggles, temp load/unload, and single speaker proto verified!\n");
    return 0;
}
