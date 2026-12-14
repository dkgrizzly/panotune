// SPDX-License-Identifier: GPL-3.0-or-later
// Unified Storage VFS (USB FAT32 Primary + 4 MB SPI NOR LittleFS Fallback)

#include "vfs.h"
#include "panotune_regs.h"
#include <stddef.h>

#if !defined(PMOD_HOST_TEST) && !defined(NET_HOST_TEST) && !defined(VFS_HOST_TEST)
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

int memcmp(const void *s1, const void *s2, size_t n)
{
    const uint8_t *a = (const uint8_t *)s1;
    const uint8_t *b = (const uint8_t *)s2;
    for (size_t i = 0u; i < n; i++) {
        if (a[i] != b[i])
            return (int)a[i] - (int)b[i];
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0u;
    while (s && s[n])
        n++;
    return n;
}

char *strchr(const char *s, int c)
{
    char ch = (char)c;
    while (*s) {
        if (*s == ch)
            return (char *)s;
        s++;
    }
    return (ch == 0) ? (char *)s : 0;
}

size_t strspn(const char *s, const char *accept)
{
    size_t n = 0u;
    while (s[n]) {
        const char *a = accept;
        int hit = 0;
        while (*a) {
            if (*a++ == s[n]) {
                hit = 1;
                break;
            }
        }
        if (!hit)
            break;
        n++;
    }
    return n;
}

size_t strcspn(const char *s, const char *reject)
{
    size_t n = 0u;
    while (s[n]) {
        const char *r = reject;
        while (*r) {
            if (*r++ == s[n])
                return n;
        }
        n++;
    }
    return n;
}

char *strcpy(char *dst, const char *src)
{
    char *out = dst;
    while ((*dst++ = *src++) != 0) {
    }
    return out;
}
#endif

uint32_t lfs_crc(uint32_t crc, const void *buffer, size_t size)
{
    static const uint32_t rtable[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
    };
    const uint8_t *data = (const uint8_t *)buffer;
    for (size_t i = 0u; i < size; i++) {
        crc = (crc >> 4) ^ rtable[(crc ^ (data[i] >> 0)) & 0x0Fu];
        crc = (crc >> 4) ^ rtable[(crc ^ (data[i] >> 4)) & 0x0Fu];
    }
    return crc;
}

static void v_zero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++)
        p[i] = 0u;
}

static void v_copy(char *dst, uint32_t max_len, const char *src)
{
    uint32_t i = 0u;
    if (!src)
        src = "";
    while (src[i] && (i + 1u) < max_len) {
        dst[i] = src[i];
        i++;
    }
    if (max_len > 0u)
        dst[i] = 0;
}

static int v_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a++ != *b++)
            return 0;
    }
    return (*a == 0 && *b == 0);
}

static void v_join_path(char *dst, uint32_t cap, const char *dir, const char *name)
{
    uint32_t p = 0u;
    if (!dir || !dir[0] || v_eq(dir, "/")) {
        if (p + 1u < cap)
            dst[p++] = '/';
    } else {
        while (dir[p] && (p + 1u) < cap) {
            dst[p] = dir[p];
            p++;
        }
        if (p > 0u && dst[p - 1u] != '/' && (p + 1u) < cap)
            dst[p++] = '/';
    }
    while (name && *name && (p + 1u) < cap)
        dst[p++] = *name++;
    if (cap > 0u)
        dst[p] = 0;
}

static const char *norm_lfs_path(const char *path)
{
    if (!path || !path[0])
        return "/";
    return path;
}

static int v_has_dotdot(const char *p)
{
    if (!p)
        return 1;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *seg = p;
        while (*p && *p != '/') p++;
        if ((p - seg) == 2 && seg[0] == '.' && seg[1] == '.')
            return 1;
    }
    return 0;
}

uint32_t vfs_detect_flash_bytes(uint32_t rdid)
{
    if (rdid == 0u || rdid == 0xFFFFFFu)
        return 0u;
    uint32_t cap = rdid & 0xFFu;
    if (cap >= 0x10u && cap <= 0x18u)
        return 1u << cap;
    return 0u;
}

