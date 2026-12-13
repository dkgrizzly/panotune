// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit + Sanitizer Tests for M16 4 MB SPI Flash LittleFS, USB Fallback & Sync

#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fat32.h"
#include "vfs.h"
#include "pmod_loader.h"
#include "pmod_usb_mgr.h"
#include "playlist.h"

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
    if (!d || lba + count > d->total_secs) return -1;
    memcpy(buf, d->img + (size_t)lba * 512u, (size_t)count * 512u);
    return 0;
}

static int ram_write(void *ctx, uint32_t lba, uint32_t count, const void *buf)
{
    ram_disk_t *d = (ram_disk_t *)ctx;
    if (!d || lba + count > d->total_secs) return -1;
    memcpy(d->img + (size_t)lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

static void format_fat32_ram(ram_disk_t *d)
{
    memset(d->img, 0, (size_t)d->total_secs * 512u);
    uint8_t *mbr = d->img;
    uint8_t *pe  = mbr + 446u;
    pe[4] = 0x0Cu;
    wr32(pe + 8u, TEST_PART_LBA);
    wr32(pe + 12u, TEST_TOT_SECS);
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;

    uint8_t *vbr = d->img + (size_t)TEST_PART_LBA * 512u;
    vbr[0] = 0xEBu; vbr[1] = 0x58u; vbr[2] = 0x90u;
    memcpy(vbr + 3, "PANOTUNE", 8);
    wr16(vbr + 11, 512u);
    vbr[13] = 1u;
    wr16(vbr + 14, TEST_RSVD_SECS);
    vbr[16] = 2u;
    vbr[21] = 0xF8u;
    wr32(vbr + 32, TEST_TOT_SECS);
    wr32(vbr + 36, TEST_FAT_SECS);
    wr32(vbr + 44, 2u);
    wr16(vbr + 48, 1u);
    wr16(vbr + 50, 6u);
    vbr[66] = 0x29u;
    memcpy(vbr + 82, "FAT32   ", 8);
    vbr[510] = 0x55u; vbr[511] = 0xAAu;

    for (uint32_t f = 0; f < 2u; f++) {
        uint8_t *fat = d->img + (size_t)(TEST_PART_LBA + TEST_RSVD_SECS + f * TEST_FAT_SECS) * 512u;
        wr32(fat + 0u, 0x0FFFFFF8u);
        wr32(fat + 4u, 0x0FFFFFFFu);
        wr32(fat + 8u, 0x0FFFFFFFu);
    }
}

typedef struct {
    uint8_t *mem;
    uint32_t size;
    uint32_t rdid;
    uint8_t  rdsr;
    uint32_t prog_calls;
    uint32_t erase_calls;
} ram_nor_t;

static uint32_t nor_rdid(void *ctx) { return ((ram_nor_t *)ctx)->rdid; }
static uint8_t  nor_rdsr(void *ctx) { return ((ram_nor_t *)ctx)->rdsr; }

static int nor_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
    ram_nor_t *n = (ram_nor_t *)ctx;
    if (!n || !dst || off > n->size || len > (n->size - off)) return -1;
    memcpy(dst, n->mem + off, len);
    return 0;
}

static int nor_prog(void *ctx, uint32_t off, const void *src, uint32_t len)
{
    ram_nor_t *n = (ram_nor_t *)ctx;
    const uint8_t *s = (const uint8_t *)src;
    if (!n || !s || off > n->size || len > (n->size - off)) return -1;
    n->prog_calls++;
    for (uint32_t i = 0u; i < len; i++)
        n->mem[off + i] &= s[i];
    return 0;
}

static int nor_erase_4k(void *ctx, uint32_t off)
{
    ram_nor_t *n = (ram_nor_t *)ctx;
    if (!n || (off & 4095u) != 0u || off >= n->size) return -1;
    n->erase_calls++;
    memset(n->mem + off, 0xFF, 4096u);
    return 0;
}

static const char *const k_mock_protos[] = { "icecast", "slimproto", "snapcast", "sendspin", "mpd", "rtp_udp" };
static int mock_proto_start(const char *arg) { (void)arg; return 0; }
static void mock_proto_stop(void) {}
static void mock_proto_poll(void) {}
static const pmod_proto_ops_t g_mock_proto_ops[6] = {
    { "icecast",   mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "slimproto", mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "snapcast",  mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "sendspin",  mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "mpd",       mock_proto_start, mock_proto_stop, mock_proto_poll },
    { "rtp_udp",   mock_proto_start, mock_proto_stop, mock_proto_poll },
};
static void mock_exit_fn(void) {}

static int str_eq_ci_local(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return (*a == 0 && *b == 0);
}

static void strip_pmod_ext(const char *in, char *out, size_t cap)
{
    size_t n = strlen(in);
    if (n > 5u && str_eq_ci_local(in + n - 5u, ".pmod")) n -= 5u;
    if (n >= cap) n = cap - 1u;
    memcpy(out, in, n);
    out[n] = '\0';
}

static int mock_pmod_load(pmod_mgr_t *mgr, const char *name, const uint8_t *img, uint32_t img_len)
{
    if (!mgr || !name || !img || img_len < 16u || memcmp(img, "PMOD", 4) != 0)
        return -1;
    char base[32];
    strip_pmod_ext(name, base, sizeof(base));
    if (pmod_is_loaded(mgr, name) >= 0 || pmod_is_loaded(mgr, base) >= 0)
        return -3;
    int slot_idx = -1;
    for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
        if (!mgr->slots[i].active) { slot_idx = i; break; }
    }
    if (slot_idx < 0) return -4;
    pmod_slot_t *s = &mgr->slots[slot_idx];
    memset(s, 0, sizeof(*s));
    s->active = 1u;
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->base_addr = PMOD_ARENA_BASE + (uint32_t)slot_idx * 4096u;
    s->mem_size  = (img_len + 4095u) & ~4095u;
    s->exit_fn   = mock_exit_fn;
    for (int p = 0; p < 6; p++) {
        if (str_eq_ci_local(base, k_mock_protos[p])) {
            for (uint32_t i = 0; i < PMOD_MAX_PROTOS; i++) {
                if (!mgr->protos[i].active) {
                    mgr->protos[i].active   = 1u;
                    mgr->protos[i].slot_idx = (uint8_t)slot_idx;
                    mgr->protos[i].ops      = &g_mock_proto_ops[p];
                    break;
                }
            }
            break;
        }
    }
    return slot_idx;
}

