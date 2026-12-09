// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Read-Only FAT32 / FAT16 Filesystem with LFN Support

#ifndef FAT32_H
#define FAT32_H

#include <stdint.h>

#define FAT_MAX_NAME 128u

typedef int (*fat_read_sectors_fn_t)(void *ctx, uint32_t lba, uint32_t count, void *buf);
typedef int (*fat_write_sectors_fn_t)(void *ctx, uint32_t lba, uint32_t count, const void *buf);

typedef struct {
    char     name[FAT_MAX_NAME];
    uint8_t  attr;
    uint32_t first_cluster;
    uint32_t size;
} fat32_dirent_t;

typedef struct {
    uint32_t first_cluster;
    uint32_t cur_cluster;
    uint32_t size;
    uint32_t pos;
    uint32_t dirent_lba;
    uint8_t  dirent_idx;
    uint8_t  writing;
    uint16_t sec_fill;
    uint8_t  sec_buf[512];
} fat32_file_t;

typedef struct {
    fat_read_sectors_fn_t  read_fn;
    fat_write_sectors_fn_t write_fn;
    void                  *ctx;
    uint8_t                mounted;
    uint8_t                is_fat32;
    uint8_t                num_fats;
    uint32_t               part_lba;
    uint32_t              sec_per_clus;
    uint32_t              rsvd_sec;
    uint32_t              fat_sz;
    uint32_t              root_dir_sectors;
    uint32_t              fat_start_lba;
    uint32_t              first_data_lba;
    uint32_t              root_clus;
    uint32_t              root_dir_lba;
    uint32_t              total_clusters;
    uint32_t              alloc_hint;
    uint32_t              fat_cache_lba;
    uint8_t               fat_cache[512];
} fat32_fs_t;

typedef int (*fat32_dir_cb_t)(const fat32_dirent_t *ent, void *user);

int  fat32_mount(fat32_fs_t *fs, fat_read_sectors_fn_t read_fn, void *ctx);
void fat32_set_write_fn(fat32_fs_t *fs, fat_write_sectors_fn_t write_fn);
int  fat32_list_dir(fat32_fs_t *fs, const char *path, fat32_dir_cb_t cb, void *user);
int  fat32_open(fat32_fs_t *fs, const char *path, fat32_file_t *file);
int  fat32_read(fat32_fs_t *fs, fat32_file_t *file, void *dst, uint32_t len);
int  fat32_create(fat32_fs_t *fs, const char *path, fat32_file_t *file);
int  fat32_write(fat32_fs_t *fs, fat32_file_t *file, const void *src, uint32_t len);
int  fat32_close(fat32_fs_t *fs, fat32_file_t *file);
int  fat32_delete_recursive(fat32_fs_t *fs, const char *path);
int  fat32_mkdir(fat32_fs_t *fs, const char *path);
int  fat32_move(fat32_fs_t *fs, const char *src_path, const char *dst_path);

#endif