static int bd_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *buf, lfs_size_t size)
{
    vfs_fs_t *vfs = (vfs_fs_t *)c->context;
    if (!vfs || !vfs->spi_ops.read)
        return LFS_ERR_IO;
    uint32_t phys = (uint32_t)block * c->block_size + (uint32_t)off;
    return (vfs->spi_ops.read(vfs->spi_ops.ctx, phys, buf, (uint32_t)size) == 0) ? 0 : LFS_ERR_IO;
}

static int bd_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buf, lfs_size_t size)
{
    vfs_fs_t *vfs = (vfs_fs_t *)c->context;
    if (!vfs || !vfs->spi_ops.prog)
        return LFS_ERR_IO;
    uint32_t phys = (uint32_t)block * c->block_size + (uint32_t)off;
    return (vfs->spi_ops.prog(vfs->spi_ops.ctx, phys, buf, (uint32_t)size) == 0) ? 0 : LFS_ERR_IO;
}

static int bd_erase(const struct lfs_config *c, lfs_block_t block)
{
    vfs_fs_t *vfs = (vfs_fs_t *)c->context;
    if (!vfs || !vfs->spi_ops.erase_4k)
        return LFS_ERR_IO;
    uint32_t phys = (uint32_t)block * c->block_size;
    return (vfs->spi_ops.erase_4k(vfs->spi_ops.ctx, phys) == 0) ? 0 : LFS_ERR_IO;
}

static int bd_sync(const struct lfs_config *c)
{
    vfs_fs_t *vfs = (vfs_fs_t *)c->context;
    if (vfs && vfs->spi_ops.sync)
        return (vfs->spi_ops.sync(vfs->spi_ops.ctx) == 0) ? 0 : LFS_ERR_IO;
    return 0;
}

static int lfs_mkdir_p(lfs_t *lfs, const char *path)
{
    if (!path || !path[0] || v_eq(path, "/"))
        return 0;
    char tmp[160];
    v_copy(tmp, sizeof(tmp), path);
    for (uint32_t i = 1u; tmp[i]; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            int rc = lfs_mkdir(lfs, tmp);
            if (rc < 0 && rc != LFS_ERR_EXIST)
                return -1;
            tmp[i] = '/';
        }
    }
    int rc = lfs_mkdir(lfs, tmp);
    if (rc == LFS_ERR_EXIST) {
        struct lfs_info info;
        if (lfs_stat(lfs, tmp, &info) < 0 || info.type != LFS_TYPE_DIR)
            return -1;
        return 0;
    }
    return (rc >= 0) ? 0 : -1;
}

static void lfs_ensure_default_dirs(lfs_t *lfs)
{
    static const char *const dirs[] = { "/media", "/pmods", "/pmods-disabled", "/playlists", "/ssl" };
    for (uint32_t i = 0u; i < 5u; i++)
        (void)lfs_mkdir_p(lfs, dirs[i]);
}

void vfs_init(vfs_fs_t *vfs, fat32_fs_t *usb_fs)
{
    if (!vfs)
        return;
    v_zero(vfs, sizeof(*vfs));
    vfs->usb_fs = usb_fs;
    vfs_refresh_active(vfs);
}

void vfs_refresh_active(vfs_fs_t *vfs)
{
    if (!vfs)
        return;
    if (vfs->usb_fs && vfs->usb_fs->mounted) {
        vfs->active_backend = VFS_USB;
        vfs->mounted        = 1u;
    } else if (vfs->spi_mounted) {
        vfs->active_backend = VFS_SPI;
        vfs->mounted        = 1u;
    } else {
        vfs->active_backend = VFS_NONE;
        vfs->mounted        = 0u;
    }
}

static void setup_lfs_cfg(vfs_fs_t *vfs)
{
    v_zero(&vfs->lfs_cfg, sizeof(vfs->lfs_cfg));
    vfs->lfs_cfg.context          = vfs;
    vfs->lfs_cfg.read             = bd_read;
    vfs->lfs_cfg.prog             = bd_prog;
    vfs->lfs_cfg.erase            = bd_erase;
    vfs->lfs_cfg.sync             = bd_sync;
    vfs->lfs_cfg.read_size        = 16u;
    vfs->lfs_cfg.prog_size        = 256u;
    vfs->lfs_cfg.block_size       = vfs->spifs_block_size ? vfs->spifs_block_size : VFS_SPIFS_BLOCK_SIZE;
    vfs->lfs_cfg.block_count      = vfs->spifs_block_count ? vfs->spifs_block_count : VFS_SPIFS_BLOCK_COUNT;
    vfs->lfs_cfg.cache_size       = 256u;
    vfs->lfs_cfg.lookahead_size   = 64u;
    vfs->lfs_cfg.block_cycles     = 500;
    vfs->lfs_cfg.read_buffer      = vfs->lfs_read_buf;
    vfs->lfs_cfg.prog_buffer      = vfs->lfs_prog_buf;
    vfs->lfs_cfg.lookahead_buffer = vfs->lfs_lookahead_buf;
}

