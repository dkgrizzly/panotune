// SPDX-License-Identifier: GPL-3.0-or-later
// Unified Storage VFS (USB FAT32 Primary + 4 MB SPI NOR LittleFS Fallback)

#ifndef VFS_H
#define VFS_H

#include <stdint.h>
#include "fat32.h"
#include "lfs.h"

#define VFS_SPIFS_OFFSET          0x100000u
#define VFS_SPIFS_SIZE            0x300000u
#define VFS_SPIFS_BLOCK_SIZE      4096u
#define VFS_SPIFS_BLOCK_COUNT     (VFS_SPIFS_SIZE / VFS_SPIFS_BLOCK_SIZE)

#define VFS_SPIFS_G2_OFFSET       0x980000u
#define VFS_SPIFS_G2_SIZE         0x640000u
#define VFS_SPIFS_G2_BLOCK_COUNT  (VFS_SPIFS_G2_SIZE / VFS_SPIFS_BLOCK_SIZE)

#define VFS_SPIFS_G2C_OFFSET      0x6D0000u
#define VFS_SPIFS_G2C_SIZE        0x120000u
#define VFS_SPIFS_G2C_BLOCK_COUNT (VFS_SPIFS_G2C_SIZE / VFS_SPIFS_BLOCK_SIZE)

typedef enum {
    VFS_NONE = 0,
    VFS_USB  = 1,
    VFS_SPI  = 2
} vfs_backend_t;

typedef struct {
    char     name[FAT_MAX_NAME];
    uint8_t  attr;
    uint32_t size;
} vfs_dirent_t;

typedef int (*vfs_dir_cb_t)(const vfs_dirent_t *ent, void *user);

typedef struct {
    uint32_t               size;
    uint32_t               pos;
    uint8_t                is_lfs;
    uint8_t                open;
    uint8_t                writing;
    fat32_file_t           fat;
    lfs_file_t             lfs;
    struct lfs_file_config lfs_cfg;
    uint8_t                lfs_buf[256];
} vfs_file_t;

typedef struct {
    uint32_t (*rdid)(void *ctx);
    uint8_t  (*rdsr)(void *ctx);
    int      (*read)(void *ctx, uint32_t off, void *dst, uint32_t len);
    int      (*prog)(void *ctx, uint32_t off, const void *src, uint32_t len);
    int      (*erase_4k)(void *ctx, uint32_t off);
    void      *ctx;
    int      (*sync)(void *ctx);
} vfs_spi_ops_t;

typedef struct {
    uint32_t files_copied;
    uint32_t files_removed;
    uint32_t bytes_copied;
    uint32_t pmods_count;
    uint32_t pmods_disabled_count;
    uint32_t ssl_count;
    uint8_t  ssl_present;
} vfs_sync_stats_t;

typedef struct {
    fat32_fs_t        *usb_fs;
    vfs_spi_ops_t      spi_ops;
    lfs_t              lfs;
    struct lfs_config  lfs_cfg;
    uint8_t            lfs_read_buf[256];
    uint8_t            lfs_prog_buf[256];
    uint8_t            lfs_lookahead_buf[64];
    uint32_t           spi_rdid;
    uint32_t           spi_bytes;
    uint32_t           spifs_offset;
    uint32_t           spifs_size;
    uint32_t           spifs_block_size;
    uint32_t           spifs_block_count;
    uint8_t            spi_rdsr;
    uint8_t            spi_present;
    uint8_t            spi_mounted;
    uint8_t            mounted;
    vfs_backend_t      active_backend;
} vfs_fs_t;

uint32_t    vfs_detect_flash_bytes(uint32_t rdid);
void        vfs_init(vfs_fs_t *vfs, fat32_fs_t *usb_fs);
void        vfs_refresh_active(vfs_fs_t *vfs);
int         vfs_spi_init(vfs_fs_t *vfs, const vfs_spi_ops_t *ops);
int         vfs_spi_format(vfs_fs_t *vfs);
int         vfs_spi_stats(vfs_fs_t *vfs, uint32_t *total_bytes, uint32_t *used_bytes, uint32_t *free_bytes);
int         vfs_is_mounted(const vfs_fs_t *vfs);
const char *vfs_backend_name(const vfs_fs_t *vfs);

int vfs_list_dir(vfs_fs_t *vfs, const char *path, vfs_dir_cb_t cb, void *user);
int vfs_stat(vfs_fs_t *vfs, const char *path, uint8_t *is_dir_out, uint32_t *size_out);
int vfs_open(vfs_fs_t *vfs, const char *path, vfs_file_t *file);
int vfs_read(vfs_fs_t *vfs, vfs_file_t *file, void *dst, uint32_t len);
int vfs_create(vfs_fs_t *vfs, const char *path, vfs_file_t *file);
int vfs_write(vfs_fs_t *vfs, vfs_file_t *file, const void *src, uint32_t len);
int vfs_close(vfs_fs_t *vfs, vfs_file_t *file);
int vfs_delete_recursive(vfs_fs_t *vfs, const char *path);
int vfs_mkdir(vfs_fs_t *vfs, const char *path);
int vfs_move(vfs_fs_t *vfs, const char *src_path, const char *dst_path);

int vfs_spi_list_dir(vfs_fs_t *vfs, const char *path, vfs_dir_cb_t cb, void *user);
int vfs_spi_read_file(vfs_fs_t *vfs, const char *path, uint8_t *buf, uint32_t max_len);
int vfs_spi_create(vfs_fs_t *vfs, const char *path, vfs_file_t *file);
int vfs_spi_mkdir(vfs_fs_t *vfs, const char *path);
int vfs_spi_delete_recursive(vfs_fs_t *vfs, const char *path);

int vfs_spi_sync_from_usb(vfs_fs_t *vfs, uint8_t *io_buf, uint32_t io_cap, vfs_sync_stats_t *stats_out);

#endif
