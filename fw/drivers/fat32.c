// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Read-Only FAT32 / FAT16 Filesystem with LFN Support

#include "fat32.h"

static uint16_t rd16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void mem_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++)
        b[i] = 0u;
}

static void mem_copy(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0; i < n; i++)
        d[i] = s[i];
}

static char to_lower_ch(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int str_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (to_lower_ch(*a) != to_lower_ch(*b))
            return 0;
        a++;
        b++;
    }
    return (*a == 0 && *b == 0);
}

static uint32_t clus_to_lba(const fat32_fs_t *fs, uint32_t clus)
{
    return fs->first_data_lba + (clus - 2u) * fs->sec_per_clus;
}

static uint32_t next_cluster(fat32_fs_t *fs, uint32_t clus)
{
    uint32_t fat_off = fs->is_fat32 ? (clus * 4u) : (clus * 2u);
    uint32_t fat_sec = fs->fat_start_lba + (fat_off / 512u);
    uint32_t ent_off = fat_off % 512u;

    if (fs->fat_cache_lba != fat_sec) {
        if (fs->read_fn(fs->ctx, fat_sec, 1u, fs->fat_cache) < 0)
            return 0x0FFFFFFFu;
        fs->fat_cache_lba = fat_sec;
    }

    if (fs->is_fat32)
        return rd32le(fs->fat_cache + ent_off) & 0x0FFFFFFFu;
    uint32_t v = rd16le(fs->fat_cache + ent_off);
    return (v >= 0xFFF8u) ? 0x0FFFFFFFu : v;
}

static int is_eoc(const fat32_fs_t *fs, uint32_t clus)
{
    (void)fs;
    return (clus >= 0x0FFFFFF8u || clus < 2u);
}

static int valid_vbr(const uint8_t sec[512])
{
    if (rd16le(sec + 510) != 0xAA55u)
        return 0;
    if (sec[0] != 0xEBu && sec[0] != 0xE9u)
        return 0;
    if (rd16le(sec + 11) != 512u)
        return 0;
    uint8_t spc = sec[13];
    return (spc != 0u && (spc & (spc - 1u)) == 0u);
}

int fat32_mount(fat32_fs_t *fs, fat_read_sectors_fn_t read_fn, void *ctx)
{
    mem_zero(fs, sizeof(*fs));
    fs->read_fn       = read_fn;
    fs->ctx           = ctx;
    fs->fat_cache_lba = 0xFFFFFFFFu;

    uint8_t sec[512];
    if (read_fn(ctx, 0u, 1u, sec) < 0)
        return -1;
    if (rd16le(sec + 510) != 0xAA55u)
        return -2;

    uint32_t part_lba = 0u;
    if (!valid_vbr(sec)) {
        for (uint32_t p = 0u; p < 4u; p++) {
            const uint8_t *pe = sec + 446u + p * 16u;
            uint8_t ptype = pe[4];
            uint32_t lba  = rd32le(pe + 8);
            if (ptype != 0u && lba != 0u) {
                part_lba = lba;
                break;
            }
        }
        if (part_lba == 0u)
            return -3;
        if (read_fn(ctx, part_lba, 1u, sec) < 0)
            return -1;
        if (!valid_vbr(sec))
            return -4;
    }

    uint32_t rsvd    = rd16le(sec + 14);
    uint32_t num_fat = sec[16];
    uint32_t root_ec = rd16le(sec + 17);
    uint32_t tot16   = rd16le(sec + 19);
    uint32_t fsz16   = rd16le(sec + 22);
    uint32_t tot32   = rd32le(sec + 32);
    uint32_t fsz32   = rd32le(sec + 36);

    uint32_t tot_sec = tot16 ? tot16 : tot32;
    uint32_t fat_sz  = fsz16 ? fsz16 : fsz32;
    uint32_t rdir_s  = ((root_ec * 32u) + 511u) / 512u;
    uint32_t data_s  = tot_sec - (rsvd + num_fat * fat_sz + rdir_s);
    uint32_t spc     = sec[13];
    uint32_t nclus   = data_s / spc;

    fs->part_lba         = part_lba;
    fs->sec_per_clus     = spc;
    fs->rsvd_sec         = rsvd;
    fs->fat_sz           = fat_sz;
    fs->root_dir_sectors = rdir_s;
    fs->fat_start_lba    = part_lba + rsvd;
    fs->first_data_lba   = part_lba + rsvd + num_fat * fat_sz + rdir_s;
    fs->total_clusters   = nclus;
    fs->is_fat32         = (nclus >= 65525u || fsz16 == 0u) ? 1u : 0u;

    if (fs->is_fat32) {
        fs->root_clus    = rd32le(sec + 44);
        fs->root_dir_lba = 0u;
    } else {
        fs->root_clus    = 0u;
        fs->root_dir_lba = part_lba + rsvd + num_fat * fat_sz;
    }

    fs->mounted = 1u;
    return 0;
}