int vfs_spi_init(vfs_fs_t *vfs, const vfs_spi_ops_t *ops)
{
    if (!vfs || !ops || !ops->rdid || !ops->read || !ops->prog || !ops->erase_4k)
        return -1;
    if (vfs->spi_mounted) {
        (void)lfs_unmount(&vfs->lfs);
        vfs->spi_mounted = 0u;
    }
    vfs->spi_ops   = *ops;
    vfs->spi_rdid  = ops->rdid(ops->ctx);
    vfs->spi_rdsr  = ops->rdsr ? ops->rdsr(ops->ctx) : 0u;
    vfs->spi_bytes = vfs_detect_flash_bytes(vfs->spi_rdid);
    if (BOARD_IS_G2C()) {
        vfs->spifs_offset      = VFS_SPIFS_G2C_OFFSET;
        vfs->spifs_size        = VFS_SPIFS_G2C_SIZE;
        vfs->spifs_block_size  = VFS_SPIFS_BLOCK_SIZE;
        vfs->spifs_block_count = VFS_SPIFS_G2C_BLOCK_COUNT;
    } else if (BOARD_IS_G2()) {
        vfs->spifs_offset      = VFS_SPIFS_G2_OFFSET;
        vfs->spifs_size        = VFS_SPIFS_G2_SIZE;
        vfs->spifs_block_size  = VFS_SPIFS_BLOCK_SIZE;
        vfs->spifs_block_count = VFS_SPIFS_G2_BLOCK_COUNT;
    } else {
        vfs->spifs_offset      = VFS_SPIFS_OFFSET;
        vfs->spifs_size        = VFS_SPIFS_SIZE;
        vfs->spifs_block_size  = VFS_SPIFS_BLOCK_SIZE;
        vfs->spifs_block_count = VFS_SPIFS_BLOCK_COUNT;
    }
    uint32_t min_flash_end = vfs->spifs_offset + vfs->spifs_size + (BOARD_IS_G2() ? flash_sector_size() : 0u);
    if (vfs->spi_bytes < min_flash_end) {
        vfs->spi_present = 0u;
        vfs->spi_mounted = 0u;
        vfs_refresh_active(vfs);
        return 0;
    }

    vfs->spi_present = 1u;
    setup_lfs_cfg(vfs);
    v_zero(&vfs->lfs, sizeof(vfs->lfs));

    int err = lfs_mount(&vfs->lfs, &vfs->lfs_cfg);
    if (err < 0) {
        err = lfs_format(&vfs->lfs, &vfs->lfs_cfg);
        if (err < 0) {
            vfs_refresh_active(vfs);
            return -2;
        }
        err = lfs_mount(&vfs->lfs, &vfs->lfs_cfg);
        if (err < 0) {
            vfs_refresh_active(vfs);
            return -3;
        }
    }
    vfs->spi_mounted = 1u;
    lfs_ensure_default_dirs(&vfs->lfs);
    vfs_refresh_active(vfs);
    return 0;
}

int vfs_spi_format(vfs_fs_t *vfs)
{
    if (!vfs || !vfs->spi_present)
        return -1;
    if (vfs->spi_mounted) {
        (void)lfs_unmount(&vfs->lfs);
        vfs->spi_mounted = 0u;
    }
    setup_lfs_cfg(vfs);
    v_zero(&vfs->lfs, sizeof(vfs->lfs));
    if (lfs_format(&vfs->lfs, &vfs->lfs_cfg) < 0) {
        vfs_refresh_active(vfs);
        return -2;
    }
    if (lfs_mount(&vfs->lfs, &vfs->lfs_cfg) < 0) {
        vfs_refresh_active(vfs);
        return -3;
    }
    vfs->spi_mounted = 1u;
    lfs_ensure_default_dirs(&vfs->lfs);
    vfs_refresh_active(vfs);
    return 0;
}