static size_t make_fake_pmod(uint8_t *buf, size_t cap, const char *tag, size_t len)
{
    assert(len <= cap && len >= 32u);
    memset(buf, 0, len);
    memcpy(buf, "PMOD", 4);
    for (size_t i = 16; i < len; i++)
        buf[i] = (uint8_t)((i * 73u + (unsigned char)tag[i % strlen(tag)]) & 0xFFu);
    return len;
}

static void write_fat_file(fat32_fs_t *fs, const char *path, const void *data, uint32_t len)
{
    fat32_file_t f;
    assert(fat32_create(fs, path, &f) == 0);
    if (len > 0u)
        assert(fat32_write(fs, &f, data, len) == (int)len);
    assert(fat32_close(fs, &f) == 0);
}

static void write_vfs_file(vfs_fs_t *vfs, const char *path, const void *data, uint32_t len)
{
    vfs_file_t f;
    assert(vfs_create(vfs, path, &f) == 0);
    if (len > 0u)
        assert(vfs_write(vfs, &f, data, len) == (int)len);
    assert(vfs_close(vfs, &f) == 0);
}

static void read_verify_vfs(vfs_fs_t *vfs, const char *path, const void *exp, uint32_t exp_len)
{
    uint8_t *tmp = (uint8_t *)malloc(exp_len + 16u);
    assert(tmp != NULL);
    vfs_file_t f;
    assert(vfs_open(vfs, path, &f) == 0);
    assert(f.size == exp_len);
    uint32_t got = 0u;
    while (got < exp_len) {
        int n = vfs_read(vfs, &f, tmp + got, exp_len - got);
        assert(n > 0);
        got += (uint32_t)n;
    }
    assert(got == exp_len);
    assert(memcmp(tmp, exp, exp_len) == 0);
    assert(vfs_close(vfs, &f) == 0);
    free(tmp);
}