static void decode_sfn(const uint8_t de[32], char out[FAT_MAX_NAME])
{
    uint32_t pos = 0u;
    int end_n = 8;
    while (end_n > 0 && de[end_n - 1] == ' ')
        end_n--;
    for (int i = 0; i < end_n; i++)
        out[pos++] = (char)de[i];

    int end_e = 3;
    while (end_e > 0 && de[8 + end_e - 1] == ' ')
        end_e--;
    if (end_e > 0) {
        out[pos++] = '.';
        for (int i = 0; i < end_e; i++)
            out[pos++] = (char)de[8 + i];
    }
    out[pos] = 0;
}

static void extract_lfn_part(const uint8_t de[32], char *lfn)
{
    static const uint8_t off[13] = {
        1u, 3u, 5u, 7u, 9u, 14u, 16u, 18u, 20u, 22u, 24u, 28u, 30u
    };
    uint8_t seq = de[0] & 0x1Fu;
    if (seq == 0u || seq > 9u)
        return;
    uint32_t base = ((uint32_t)seq - 1u) * 13u;
    for (uint32_t i = 0u; i < 13u; i++) {
        uint16_t uc = rd16le(de + off[i]);
        uint32_t idx = base + i;
        if (idx + 1u >= FAT_MAX_NAME)
            break;
        if (uc == 0x0000u || uc == 0xFFFFu) {
            lfn[idx] = 0;
            break;
        }
        lfn[idx] = (uc < 0x80u) ? (char)uc : '?';
    }
}

static int scan_dir_cluster(fat32_fs_t *fs, uint32_t dir_clus,
                            fat32_dir_cb_t cb, void *user)
{
    uint8_t sec[512];
    char lfn[FAT_MAX_NAME];
    uint8_t has_lfn = 0u;
    mem_zero(lfn, sizeof(lfn));

    if (dir_clus == 0u && !fs->is_fat32) {
        for (uint32_t s = 0u; s < fs->root_dir_sectors; s++) {
            if (fs->read_fn(fs->ctx, fs->root_dir_lba + s, 1u, sec) < 0)
                return -1;
            for (uint32_t e = 0u; e < 16u; e++) {
                const uint8_t *de = sec + e * 32u;
                if (de[0] == 0x00u) return 0;
                if (de[0] == 0xE5u) { has_lfn = 0u; continue; }
                if (de[11] == 0x0Fu) {
                    if (de[0] & 0x40u) mem_zero(lfn, sizeof(lfn));
                    extract_lfn_part(de, lfn);
                    has_lfn = 1u;
                    continue;
                }
                if (de[11] & 0x08u) { has_lfn = 0u; continue; }
                fat32_dirent_t ent;
                if (has_lfn && lfn[0]) {
                    mem_copy(ent.name, lfn, FAT_MAX_NAME);
                    ent.name[FAT_MAX_NAME - 1u] = 0;
                } else {
                    decode_sfn(de, ent.name);
                }
                has_lfn = 0u;
                ent.attr = de[11];
                ent.first_cluster = (uint32_t)rd16le(de + 26);
                ent.size = rd32le(de + 28);
                int r = cb(&ent, user);
                if (r != 0)
                    return r;
            }
        }
        return 0;
    }

    uint32_t clus = (dir_clus == 0u) ? fs->root_clus : dir_clus;
    while (!is_eoc(fs, clus)) {
        uint32_t lba = clus_to_lba(fs, clus);
        for (uint32_t s = 0u; s < fs->sec_per_clus; s++) {
            if (fs->read_fn(fs->ctx, lba + s, 1u, sec) < 0)
                return -1;
            for (uint32_t e = 0u; e < 16u; e++) {
                const uint8_t *de = sec + e * 32u;
                if (de[0] == 0x00u) return 0;
                if (de[0] == 0xE5u) { has_lfn = 0u; continue; }
                if (de[11] == 0x0Fu) {
                    if (de[0] & 0x40u) mem_zero(lfn, sizeof(lfn));
                    extract_lfn_part(de, lfn);
                    has_lfn = 1u;
                    continue;
                }
                if (de[11] & 0x08u) { has_lfn = 0u; continue; }
                fat32_dirent_t ent;
                if (has_lfn && lfn[0]) {
                    mem_copy(ent.name, lfn, FAT_MAX_NAME);
                    ent.name[FAT_MAX_NAME - 1u] = 0;
                } else {
                    decode_sfn(de, ent.name);
                }
                has_lfn = 0u;
                ent.attr = de[11];
                ent.first_cluster = ((uint32_t)rd16le(de + 20) << 16) | rd16le(de + 26);
                ent.size = rd32le(de + 28);
                int r = cb(&ent, user);
                if (r != 0)
                    return r;
            }
        }
        clus = next_cluster(fs, clus);
    }
    return 0;
}