int vfs_spi_stats(vfs_fs_t *vfs, uint32_t *total_bytes, uint32_t *used_bytes, uint32_t *free_bytes)
{
    if (total_bytes) *total_bytes = 0u;
    if (used_bytes)  *used_bytes  = 0u;
    if (free_bytes)  *free_bytes  = 0u;
    if (!vfs || !vfs->spi_mounted)
        return -1;
    lfs_ssize_t used_blk = lfs_fs_size(&vfs->lfs);
    if (used_blk < 0)
        return -2;
    uint32_t bsz  = vfs->spifs_block_size ? vfs->spifs_block_size : VFS_SPIFS_BLOCK_SIZE;
    uint32_t tot  = vfs->spifs_size ? vfs->spifs_size : VFS_SPIFS_SIZE;
    uint32_t used = (uint32_t)used_blk * bsz;
    if (used > tot)
        used = tot;
    if (total_bytes) *total_bytes = tot;
    if (used_bytes)  *used_bytes  = used;
    if (free_bytes)  *free_bytes  = tot - used;
    return 0;
}

int vfs_is_mounted(const vfs_fs_t *vfs)
{
    return (vfs && vfs->mounted) ? 1 : 0;
}

const char *vfs_backend_name(const vfs_fs_t *vfs)
{
    if (!vfs || !vfs->mounted)
        return "none";
    if (vfs->active_backend == VFS_USB)
        return "usb";
    if (vfs->active_backend == VFS_SPI)
        return "spi";
    return "none";
}

typedef struct {
    vfs_dir_cb_t cb;
    void        *user;
} fat_list_wrap_t;

static int fat_list_wrap_cb(const fat32_dirent_t *ent, void *user)
{
    fat_list_wrap_t *w = (fat_list_wrap_t *)user;
    vfs_dirent_t ve;
    v_copy(ve.name, sizeof(ve.name), ent->name);
    ve.attr = ent->attr;
    ve.size = ent->size;
    return w->cb(&ve, w->user);
}

int vfs_spi_list_dir(vfs_fs_t *vfs, const char *path, vfs_dir_cb_t cb, void *user)
{
    if (!vfs || !vfs->spi_mounted || !cb || v_has_dotdot(path ? path : "/"))
        return -1;
    lfs_dir_t dir;
    if (lfs_dir_open(&vfs->lfs, &dir, norm_lfs_path(path)) < 0)
        return -1;
    struct lfs_info info;
    int cnt = 0;
    for (;;) {
        int r = lfs_dir_read(&vfs->lfs, &dir, &info);
        if (r < 0) {
            (void)lfs_dir_close(&vfs->lfs, &dir);
            return -2;
        }
        if (r == 0)
            break;
        if (v_eq(info.name, ".") || v_eq(info.name, ".."))
            continue;
        vfs_dirent_t ve;
        v_copy(ve.name, sizeof(ve.name), info.name);
        ve.attr = (info.type == LFS_TYPE_DIR) ? 0x10u : 0x20u;
        ve.size = (info.type == LFS_TYPE_DIR) ? 0u : (uint32_t)info.size;
        cnt++;
        if (cb(&ve, user) != 0)
            break;
    }
    (void)lfs_dir_close(&vfs->lfs, &dir);
    return cnt;
}

int vfs_list_dir(vfs_fs_t *vfs, const char *path, vfs_dir_cb_t cb, void *user)
{
    if (!vfs || !vfs->mounted || !cb)
        return -1;
    if (vfs->active_backend == VFS_USB) {
        fat_list_wrap_t w = { cb, user };
        return fat32_list_dir(vfs->usb_fs, path, fat_list_wrap_cb, &w);
    }
    return vfs_spi_list_dir(vfs, path, cb, user);
}