static int dummy_play_local(const char *p, const char *t, void *u) { (void)p; (void)t; (void)u; return 0; }
static int dummy_play_http(const char *p, const char *t, void *u) { (void)p; (void)t; (void)u; return 0; }
static void dummy_stop(void *u) { (void)u; }

static int count_spifs_cb(const vfs_dirent_t *ent, void *user)
{
    (void)ent;
    int *cnt = (int *)user;
    (*cnt)++;
    return 0;
}

int main(void)
{
    ram_disk_t disk;
    disk.total_secs = TEST_DISK_SECS;
    disk.img = (uint8_t *)calloc(TEST_DISK_SECS, 512u);
    assert(disk.img != NULL);
    format_fat32_ram(&disk);

    fat32_fs_t usb_fs;
    memset(&usb_fs, 0, sizeof(usb_fs));

    ram_nor_t nor;
    memset(&nor, 0, sizeof(nor));
    nor.size = VFS_SPIFS_SIZE;
    nor.mem  = (uint8_t *)malloc(VFS_SPIFS_SIZE);
    assert(nor.mem != NULL);
    memset(nor.mem, 0xFF, VFS_SPIFS_SIZE);

    vfs_spi_ops_t ops = { nor_rdid, nor_rdsr, nor_read, nor_prog, nor_erase_4k, &nor };

    /* 1. 1 MB flash safe fallback: zero writes/erases, USB-only */
    nor.rdid = 0x202014u;
    vfs_fs_t vfs;
    vfs_init(&vfs, &usb_fs);
    assert(vfs_spi_init(&vfs, &ops) == 0);
    assert(vfs.spi_present == 0u && vfs.spi_mounted == 0u);
    assert(nor.prog_calls == 0u && nor.erase_calls == 0u);
    assert(vfs_is_mounted(&vfs) == 0 && strcmp(vfs_backend_name(&vfs), "none") == 0);

    assert(fat32_mount(&usb_fs, ram_read, &disk) == 0);
    fat32_set_write_fn(&usb_fs, ram_write);
    vfs_refresh_active(&vfs);
    assert(vfs_is_mounted(&vfs) == 1 && vfs.active_backend == VFS_USB);

    usb_fs.mounted = 0u;
    vfs_refresh_active(&vfs);
    assert(vfs_is_mounted(&vfs) == 0 && vfs.active_backend == VFS_NONE);

    /* 2. 4 MB flash auto-format, mount, and remount persistence */
    nor.rdid = 0xC22016u;
    nor.rdsr = 0x40u;
    vfs_init(&vfs, &usb_fs);
    assert(vfs_spi_init(&vfs, &ops) == 0);
    assert(vfs.spi_present == 1u && vfs.spi_mounted == 1u);
    assert(vfs.spi_bytes == 4194304u);
    assert(vfs_is_mounted(&vfs) == 1 && vfs.active_backend == VFS_SPI);
    assert(strcmp(vfs_backend_name(&vfs), "spi") == 0);

    uint8_t is_dir = 0u;
    assert(vfs_stat(&vfs, "/pmods", &is_dir, NULL) == 0 && is_dir == 1u);
    assert(vfs_stat(&vfs, "/ssl", &is_dir, NULL) == 0 && is_dir == 1u);

    const char msg[] = "Hello 4MB LittleFS persistence!\n";
    write_vfs_file(&vfs, "/media/hello.txt", msg, (uint32_t)sizeof(msg));
    read_verify_vfs(&vfs, "/media/hello.txt", msg, (uint32_t)sizeof(msg));
    assert(vfs_move(&vfs, "/media/hello.txt", "/media/moved.txt") == 0);
    read_verify_vfs(&vfs, "/media/moved.txt", msg, (uint32_t)sizeof(msg));

    /* Remount on existing image must NOT reformat */
    uint32_t er_before_remount = nor.erase_calls;
    vfs_fs_t vfs2;
    vfs_init(&vfs2, &usb_fs);
    assert(vfs_spi_init(&vfs2, &ops) == 0);
    assert(nor.erase_calls == er_before_remount);
    read_verify_vfs(&vfs2, "/media/moved.txt", msg, (uint32_t)sizeof(msg));
    assert(vfs_delete_recursive(&vfs2, "/media/moved.txt") == 0);
    assert(vfs_stat(&vfs2, "/media/moved.txt", NULL, NULL) != 0);

    uint32_t tot = 0, used = 0, fr = 0;
    assert(vfs_spi_stats(&vfs2, &tot, &used, &fr) == 0);
    assert(tot == VFS_SPIFS_SIZE && used > 0u && used + fr == tot);

    /* 3. Modules & playlists working purely on 4 MB SPI LittleFS (no USB) */
    static uint8_t stage_buf[16384];
    pmod_mgr_t pmgr;
    pmod_mgr_init(&pmgr, NULL);
    pmod_usb_ctx_t pctx;
    memset(&pctx, 0, sizeof(pctx));
    pctx.mgr     = &pmgr;
    pctx.fs      = &vfs2;
    pctx.stage_buf = stage_buf;
    pctx.stage_cap = sizeof(stage_buf);
    pctx.load_fn = mock_pmod_load;

    uint8_t mod_ice[1024], mod_snap[1024], mod_rtp[1024];
    make_fake_pmod(mod_ice, sizeof(mod_ice), "icecast", sizeof(mod_ice));
    make_fake_pmod(mod_snap, sizeof(mod_snap), "snapcast", sizeof(mod_snap));
    make_fake_pmod(mod_rtp, sizeof(mod_rtp), "rtp", sizeof(mod_rtp));

    assert(pmod_usb_handle_upload(&pctx, "icecast.pmod", mod_ice, sizeof(mod_ice)) >= 0);
    assert(pmod_usb_handle_upload(&pctx, "snapcast.pmod", mod_snap, sizeof(mod_snap)) >= 0);
    assert(pmod_usb_handle_upload(&pctx, "rtp_udp.pmod", mod_rtp, sizeof(mod_rtp)) >= 0);
    assert(pmod_is_loaded(&pmgr, "rtp_udp.pmod") >= 0);
    assert(pmod_is_loaded(&pmgr, "snapcast.pmod") < 0); /* exclusive speaker */
    assert(pmod_usb_set_enabled(&pctx, "snapcast.pmod", 1) == 0);
    assert(pmod_is_loaded(&pmgr, "snapcast.pmod") >= 0);
    assert(pmod_is_loaded(&pmgr, "rtp_udp.pmod") < 0);

    static uint8_t pl_io[PLAYLIST_IO_BUF_SIZE];
    static pl_doc_t pdoc;
    memset(&pdoc, 0, sizeof(pdoc));
    pdoc.count = 1u;
    snprintf(pdoc.entries[0].uri, sizeof(pdoc.entries[0].uri), "http://example.invalid:8000/stream");
    snprintf(pdoc.entries[0].title, sizeof(pdoc.entries[0].title), "Test Stream");
    assert(pl_save(&vfs2, "InternalMix", &pdoc, pl_io, sizeof(pl_io)) == 0);
    pl_list_item_t pl_items[8];
    assert(pl_list(&vfs2, pl_items, 8u) == 1u);
    assert(strcmp(pl_items[0].name, "InternalMix") == 0);
    pl_mgr_t plm;
    pl_mgr_init(&plm, &vfs2, pl_io, sizeof(pl_io));
    plm.play_local_fn = dummy_play_local;
    plm.play_http_fn  = dummy_play_http;
    plm.stop_fn       = dummy_stop;
    assert(pl_load(&vfs2, "InternalMix", &pdoc, pl_io, sizeof(pl_io)) == 0);
    assert(pdoc.count == 1u);
    assert(pl_delete(&vfs2, "InternalMix") == 0);

    /* Seed stale files on LittleFS before USB sync test */
    write_vfs_file(&vfs2, "/pmods/stale.pmod", mod_ice, 128u);
    write_vfs_file(&vfs2, "/ssl/old_root.pem", "OLD", 3u);

    /* 4. USB primary priority & mirror sync of /pmods, /pmods-disabled, /ssl */
    usb_fs.mounted = 1u;
    vfs_refresh_active(&vfs2);
    assert(vfs2.active_backend == VFS_USB);

    assert(fat32_mkdir(&usb_fs, "/pmods") == 0);
    assert(fat32_mkdir(&usb_fs, "/pmods-disabled") == 0);
    assert(fat32_mkdir(&usb_fs, "/ssl") == 0);
    write_fat_file(&usb_fs, "/pmods/icecast.pmod", mod_ice, sizeof(mod_ice));
    write_fat_file(&usb_fs, "/pmods/snapcast.pmod", mod_snap, sizeof(mod_snap));
    write_fat_file(&usb_fs, "/pmods-disabled/rtp_udp.pmod", mod_rtp, sizeof(mod_rtp));
    const char pem[] = "-----BEGIN CERTIFICATE-----\nMIIBTG\n-----END CERTIFICATE-----\n";
    write_fat_file(&usb_fs, "/ssl/ca.pem", pem, (uint32_t)(sizeof(pem) - 1u));

    vfs_sync_stats_t st;
    static uint8_t sync_buf[4096];
    assert(vfs_spi_sync_from_usb(&vfs2, sync_buf, sizeof(sync_buf), &st) == 0);
    assert(st.files_copied == 4u && st.pmods_count == 2u && st.pmods_disabled_count == 1u &&
           st.ssl_count == 1u && st.ssl_present == 1u);
    assert(st.files_removed >= 2u); /* stale.pmod + old_root.pem + snapcast in disabled? */

    /* Remove /ssl on USB and sync again -> existing /ssl/ca.pem on flash is preserved! */
    assert(fat32_delete_recursive(&usb_fs, "/ssl") == 0);
    assert(vfs_spi_sync_from_usb(&vfs2, sync_buf, sizeof(sync_buf), &st) == 0);
    assert(st.ssl_present == 0u);

    /* Unplug USB -> automatically falls back to SPI and sees mirrored files */
    usb_fs.mounted = 0u;
    vfs_refresh_active(&vfs2);
    assert(vfs2.active_backend == VFS_SPI);
    read_verify_vfs(&vfs2, "/pmods/icecast.pmod", mod_ice, sizeof(mod_ice));
    read_verify_vfs(&vfs2, "/pmods-disabled/rtp_udp.pmod", mod_rtp, sizeof(mod_rtp));
    read_verify_vfs(&vfs2, "/ssl/ca.pem", pem, (uint32_t)(sizeof(pem) - 1u));
    assert(vfs_stat(&vfs2, "/pmods/stale.pmod", NULL, NULL) != 0);
    assert(vfs_stat(&vfs2, "/ssl/old_root.pem", NULL, NULL) != 0);

    /* 5. Format clears LittleFS contents and recreates default folders */
    assert(vfs_spi_format(&vfs2) == 0);
    assert(vfs_stat(&vfs2, "/pmods/icecast.pmod", NULL, NULL) != 0);
    assert(vfs_stat(&vfs2, "/pmods", &is_dir, NULL) == 0 && is_dir == 1u);
    assert(vfs_stat(&vfs2, "/ssl", &is_dir, NULL) == 0 && is_dir == 1u);

    /* Re-plugging USB switches back to USB */
    usb_fs.mounted = 1u;
    vfs_refresh_active(&vfs2);
    assert(vfs2.active_backend == VFS_USB);

    /* 6. Direct SPIFS APIs operate on SPI flash even while USB is active primary */
    assert(vfs_spi_mkdir(&vfs2, "/direct_dir") == 0);
    assert(vfs_spi_mkdir(&vfs2, "/..") < 0);
    vfs_file_t spf;
    assert(vfs_spi_create(&vfs2, "/direct_dir/note.txt", &spf) == 0);
    assert(vfs_write(&vfs2, &spf, "SPI", 3u) == 3);
    assert(vfs_close(&vfs2, &spf) == 0);
    int spi_cnt = 0;
    assert(vfs_spi_list_dir(&vfs2, "/direct_dir", count_spifs_cb, &spi_cnt) == 1 && spi_cnt == 1);
    assert(fat32_list_dir(&usb_fs, "/direct_dir", NULL, NULL) < 0); /* USB untouched */
    assert(vfs_spi_delete_recursive(&vfs2, "/direct_dir") == 0);
    spi_cnt = 0;
    assert(vfs_spi_list_dir(&vfs2, "/direct_dir", count_spifs_cb, &spi_cnt) < 0);

    free(nor.mem);
    free(disk.img);
    printf("PASS test_m16_unit: 1MB fallback, 4MB LittleFS, remount, USB fallback, modules/playlists & mirror sync verified!\n");
    return 0;
}