typedef struct {
    const char     *want;
    fat32_dirent_t *out;
    int             found;
} find_ctx_t;

static int find_cb(const fat32_dirent_t *ent, void *user)
{
    find_ctx_t *fc = (find_ctx_t *)user;
    if (str_eq_ci(ent->name, fc->want)) {
        *fc->out = *ent;
        fc->found = 1;
        return 1;
    }
    return 0;
}

static int resolve_path(fat32_fs_t *fs, const char *path, fat32_dirent_t *out, int *is_root)
{
    *is_root = 0;
    const char *p = path ? path : "";
    while (*p == '/')
        p++;
    if (*p == 0) {
        *is_root = 1;
        out->attr = 0x10u;
        out->first_cluster = fs->is_fat32 ? fs->root_clus : 0u;
        out->size = 0u;
        return 0;
    }

    uint32_t cur_dir = fs->is_fat32 ? fs->root_clus : 0u;
    while (*p) {
        char comp[FAT_MAX_NAME];
        uint32_t n = 0u;
        while (*p && *p != '/' && n + 1u < FAT_MAX_NAME)
            comp[n++] = *p++;
        comp[n] = 0;
        while (*p == '/')
            p++;

        fat32_dirent_t hit;
        find_ctx_t fc = { comp, &hit, 0 };
        int rc = scan_dir_cluster(fs, cur_dir, find_cb, &fc);
        if (rc < 0)
            return rc;
        if (!fc.found)
            return -2;
        if (*p == 0) {
            *out = hit;
            return 0;
        }
        if ((hit.attr & 0x10u) == 0u)
            return -3;
        cur_dir = hit.first_cluster;
    }
    return -2;
}

int fat32_list_dir(fat32_fs_t *fs, const char *path, fat32_dir_cb_t cb, void *user)
{
    if (!fs || !fs->mounted)
        return -1;
    fat32_dirent_t dir;
    int is_root = 0;
    int rc = resolve_path(fs, path, &dir, &is_root);
    if (rc < 0)
        return rc;
    if ((dir.attr & 0x10u) == 0u && !is_root)
        return -3;
    return scan_dir_cluster(fs, dir.first_cluster, cb, user);
}

int fat32_open(fat32_fs_t *fs, const char *path, fat32_file_t *file)
{
    if (!fs || !fs->mounted || !file)
        return -1;
    fat32_dirent_t ent;
    int is_root = 0;
    int rc = resolve_path(fs, path, &ent, &is_root);
    if (rc < 0)
        return rc;
    if (is_root || (ent.attr & 0x10u))
        return -3;
    file->first_cluster = ent.first_cluster;
    file->cur_cluster   = ent.first_cluster;
    file->size          = ent.size;
    file->pos           = 0u;
    return 0;
}

int fat32_read(fat32_fs_t *fs, fat32_file_t *file, void *dst, uint32_t len)
{
    if (!fs || !fs->mounted || !file)
        return -1;
    if (file->pos >= file->size)
        return 0;
    uint32_t rem = file->size - file->pos;
    if (len < rem)
        rem = len;

    uint8_t *out = (uint8_t *)dst;
    uint32_t clus_bytes = fs->sec_per_clus * 512u;
    uint32_t total = 0u;
    uint8_t sec[512];

    while (rem > 0u && !is_eoc(fs, file->cur_cluster)) {
        uint32_t in_clus = file->pos % clus_bytes;
        uint32_t sec_idx = in_clus / 512u;
        uint32_t sec_off = in_clus % 512u;
        uint32_t lba     = clus_to_lba(fs, file->cur_cluster) + sec_idx;

        if (fs->read_fn(fs->ctx, lba, 1u, sec) < 0)
            return -1;

        uint32_t take = 512u - sec_off;
        if (take > rem)
            take = rem;
        mem_copy(out + total, sec + sec_off, take);
        total     += take;
        rem       -= take;
        file->pos += take;

        if ((file->pos % clus_bytes) == 0u && file->pos < file->size)
            file->cur_cluster = next_cluster(fs, file->cur_cluster);
    }
    return (int)total;
}