int vfs_stat(vfs_fs_t *vfs, const char *path, uint8_t *is_dir_out, uint32_t *size_out)
{
    if (!vfs || !vfs->mounted || !path || !path[0])
        return -1;
    if (vfs->active_backend == VFS_USB) {
        if (v_eq(path, "/")) {
            if (is_dir_out) *is_dir_out = 1u;
            if (size_out)   *size_out   = 0u;
            return 0;
        }
        fat32_file_t f;
        if (fat32_open(vfs->usb_fs, path, &f) == 0) {
            if (is_dir_out) *is_dir_out = 0u;
            if (size_out)   *size_out   = f.size;
            return 0;
        }
        /* Might be a directory: test list_dir without reading entries */
        if (fat32_list_dir(vfs->usb_fs, path, 0, 0) >= 0) {
            if (is_dir_out) *is_dir_out = 1u;
            if (size_out)   *size_out   = 0u;
            return 0;
        }
        return -1;
    }
    struct lfs_info info;
    if (lfs_stat(&vfs->lfs, norm_lfs_path(path), &info) < 0)
        return -1;
    if (is_dir_out) *is_dir_out = (info.type == LFS_TYPE_DIR) ? 1u : 0u;
    if (size_out)   *size_out   = (info.type == LFS_TYPE_DIR) ? 0u : (uint32_t)info.size;
    return 0;
}

static int lfs_open_with_cfg(lfs_t *lfs, vfs_file_t *file, const char *path, int flags)
{
    v_zero(&file->lfs, sizeof(file->lfs));
    v_zero(&file->lfs_cfg, sizeof(file->lfs_cfg));
    file->lfs_cfg.buffer = file->lfs_buf;
    return lfs_file_opencfg(lfs, &file->lfs, path, flags, &file->lfs_cfg);
}

int vfs_open(vfs_fs_t *vfs, const char *path, vfs_file_t *file)
{
    if (!vfs || !vfs->mounted || !path || !file)
        return -1;
    v_zero(file, sizeof(*file));
    if (vfs->active_backend == VFS_USB) {
        if (fat32_open(vfs->usb_fs, path, &file->fat) != 0)
            return -1;
        file->is_lfs  = 0u;
        file->open    = 1u;
        file->writing = 0u;
        file->size    = file->fat.size;
        file->pos     = 0u;
        return 0;
    }
    struct lfs_info info;
    if (lfs_stat(&vfs->lfs, path, &info) < 0 || info.type != LFS_TYPE_REG)
        return -1;
    if (lfs_open_with_cfg(&vfs->lfs, file, path, LFS_O_RDONLY) < 0)
        return -2;
    file->is_lfs  = 1u;
    file->open    = 1u;
    file->writing = 0u;
    file->size    = (uint32_t)info.size;
    file->pos     = 0u;
    return 0;
}

int vfs_read(vfs_fs_t *vfs, vfs_file_t *file, void *dst, uint32_t len)
{
    if (!vfs || !file || !file->open || !dst)
        return -1;
    if (!file->is_lfs) {
        if (!vfs->usb_fs || !vfs->usb_fs->mounted)
            return -1;
        int n = fat32_read(vfs->usb_fs, &file->fat, dst, len);
        if (n > 0)
            file->pos = file->fat.pos;
        return n;
    }
    if (!vfs->spi_mounted)
        return -1;
    lfs_ssize_t n = lfs_file_read(&vfs->lfs, &file->lfs, dst, (lfs_size_t)len);
    if (n < 0)
        return -2;
    file->pos += (uint32_t)n;
    return (int)n;
}

int vfs_spi_create(vfs_fs_t *vfs, const char *path, vfs_file_t *file)
{
    if (!vfs || !vfs->spi_mounted || !path || !path[0] || !file || v_eq(path, "/") || v_has_dotdot(path))
        return -1;
    v_zero(file, sizeof(*file));
    if (lfs_open_with_cfg(&vfs->lfs, file, path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC) < 0)
        return -2;
    file->is_lfs  = 1u;
    file->open    = 1u;
    file->writing = 1u;
    file->size    = 0u;
    file->pos     = 0u;
    return 0;
}

int vfs_create(vfs_fs_t *vfs, const char *path, vfs_file_t *file)
{
    if (!vfs || !vfs->mounted || !path || !file)
        return -1;
    if (vfs->active_backend == VFS_USB) {
        v_zero(file, sizeof(*file));
        if (fat32_create(vfs->usb_fs, path, &file->fat) != 0)
            return -1;
        file->is_lfs  = 0u;
        file->open    = 1u;
        file->writing = 1u;
        file->size    = 0u;
        file->pos     = 0u;
        return 0;
    }
    return vfs_spi_create(vfs, path, file);
}

int vfs_write(vfs_fs_t *vfs, vfs_file_t *file, const void *src, uint32_t len)
{
    if (!vfs || !file || !file->open || !file->writing)
        return -1;
    if (!file->is_lfs) {
        if (!vfs->usb_fs || !vfs->usb_fs->mounted)
            return -1;
        int n = fat32_write(vfs->usb_fs, &file->fat, src, len);
        if (n > 0) {
            file->pos   = file->fat.pos;
            file->size  = file->fat.size;
        }
        return n;
    }
    if (!vfs->spi_mounted)
        return -1;
    lfs_ssize_t n = lfs_file_write(&vfs->lfs, &file->lfs, src, (lfs_size_t)len);
    if (n < 0)
        return -2;
    file->pos  += (uint32_t)n;
    file->size  = file->pos;
    return (int)n;
}

int vfs_close(vfs_fs_t *vfs, vfs_file_t *file)
{
    if (!file || !file->open)
        return 0;
    file->open = 0u;
    if (!vfs)
        return -1;
    if (!file->is_lfs) {
        if (!file->writing)
            return 0;
        if (!vfs->usb_fs || !vfs->usb_fs->mounted)
            return -1;
        return fat32_close(vfs->usb_fs, &file->fat);
    }
    if (!vfs->spi_mounted)
        return -1;
    return (lfs_file_close(&vfs->lfs, &file->lfs) >= 0) ? 0 : -1;
}

static int lfs_remove_recursive(lfs_t *lfs, const char *path, int depth)
{
    if (!path || !path[0] || v_eq(path, "/") || depth > 8)
        return -1;
    struct lfs_info info;
    if (lfs_stat(lfs, path, &info) < 0)
        return -1;
    if (info.type == LFS_TYPE_DIR) {
        for (;;) {
            lfs_dir_t dir;
            if (lfs_dir_open(lfs, &dir, path) < 0)
                return -2;
            char child_name[FAT_MAX_NAME];
            child_name[0] = 0;
            struct lfs_info ci;
            for (;;) {
                int r = lfs_dir_read(lfs, &dir, &ci);
                if (r <= 0)
                    break;
                if (v_eq(ci.name, ".") || v_eq(ci.name, ".."))
                    continue;
                v_copy(child_name, sizeof(child_name), ci.name);
                break;
            }
            (void)lfs_dir_close(lfs, &dir);
            if (!child_name[0])
                break;
            char cpath[256];
            v_join_path(cpath, sizeof(cpath), path, child_name);
            if (lfs_remove_recursive(lfs, cpath, depth + 1) != 0)
                return -3;
        }
    }
    return (lfs_remove(lfs, path) >= 0) ? 0 : -4;
}

int vfs_spi_delete_recursive(vfs_fs_t *vfs, const char *path)
{
    if (!vfs || !vfs->spi_mounted || !path || !path[0] || v_eq(path, "/") || v_has_dotdot(path))
        return -1;
    return lfs_remove_recursive(&vfs->lfs, path, 0);
}

int vfs_spi_mkdir(vfs_fs_t *vfs, const char *path)
{
    if (!vfs || !vfs->spi_mounted || !path || !path[0] || v_eq(path, "/") || v_has_dotdot(path))
        return -1;
    return lfs_mkdir_p(&vfs->lfs, path);
}

int vfs_spi_read_file(vfs_fs_t *vfs, const char *path, uint8_t *buf, uint32_t max_len)
{
    if (!vfs || !vfs->spi_mounted || !path || !path[0] || !buf || max_len == 0u || v_has_dotdot(path))
        return -1;
    vfs_file_t f;
    v_zero(&f, sizeof(f));
    if (lfs_open_with_cfg(&vfs->lfs, &f, norm_lfs_path(path), LFS_O_RDONLY) < 0)
        return -2;
    uint32_t tot = 0u;
    while (tot < max_len) {
        lfs_ssize_t n = lfs_file_read(&vfs->lfs, &f.lfs, buf + tot, (lfs_size_t)(max_len - tot));
        if (n < 0) {
            (void)lfs_file_close(&vfs->lfs, &f.lfs);
            return -3;
        }
        if (n == 0)
            break;
        tot += (uint32_t)n;
    }
    (void)lfs_file_close(&vfs->lfs, &f.lfs);
    return (int)tot;
}

int vfs_delete_recursive(vfs_fs_t *vfs, const char *path)
{
    if (!vfs || !vfs->mounted || !path || !path[0] || v_eq(path, "/"))
        return -1;
    if (vfs->active_backend == VFS_USB)
        return fat32_delete_recursive(vfs->usb_fs, path);
    return vfs_spi_delete_recursive(vfs, path);
}

int vfs_mkdir(vfs_fs_t *vfs, const char *path)
{
    if (!vfs || !vfs->mounted || !path || !path[0])
        return -1;
    if (vfs->active_backend == VFS_USB)
        return fat32_mkdir(vfs->usb_fs, path);
    return vfs_spi_mkdir(vfs, path);
}

int vfs_move(vfs_fs_t *vfs, const char *src_path, const char *dst_path)
{
    if (!vfs || !vfs->mounted || !src_path || !dst_path)
        return -1;
    if (vfs->active_backend == VFS_USB)
        return fat32_move(vfs->usb_fs, src_path, dst_path);
    return (lfs_rename(&vfs->lfs, src_path, dst_path) >= 0) ? 0 : -1;
}

#define SYNC_MAX_ENTS 48u

typedef struct {
    char    names[SYNC_MAX_ENTS][FAT_MAX_NAME];
    uint8_t is_dir[SYNC_MAX_ENTS];
    uint32_t count;
} sync_dir_list_t;

static sync_dir_list_t g_sync_src[3];
static sync_dir_list_t g_sync_dst;
static vfs_file_t      g_sync_dst_file;

static int collect_fat_sync_cb(const fat32_dirent_t *ent, void *user)
{
    sync_dir_list_t *dl = (sync_dir_list_t *)user;
    if (!ent || !ent->name[0] || v_eq(ent->name, ".") || v_eq(ent->name, ".."))
        return 0;
    if (dl->count >= SYNC_MAX_ENTS)
        return 1;
    uint32_t idx = dl->count++;
    v_copy(dl->names[idx], FAT_MAX_NAME, ent->name);
    dl->is_dir[idx] = (uint8_t)((ent->attr & 0x10u) ? 1u : 0u);
    return 0;
}

static int sync_list_contains(const sync_dir_list_t *dl, const char *name)
{
    for (uint32_t i = 0u; i < dl->count; i++) {
        if (v_eq(dl->names[i], name))
            return 1;
    }
    return 0;
}

static int sync_copy_one_file(vfs_fs_t *vfs, const char *path, uint8_t *io_buf, uint32_t io_cap, uint32_t *bytes_out)
{
    fat32_file_t sf;
    if (fat32_open(vfs->usb_fs, path, &sf) != 0)
        return -1;
    struct lfs_info info;
    if (lfs_stat(&vfs->lfs, path, &info) >= 0 && info.type == LFS_TYPE_DIR) {
        if (lfs_remove_recursive(&vfs->lfs, path, 0) != 0)
            return -2;
    }
    if (lfs_open_with_cfg(&vfs->lfs, &g_sync_dst_file, path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC) < 0)
        return -3;

    uint32_t copied = 0u;
    int err = 0;
    for (;;) {
        int n = fat32_read(vfs->usb_fs, &sf, io_buf, io_cap);
        if (n < 0) {
            err = -4;
            break;
        }
        if (n == 0)
            break;
        uint32_t off = 0u;
        while (off < (uint32_t)n) {
            lfs_ssize_t w = lfs_file_write(&vfs->lfs, &g_sync_dst_file.lfs, io_buf + off, (lfs_size_t)((uint32_t)n - off));
            if (w <= 0) {
                err = -5;
                break;
            }
            off += (uint32_t)w;
        }
        if (err != 0)
            break;
        copied += (uint32_t)n;
    }
    if (lfs_file_close(&vfs->lfs, &g_sync_dst_file.lfs) < 0 && err == 0)
        err = -6;
    if (err == 0 && bytes_out)
        *bytes_out += copied;
    return err;
}

static int sync_remove_stale_lfs(vfs_fs_t *vfs, const char *dir_path, const sync_dir_list_t *keep, uint32_t *removed_out)
{
    g_sync_dst.count = 0u;
    lfs_dir_t dir;
    if (lfs_dir_open(&vfs->lfs, &dir, dir_path) < 0)
        return -1;
    struct lfs_info info;
    for (;;) {
        int r = lfs_dir_read(&vfs->lfs, &dir, &info);
        if (r <= 0)
            break;
        if (v_eq(info.name, ".") || v_eq(info.name, ".."))
            continue;
        if (!sync_list_contains(keep, info.name) && g_sync_dst.count < SYNC_MAX_ENTS)
            v_copy(g_sync_dst.names[g_sync_dst.count++], FAT_MAX_NAME, info.name);
    }
    (void)lfs_dir_close(&vfs->lfs, &dir);

    for (uint32_t i = 0u; i < g_sync_dst.count; i++) {
        char cpath[256];
        v_join_path(cpath, sizeof(cpath), dir_path, g_sync_dst.names[i]);
        if (lfs_remove_recursive(&vfs->lfs, cpath, 0) != 0)
            return -2;
        if (removed_out)
            (*removed_out)++;
    }
    return 0;
}

static int sync_usb_dir(vfs_fs_t *vfs, const char *dir_path, uint8_t *io_buf, uint32_t io_cap,
                        int depth, vfs_sync_stats_t *st, uint32_t *dir_files_out)
{
    if (depth > 2)
        return 0;
    sync_dir_list_t *dl = &g_sync_src[depth];
    dl->count = 0u;
    if (fat32_list_dir(vfs->usb_fs, dir_path, collect_fat_sync_cb, dl) < 0)
        return 1; /* absent on USB */

    if (lfs_mkdir_p(&vfs->lfs, dir_path) != 0)
        return -1;

    for (uint32_t i = 0u; i < dl->count; i++) {
        char cpath[256];
        v_join_path(cpath, sizeof(cpath), dir_path, dl->names[i]);
        if (dl->is_dir[i]) {
            if (depth < 2) {
                int rc = sync_usb_dir(vfs, cpath, io_buf, io_cap, depth + 1, st, dir_files_out);
                if (rc < 0)
                    return rc;
            }
        } else {
            uint32_t fbytes = 0u;
            if (sync_copy_one_file(vfs, cpath, io_buf, io_cap, &fbytes) != 0)
                return -2;
            st->files_copied++;
            st->bytes_copied += fbytes;
            if (dir_files_out)
                (*dir_files_out)++;
        }
    }

    if (sync_remove_stale_lfs(vfs, dir_path, dl, &st->files_removed) != 0)
        return -3;
    return 0;
}

int vfs_spi_sync_from_usb(vfs_fs_t *vfs, uint8_t *io_buf, uint32_t io_cap, vfs_sync_stats_t *stats_out)
{
    if (!vfs || !vfs->usb_fs || !vfs->usb_fs->mounted || !vfs->spi_mounted || !io_buf || io_cap < 512u)
        return -1;
    vfs_sync_stats_t st;
    v_zero(&st, sizeof(st));

    int r_en = sync_usb_dir(vfs, "/pmods", io_buf, io_cap, 0, &st, &st.pmods_count);
    if (r_en < 0)
        return -2;

    int r_dis = sync_usb_dir(vfs, "/pmods-disabled", io_buf, io_cap, 0, &st, &st.pmods_disabled_count);
    if (r_dis < 0)
        return -3;
    if (r_dis > 0 && r_en == 0 && lfs_mkdir_p(&vfs->lfs, "/pmods-disabled") == 0) {
        sync_dir_list_t empty;
        empty.count = 0u;
        if (sync_remove_stale_lfs(vfs, "/pmods-disabled", &empty, &st.files_removed) != 0)
            return -4;
    }

    int r_ssl = sync_usb_dir(vfs, "/ssl", io_buf, io_cap, 0, &st, &st.ssl_count);
    if (r_ssl < 0)
        return -5;
    st.ssl_present = (r_ssl == 0) ? 1u : 0u;

    if (stats_out)
        *stats_out = st;
    return 0;
}
