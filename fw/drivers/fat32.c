// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room FAT32 / FAT16 Filesystem with LFN & Recursive Delete Support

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

static void wr16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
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
    fs->num_fats         = (num_fat >= 2u) ? (uint8_t)num_fat : 1u;
    fs->root_dir_sectors = rdir_s;
    fs->fat_start_lba    = part_lba + rsvd;
    fs->first_data_lba   = part_lba + rsvd + num_fat * fat_sz + rdir_s;
    fs->total_clusters   = nclus;
    fs->alloc_hint       = 2u;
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

void fat32_set_write_fn(fat32_fs_t *fs, fat_write_sectors_fn_t write_fn)
{
    if (fs)
        fs->write_fn = write_fn;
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

typedef struct {
    uint32_t lba;
    uint8_t  idx;
} fat_slot_t;

typedef int (*fat32_slot_cb_t)(const fat32_dirent_t *ent,
                               const fat_slot_t *slots, uint8_t nslots,
                               void *user);

typedef struct {
    char       lfn[FAT_MAX_NAME];
    fat_slot_t slots[21];
    uint8_t    nslots;
    uint8_t    has_lfn;
    uint8_t    is_fat32;
} dir_scan_state_t;

static int scan_dir_sector(const fat32_fs_t *fs, uint32_t lba, const uint8_t sec[512],
                           dir_scan_state_t *st, fat32_slot_cb_t cb, void *user, int *eod)
{
    *eod = 0;
    for (uint32_t e = 0u; e < 16u; e++) {
        const uint8_t *de = sec + e * 32u;
        if (de[0] == 0x00u) {
            *eod = 1;
            return 0;
        }
        if (de[0] == 0xE5u) {
            st->has_lfn = 0u;
            st->nslots  = 0u;
            continue;
        }
        if (de[11] == 0x0Fu) {
            if (de[0] & 0x40u) {
                mem_zero(st->lfn, sizeof(st->lfn));
                st->nslots = 0u;
            }
            extract_lfn_part(de, st->lfn);
            if (st->nslots < 20u) {
                st->slots[st->nslots].lba = lba;
                st->slots[st->nslots].idx = (uint8_t)e;
                st->nslots++;
            }
            st->has_lfn = 1u;
            continue;
        }
        if (de[11] & 0x08u) {
            st->has_lfn = 0u;
            st->nslots  = 0u;
            continue;
        }

        fat32_dirent_t ent;
        if (st->has_lfn && st->lfn[0]) {
            mem_copy(ent.name, st->lfn, FAT_MAX_NAME);
            ent.name[FAT_MAX_NAME - 1u] = 0;
        } else {
            decode_sfn(de, ent.name);
        }
        ent.attr = de[11];
        ent.first_cluster = fs->is_fat32
            ? (((uint32_t)rd16le(de + 20) << 16) | rd16le(de + 26))
            : (uint32_t)rd16le(de + 26);
        ent.size = rd32le(de + 28);

        st->slots[st->nslots].lba = lba;
        st->slots[st->nslots].idx = (uint8_t)e;
        uint8_t total_slots = (uint8_t)(st->nslots + 1u);

        st->has_lfn = 0u;
        st->nslots  = 0u;

        int r = cb(&ent, st->slots, total_slots, user);
        if (r != 0)
            return r;
    }
    return 0;
}

static int scan_dir_slots(fat32_fs_t *fs, uint32_t dir_clus,
                          fat32_slot_cb_t cb, void *user)
{
    uint8_t sec[512];
    dir_scan_state_t st;
    mem_zero(&st, sizeof(st));
    st.is_fat32 = fs->is_fat32;

    if (dir_clus == 0u && !fs->is_fat32) {
        for (uint32_t s = 0u; s < fs->root_dir_sectors; s++) {
            uint32_t lba = fs->root_dir_lba + s;
            if (fs->read_fn(fs->ctx, lba, 1u, sec) < 0)
                return -1;
            int eod = 0;
            int r = scan_dir_sector(fs, lba, sec, &st, cb, user, &eod);
            if (r != 0 || eod)
                return r;
        }
        return 0;
    }

    uint32_t clus = (dir_clus == 0u) ? fs->root_clus : dir_clus;
    while (!is_eoc(fs, clus)) {
        uint32_t lba_base = clus_to_lba(fs, clus);
        for (uint32_t s = 0u; s < fs->sec_per_clus; s++) {
            uint32_t lba = lba_base + s;
            if (fs->read_fn(fs->ctx, lba, 1u, sec) < 0)
                return -1;
            int eod = 0;
            int r = scan_dir_sector(fs, lba, sec, &st, cb, user, &eod);
            if (r != 0 || eod)
                return r;
        }
        clus = next_cluster(fs, clus);
    }
    return 0;
}

typedef struct {
    fat32_dir_cb_t cb;
    void          *user;
} dir_wrap_ctx_t;

static int dir_wrap_cb(const fat32_dirent_t *ent, const fat_slot_t *slots, uint8_t nslots, void *user)
{
    (void)slots;
    (void)nslots;
    dir_wrap_ctx_t *wc = (dir_wrap_ctx_t *)user;
    return wc->cb(ent, wc->user);
}

static int scan_dir_cluster(fat32_fs_t *fs, uint32_t dir_clus,
                            fat32_dir_cb_t cb, void *user)
{
    dir_wrap_ctx_t wc = { cb, user };
    return scan_dir_slots(fs, dir_clus, dir_wrap_cb, &wc);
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
    file->dirent_lba    = 0u;
    file->dirent_idx    = 0u;
    file->writing       = 0u;
    file->sec_fill      = 0u;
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

static int flush_fat_sector(fat32_fs_t *fs, uint32_t fat_sec)
{
    uint32_t rel = fat_sec - fs->fat_start_lba;
    for (uint8_t f = 0u; f < fs->num_fats; f++) {
        if (fs->write_fn(fs->ctx, fs->fat_start_lba + (uint32_t)f * fs->fat_sz + rel, 1u, fs->fat_cache) < 0)
            return -1;
    }
    return 0;
}

static int free_cluster_chain(fat32_fs_t *fs, uint32_t first_clus)
{
    if (first_clus < 2u || is_eoc(fs, first_clus))
        return 0;

    uint32_t cur       = first_clus;
    uint32_t dirty_sec = 0xFFFFFFFFu;
    uint32_t max_steps = fs->total_clusters + 2u;

    while (!is_eoc(fs, cur) && cur >= 2u && max_steps-- > 0u) {
        uint32_t fat_off = fs->is_fat32 ? (cur * 4u) : (cur * 2u);
        uint32_t fat_sec = fs->fat_start_lba + (fat_off / 512u);
        uint32_t ent_off = fat_off % 512u;

        if (fs->fat_cache_lba != fat_sec) {
            if (dirty_sec != 0xFFFFFFFFu) {
                if (flush_fat_sector(fs, dirty_sec) < 0)
                    return -1;
                dirty_sec = 0xFFFFFFFFu;
            }
            if (fs->read_fn(fs->ctx, fat_sec, 1u, fs->fat_cache) < 0)
                return -1;
            fs->fat_cache_lba = fat_sec;
        }

        uint32_t nxt;
        if (fs->is_fat32) {
            uint32_t raw = rd32le(fs->fat_cache + ent_off);
            nxt = raw & 0x0FFFFFFFu;
            wr32le(fs->fat_cache + ent_off, raw & 0xF0000000u);
        } else {
            uint32_t raw = rd16le(fs->fat_cache + ent_off);
            nxt = (raw >= 0xFFF8u) ? 0x0FFFFFFFu : raw;
            wr16le(fs->fat_cache + ent_off, 0u);
        }
        dirty_sec = fat_sec;
        cur = nxt;
    }

    if (dirty_sec != 0xFFFFFFFFu) {
        if (flush_fat_sector(fs, dirty_sec) < 0)
            return -1;
    }
    return 0;
}

static int mark_slots_deleted(fat32_fs_t *fs, const fat_slot_t *slots, uint8_t nslots)
{
    uint32_t done_mask = 0u;
    uint8_t sec[512];
    for (uint8_t i = 0u; i < nslots; i++) {
        if (done_mask & (1u << i))
            continue;
        uint32_t target_lba = slots[i].lba;
        if (fs->read_fn(fs->ctx, target_lba, 1u, sec) < 0)
            return -1;
        for (uint8_t j = i; j < nslots; j++) {
            if (slots[j].lba == target_lba) {
                sec[(uint32_t)slots[j].idx * 32u] = 0xE5u;
                done_mask |= (1u << j);
            }
        }
        if (fs->write_fn(fs->ctx, target_lba, 1u, sec) < 0)
            return -1;
    }
    return 0;
}

typedef struct {
    const char     *want_name;
    uint32_t        want_clus;
    int             match_mode; // 0 = first non-dot child, 1 = by name, 2 = by clus
    fat32_dirent_t  ent;
    fat_slot_t      slots[21];
    uint8_t         nslots;
    int             found;
} slot_find_ctx_t;

static int slot_find_cb(const fat32_dirent_t *ent, const fat_slot_t *slots, uint8_t nslots, void *user)
{
    slot_find_ctx_t *sc = (slot_find_ctx_t *)user;
    if (str_eq_ci(ent->name, ".") || str_eq_ci(ent->name, ".."))
        return 0;
    int hit = 0;
    if (sc->match_mode == 0)
        hit = 1;
    else if (sc->match_mode == 1)
        hit = str_eq_ci(ent->name, sc->want_name);
    else if (sc->match_mode == 2)
        hit = ((ent->attr & 0x10u) != 0u && ent->first_cluster == sc->want_clus);

    if (hit) {
        sc->ent    = *ent;
        sc->nslots = nslots;
        for (uint8_t i = 0u; i < nslots && i < 21u; i++)
            sc->slots[i] = slots[i];
        sc->found = 1;
        return 1;
    }
    return 0;
}

static int find_slot_in_dir(fat32_fs_t *fs, uint32_t dir_clus, slot_find_ctx_t *sc)
{
    sc->found  = 0;
    sc->nslots = 0u;
    int rc = scan_dir_slots(fs, dir_clus, slot_find_cb, sc);
    if (rc < 0)
        return rc;
    return sc->found ? 1 : 0;
}

int fat32_delete_recursive(fat32_fs_t *fs, const char *path)
{
    if (!fs || !fs->mounted || !fs->write_fn || !path)
        return -1;

    const char *p = path;
    while (*p == '/') p++;
    if (*p == 0)
        return -2; // Refusing to delete root

    uint32_t parent_clus = fs->is_fat32 ? fs->root_clus : 0u;
    slot_find_ctx_t target;
    for (;;) {
        char comp[FAT_MAX_NAME];
        uint32_t n = 0u;
        while (*p && *p != '/' && n + 1u < FAT_MAX_NAME)
            comp[n++] = *p++;
        comp[n] = 0;
        while (*p == '/') p++;

        if (str_eq_ci(comp, ".") || str_eq_ci(comp, "..") || comp[0] == 0)
            return -2;

        mem_zero(&target, sizeof(target));
        target.want_name  = comp;
        target.match_mode = 1;
        int rc = find_slot_in_dir(fs, parent_clus, &target);
        if (rc < 0)
            return -1;
        if (rc == 0)
            return -3; // Not found

        if (*p == 0)
            break;
        if ((target.ent.attr & 0x10u) == 0u)
            return -4; // Non-dir intermediate path component
        parent_clus = target.ent.first_cluster;
    }

    // Fast path: deleting a single regular file (or cluster-less empty directory entry)
    if ((target.ent.attr & 0x10u) == 0u || target.ent.first_cluster < 2u) {
        if (mark_slots_deleted(fs, target.slots, target.nslots) < 0)
            return -5;
        return free_cluster_chain(fs, target.ent.first_cluster);
    }

    // Iterative DFS directory wipe (no C recursion to protect the 7 KB scratchpad stack)
    uint32_t dstack[20];
    int sp = 0;
    dstack[0] = target.ent.first_cluster;

    slot_find_ctx_t child;
    while (sp >= 0) {
        mem_zero(&child, sizeof(child));
        child.match_mode = 0;
        int r = find_slot_in_dir(fs, dstack[sp], &child);
        if (r < 0)
            return -1;
        if (r == 0) {
            // Current directory dstack[sp] is now empty
            if (sp == 0)
                break;
            uint32_t done_clus = dstack[sp];
            uint32_t up_clus   = dstack[sp - 1];
            mem_zero(&child, sizeof(child));
            child.match_mode = 2;
            child.want_clus  = done_clus;
            if (find_slot_in_dir(fs, up_clus, &child) <= 0)
                return -5;
            if (mark_slots_deleted(fs, child.slots, child.nslots) < 0)
                return -5;
            if (free_cluster_chain(fs, done_clus) < 0)
                return -5;
            sp--;
        } else if ((child.ent.attr & 0x10u) == 0u ||
                   child.ent.first_cluster < 2u ||
                   child.ent.first_cluster == dstack[sp]) {
            if (mark_slots_deleted(fs, child.slots, child.nslots) < 0)
                return -5;
            if ((child.ent.attr & 0x10u) == 0u) {
                if (free_cluster_chain(fs, child.ent.first_cluster) < 0)
                    return -5;
            }
        } else {
            if (sp + 1 >= (int)(sizeof(dstack) / sizeof(dstack[0])))
                return -6;
            dstack[++sp] = child.ent.first_cluster;
        }
    }

    if (mark_slots_deleted(fs, target.slots, target.nslots) < 0)
        return -5;
    return free_cluster_chain(fs, target.ent.first_cluster);
}

static int load_fat_sector(fat32_fs_t *fs, uint32_t fat_sec)
{
    if (fs->fat_cache_lba != fat_sec) {
        if (fs->read_fn(fs->ctx, fat_sec, 1u, fs->fat_cache) < 0)
            return -1;
        fs->fat_cache_lba = fat_sec;
    }
    return 0;
}

static int set_fat_entry(fat32_fs_t *fs, uint32_t clus, uint32_t val)
{
    uint32_t fat_off = fs->is_fat32 ? (clus * 4u) : (clus * 2u);
    uint32_t fat_sec = fs->fat_start_lba + (fat_off / 512u);
    uint32_t ent_off = fat_off % 512u;
    if (load_fat_sector(fs, fat_sec) < 0)
        return -1;
    if (fs->is_fat32) {
        uint32_t raw = rd32le(fs->fat_cache + ent_off);
        wr32le(fs->fat_cache + ent_off, (raw & 0xF0000000u) | (val & 0x0FFFFFFFu));
    } else {
        wr16le(fs->fat_cache + ent_off, (uint16_t)(val & 0xFFFFu));
    }
    return flush_fat_sector(fs, fat_sec);
}

static uint32_t alloc_cluster(fat32_fs_t *fs)
{
    uint32_t limit = fs->total_clusters + 2u;
    if (limit <= 2u)
        return 0u;
    uint32_t cur = (fs->alloc_hint >= 2u && fs->alloc_hint < limit) ? fs->alloc_hint : 2u;
    for (uint32_t n = 0u; n < fs->total_clusters; n++) {
        uint32_t fat_off = fs->is_fat32 ? (cur * 4u) : (cur * 2u);
        uint32_t fat_sec = fs->fat_start_lba + (fat_off / 512u);
        uint32_t ent_off = fat_off % 512u;
        if (load_fat_sector(fs, fat_sec) < 0)
            return 0u;
        uint32_t val = fs->is_fat32
            ? (rd32le(fs->fat_cache + ent_off) & 0x0FFFFFFFu)
            : (uint32_t)rd16le(fs->fat_cache + ent_off);
        if (val == 0u) {
            uint32_t eoc = fs->is_fat32 ? 0x0FFFFFFFu : 0xFFFFu;
            if (set_fat_entry(fs, cur, eoc) < 0)
                return 0u;
            fs->alloc_hint = (cur + 1u < limit) ? (cur + 1u) : 2u;
            return cur;
        }
        cur++;
        if (cur >= limit)
            cur = 2u;
    }
    return 0u;
}

static int zero_cluster(fat32_fs_t *fs, uint32_t clus)
{
    static uint8_t z[4096];
    uint32_t lba = clus_to_lba(fs, clus);
    uint32_t s = 0u;
    while (s < fs->sec_per_clus) {
        uint32_t rem = fs->sec_per_clus - s;
        uint32_t chunk = (rem > 8u) ? 8u : rem;
        if (fs->write_fn(fs->ctx, lba + s, chunk, z) < 0)
            return -1;
        s += chunk;
    }
    return 0;
}

static int update_dirent(fat32_fs_t *fs, const fat32_file_t *file)
{
    if (!file->dirent_lba)
        return -1;
    uint8_t sec[512];
    if (fs->read_fn(fs->ctx, file->dirent_lba, 1u, sec) < 0)
        return -1;
    uint8_t *de = sec + (uint32_t)file->dirent_idx * 32u;
    wr16le(de + 20, fs->is_fat32 ? (uint16_t)(file->first_cluster >> 16) : 0u);
    wr16le(de + 26, (uint16_t)(file->first_cluster & 0xFFFFu));
    wr32le(de + 28, file->size);
    return fs->write_fn(fs->ctx, file->dirent_lba, 1u, sec);
}

static uint8_t sfn_checksum(const uint8_t sfn[11])
{
    uint8_t s = 0u;
    for (int i = 0; i < 11; i++)
        s = (uint8_t)(((s & 1u) << 7) + (s >> 1) + sfn[i]);
    return s;
}

static char upper_sfn_ch(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
        return c;
    return '_';
}

typedef struct {
    const uint8_t *sfn;
    int            found;
} sfn_dup_ctx_t;

static int sfn_dup_cb(const uint8_t de[32], void *user)
{
    sfn_dup_ctx_t *dc = (sfn_dup_ctx_t *)user;
    for (int i = 0; i < 11; i++) {
        if (de[i] != dc->sfn[i])
            return 0;
    }
    dc->found = 1;
    return 1;
}

static int scan_raw_sfn(fat32_fs_t *fs, uint32_t dir_clus, int (*cb)(const uint8_t[32], void *), void *user)
{
    uint8_t sec[512];
    if (dir_clus == 0u && !fs->is_fat32) {
        for (uint32_t s = 0u; s < fs->root_dir_sectors; s++) {
            if (fs->read_fn(fs->ctx, fs->root_dir_lba + s, 1u, sec) < 0) return -1;
            for (uint32_t e = 0u; e < 16u; e++) {
                const uint8_t *de = sec + e * 32u;
                if (de[0] == 0x00u) return 0;
                if (de[0] == 0xE5u || de[11] == 0x0Fu || (de[11] & 0x08u)) continue;
                int r = cb(de, user);
                if (r != 0) return r;
            }
        }
        return 0;
    }
    uint32_t clus = (dir_clus == 0u) ? fs->root_clus : dir_clus;
    while (!is_eoc(fs, clus)) {
        uint32_t lba_base = clus_to_lba(fs, clus);
        for (uint32_t s = 0u; s < fs->sec_per_clus; s++) {
            if (fs->read_fn(fs->ctx, lba_base + s, 1u, sec) < 0) return -1;
            for (uint32_t e = 0u; e < 16u; e++) {
                const uint8_t *de = sec + e * 32u;
                if (de[0] == 0x00u) return 0;
                if (de[0] == 0xE5u || de[11] == 0x0Fu || (de[11] & 0x08u)) continue;
                int r = cb(de, user);
                if (r != 0) return r;
            }
        }
        clus = next_cluster(fs, clus);
    }
    return 0;
}

static void generate_unique_sfn(fat32_fs_t *fs, uint32_t parent_clus, const char *name, uint8_t sfn[11])
{
    const char *dot = 0;
    for (const char *p = name; *p; p++) {
        if (*p == '.') dot = p;
    }
    if (dot == name) dot = 0;

    uint8_t base[6];
    int blen = 0;
    for (const char *p = name; *p && (!dot || p < dot) && blen < 6; p++) {
        if (*p == ' ' || *p == '.') continue;
        base[blen++] = (uint8_t)upper_sfn_ch(*p);
    }
    if (blen == 0) { base[0] = 'F'; base[1] = 'I'; base[2] = 'L'; blen = 3; }

    uint8_t ext[3] = {' ', ' ', ' '};
    if (dot) {
        int el = 0;
        for (const char *p = dot + 1; *p && el < 3; p++) {
            if (*p == ' ') continue;
            ext[el++] = (uint8_t)upper_sfn_ch(*p);
        }
    }

    for (uint32_t idx = 1u; idx <= 99u; idx++) {
        for (int i = 0; i < 8; i++) sfn[i] = ' ';
        for (int i = 0; i < 3; i++) sfn[8 + i] = ext[i];
        int maxb = (idx >= 10u) ? 5 : 6;
        int bi = (blen < maxb) ? blen : maxb;
        for (int i = 0; i < bi; i++) sfn[i] = base[i];
        sfn[bi++] = '~';
        if (idx >= 10u) sfn[bi++] = (uint8_t)('0' + (idx / 10u));
        sfn[bi] = (uint8_t)('0' + (idx % 10u));

        sfn_dup_ctx_t dc = { sfn, 0 };
        if (scan_raw_sfn(fs, parent_clus, sfn_dup_cb, &dc) >= 0 && !dc.found)
            return;
    }
}

static void format_lfn_entry(uint8_t de[32], const char *name, uint32_t name_len,
                             uint8_t seq, int is_last, uint8_t cksum)
{
    static const uint8_t off[13] = {
        1u, 3u, 5u, 7u, 9u, 14u, 16u, 18u, 20u, 22u, 24u, 28u, 30u
    };
    mem_zero(de, 32u);
    de[0]  = (uint8_t)(seq | (is_last ? 0x40u : 0x00u));
    de[11] = 0x0Fu;
    de[13] = cksum;
    uint32_t base = ((uint32_t)seq - 1u) * 13u;
    for (uint32_t i = 0u; i < 13u; i++) {
        uint32_t pos = base + i;
        uint16_t uc;
        if (pos < name_len)      uc = (uint16_t)(uint8_t)name[pos];
        else if (pos == name_len) uc = 0x0000u;
        else                      uc = 0xFFFFu;
        wr16le(de + off[i], uc);
    }
}

static int alloc_dir_slots(fat32_fs_t *fs, uint32_t dir_clus, uint8_t need, fat_slot_t *out)
{
    uint8_t sec[512];
    uint8_t run = 0u;
    uint32_t last_clus = dir_clus;

    if (dir_clus == 0u && !fs->is_fat32) {
        for (uint32_t s = 0u; s < fs->root_dir_sectors; s++) {
            uint32_t lba = fs->root_dir_lba + s;
            if (fs->read_fn(fs->ctx, lba, 1u, sec) < 0) return -1;
            for (uint32_t e = 0u; e < 16u; e++) {
                uint8_t tag = sec[e * 32u];
                if (tag == 0x00u || tag == 0xE5u) {
                    out[run].lba = lba;
                    out[run].idx = (uint8_t)e;
                    if (++run == need)
                        return 0;
                } else {
                    run = 0u;
                }
            }
        }
        return -1;
    }

    uint32_t clus = (dir_clus == 0u) ? fs->root_clus : dir_clus;
    while (!is_eoc(fs, clus)) {
        last_clus = clus;
        uint32_t lba_base = clus_to_lba(fs, clus);
        for (uint32_t s = 0u; s < fs->sec_per_clus; s++) {
            uint32_t lba = lba_base + s;
            if (fs->read_fn(fs->ctx, lba, 1u, sec) < 0) return -1;
            for (uint32_t e = 0u; e < 16u; e++) {
                uint8_t tag = sec[e * 32u];
                if (tag == 0x00u || tag == 0xE5u) {
                    out[run].lba = lba;
                    out[run].idx = (uint8_t)e;
                    if (++run == need)
                        return 0;
                } else {
                    run = 0u;
                }
            }
        }
        clus = next_cluster(fs, clus);
    }

    // Grow cluster-backed directory by 1 zeroed cluster
    if (last_clus < 2u)
        return -1;
    uint32_t nc = alloc_cluster(fs);
    if (nc == 0u || zero_cluster(fs, nc) < 0 || set_fat_entry(fs, last_clus, nc) < 0)
        return -1;
    uint32_t nlba = clus_to_lba(fs, nc);
    for (uint32_t e = 0u; e < 16u && run < need; e++) {
        out[run].lba = nlba;
        out[run].idx = (uint8_t)e;
        run++;
    }
    return (run == need) ? 0 : -1;
}

static int write_dir_entries(fat32_fs_t *fs, const fat_slot_t *slots, uint8_t n_lfn,
                             const char *name, uint32_t name_len, const uint8_t sfn[11],
                             uint8_t attr, uint32_t first_clus, uint32_t size)
{
    uint8_t need = (uint8_t)(n_lfn + 1u);
    uint8_t cksum = sfn_checksum(sfn);
    uint32_t done_mask = 0u;
    uint8_t sec[512];

    for (uint8_t i = 0u; i < need; i++) {
        if (done_mask & (1u << i))
            continue;
        uint32_t lba = slots[i].lba;
        if (fs->read_fn(fs->ctx, lba, 1u, sec) < 0)
            return -1;
        for (uint8_t j = i; j < need; j++) {
            if (slots[j].lba != lba)
                continue;
            uint8_t *de = sec + (uint32_t)slots[j].idx * 32u;
            if (j < n_lfn) {
                uint8_t seq = (uint8_t)(n_lfn - j);
                format_lfn_entry(de, name, name_len, seq, (j == 0u), cksum);
            } else {
                mem_zero(de, 32u);
                mem_copy(de, sfn, 11u);
                de[11] = attr;
                wr16le(de + 20, fs->is_fat32 ? (uint16_t)(first_clus >> 16) : 0u);
                wr16le(de + 26, (uint16_t)(first_clus & 0xFFFFu));
                wr32le(de + 28, size);
            }
            done_mask |= (1u << j);
        }
        if (fs->write_fn(fs->ctx, lba, 1u, sec) < 0)
            return -1;
    }
    return 0;
}

static int walk_parent_and_leaf(fat32_fs_t *fs, const char *path,
                                uint32_t *parent_clus_out, char fname[FAT_MAX_NAME])
{
    const char *p = path;
    while (*p == '/') p++;
    if (*p == 0)
        return -2;

    uint32_t parent_clus = fs->is_fat32 ? fs->root_clus : 0u;
    for (;;) {
        uint32_t n = 0u;
        while (*p && *p != '/' && n + 1u < FAT_MAX_NAME)
            fname[n++] = *p++;
        fname[n] = 0;
        while (*p == '/') p++;
        if (fname[0] == 0 || str_eq_ci(fname, ".") || str_eq_ci(fname, ".."))
            return -2;
        if (*p == 0) {
            *parent_clus_out = parent_clus;
            return 0;
        }
        slot_find_ctx_t hit;
        mem_zero(&hit, sizeof(hit));
        hit.want_name  = fname;
        hit.match_mode = 1;
        int rc = find_slot_in_dir(fs, parent_clus, &hit);
        if (rc < 0)
            return -1;
        if (rc == 0 || (hit.ent.attr & 0x10u) == 0u)
            return -3;
        parent_clus = hit.ent.first_cluster;
    }
}

static int alloc_and_write_dirent(fat32_fs_t *fs, uint32_t parent_clus, const char *fname,
                                  uint8_t attr, uint32_t first_clus, uint32_t size,
                                  fat_slot_t *sfn_slot_out)
{
    uint32_t flen = 0u;
    while (fname[flen]) flen++;
    uint8_t n_lfn = (uint8_t)((flen + 12u) / 13u);
    if (n_lfn == 0u) n_lfn = 1u;
    if (n_lfn > 20u) return -2;

    uint8_t sfn[11];
    generate_unique_sfn(fs, parent_clus, fname, sfn);

    fat_slot_t slots[21];
    if (alloc_dir_slots(fs, parent_clus, (uint8_t)(n_lfn + 1u), slots) < 0)
        return -6;
    if (write_dir_entries(fs, slots, n_lfn, fname, flen, sfn, attr, first_clus, size) < 0)
        return -6;
    if (sfn_slot_out)
        *sfn_slot_out = slots[n_lfn];
    return 0;
}

int fat32_create(fat32_fs_t *fs, const char *path, fat32_file_t *file)
{
    if (!fs || !fs->mounted || !fs->write_fn || !path || !file)
        return -1;

    uint32_t parent_clus = 0u;
    char fname[FAT_MAX_NAME];
    int wrc = walk_parent_and_leaf(fs, path, &parent_clus, fname);
    if (wrc < 0)
        return wrc;

    slot_find_ctx_t hit;
    mem_zero(&hit, sizeof(hit));
    hit.want_name  = fname;
    hit.match_mode = 1;
    int rc = find_slot_in_dir(fs, parent_clus, &hit);
    if (rc < 0)
        return -1;
    if (rc > 0) {
        if (hit.ent.attr & 0x10u)
            return -4; // Path is an existing directory
        if (fat32_delete_recursive(fs, path) < 0)
            return -5;
    }

    fat_slot_t sfn_slot;
    int crc = alloc_and_write_dirent(fs, parent_clus, fname, 0x20u, 0u, 0u, &sfn_slot);
    if (crc < 0)
        return crc;

    mem_zero(file, sizeof(*file));
    file->dirent_lba = sfn_slot.lba;
    file->dirent_idx = sfn_slot.idx;
    file->writing    = 1u;
    return 0;
}

int fat32_mkdir(fat32_fs_t *fs, const char *path)
{
    if (!fs || !fs->mounted || !fs->write_fn || !path)
        return -1;

    const char *p = path;
    while (*p == '/') p++;
    if (*p == 0)
        return 0;

    uint32_t parent_clus = fs->is_fat32 ? fs->root_clus : 0u;
    for (;;) {
        char comp[FAT_MAX_NAME];
        uint32_t n = 0u;
        while (*p && *p != '/' && n + 1u < FAT_MAX_NAME)
            comp[n++] = *p++;
        comp[n] = 0;
        while (*p == '/') p++;
        if (comp[0] == 0 || str_eq_ci(comp, ".") || str_eq_ci(comp, ".."))
            return -2;

        slot_find_ctx_t hit;
        mem_zero(&hit, sizeof(hit));
        hit.want_name  = comp;
        hit.match_mode = 1;
        int rc = find_slot_in_dir(fs, parent_clus, &hit);
        if (rc < 0)
            return -1;
        if (rc > 0) {
            if ((hit.ent.attr & 0x10u) == 0u)
                return -4; // Existing regular file blocks directory creation
            parent_clus = hit.ent.first_cluster;
            if (*p == 0)
                return 0;
            continue;
        }

        uint32_t dir_c = alloc_cluster(fs);
        if (dir_c == 0u)
            return -6;
        if (zero_cluster(fs, dir_c) < 0) {
            (void)free_cluster_chain(fs, dir_c);
            return -6;
        }

        uint8_t sec[512];
        mem_zero(sec, sizeof(sec));
        mem_copy(sec + 0,  ".          ", 11u);
        sec[11] = 0x10u;
        wr16le(sec + 20, fs->is_fat32 ? (uint16_t)(dir_c >> 16) : 0u);
        wr16le(sec + 26, (uint16_t)(dir_c & 0xFFFFu));

        uint32_t dotdot_c = (parent_clus == (fs->is_fat32 ? fs->root_clus : 0u)) ? 0u : parent_clus;
        mem_copy(sec + 32, "..         ", 11u);
        sec[32 + 11] = 0x10u;
        wr16le(sec + 32 + 20, fs->is_fat32 ? (uint16_t)(dotdot_c >> 16) : 0u);
        wr16le(sec + 32 + 26, (uint16_t)(dotdot_c & 0xFFFFu));

        if (fs->write_fn(fs->ctx, clus_to_lba(fs, dir_c), 1u, sec) < 0 ||
            alloc_and_write_dirent(fs, parent_clus, comp, 0x10u, dir_c, 0u, 0) < 0) {
            (void)free_cluster_chain(fs, dir_c);
            return -6;
        }

        parent_clus = dir_c;
        if (*p == 0)
            return 0;
    }
}

int fat32_move(fat32_fs_t *fs, const char *src_path, const char *dst_path)
{
    if (!fs || !fs->mounted || !fs->write_fn || !src_path || !dst_path)
        return -1;

    uint32_t src_parent = 0u, dst_parent = 0u;
    char src_name[FAT_MAX_NAME], dst_name[FAT_MAX_NAME];
    int wsrc = walk_parent_and_leaf(fs, src_path, &src_parent, src_name);
    if (wsrc < 0)
        return wsrc;
    int wdst = walk_parent_and_leaf(fs, dst_path, &dst_parent, dst_name);
    if (wdst < 0)
        return wdst;

    if (src_parent == dst_parent && str_eq_ci(src_name, dst_name))
        return 0;

    slot_find_ctx_t src_hit;
    mem_zero(&src_hit, sizeof(src_hit));
    src_hit.want_name  = src_name;
    src_hit.match_mode = 1;
    int rc = find_slot_in_dir(fs, src_parent, &src_hit);
    if (rc < 0)
        return -1;
    if (rc == 0)
        return -3;
    if (src_hit.ent.attr & 0x10u)
        return -4; // Regular files only

    slot_find_ctx_t dst_hit;
    mem_zero(&dst_hit, sizeof(dst_hit));
    dst_hit.want_name  = dst_name;
    dst_hit.match_mode = 1;
    rc = find_slot_in_dir(fs, dst_parent, &dst_hit);
    if (rc < 0)
        return -1;
    if (rc > 0) {
        if (dst_hit.ent.attr & 0x10u)
            return -4;
        if (fat32_delete_recursive(fs, dst_path) < 0)
            return -5;
    }

    int crc = alloc_and_write_dirent(fs, dst_parent, dst_name,
                                     src_hit.ent.attr, src_hit.ent.first_cluster,
                                     src_hit.ent.size, 0);
    if (crc < 0)
        return crc;

    if (mark_slots_deleted(fs, src_hit.slots, src_hit.nslots) < 0)
        return -5;
    return 0;
}

static int ensure_write_cluster(fat32_fs_t *fs, fat32_file_t *file, uint32_t sec_idx)
{
    if (file->first_cluster == 0u) {
        uint32_t c = alloc_cluster(fs);
        if (c == 0u)
            return -1;
        file->first_cluster = c;
        file->cur_cluster   = c;
        if (update_dirent(fs, file) < 0)
            return -1;
    } else if (sec_idx == 0u && file->pos > 0u) {
        uint32_t nc = alloc_cluster(fs);
        if (nc == 0u || set_fat_entry(fs, file->cur_cluster, nc) < 0)
            return -1;
        file->cur_cluster = nc;
    }
    return 0;
}

static int flush_write_sector(fat32_fs_t *fs, fat32_file_t *file, uint32_t valid_bytes)
{
    if (valid_bytes < 512u)
        mem_zero(file->sec_buf + valid_bytes, 512u - valid_bytes);
    uint32_t sec_idx = (file->pos / 512u) % fs->sec_per_clus;
    if (ensure_write_cluster(fs, file, sec_idx) < 0)
        return -1;
    uint32_t lba = clus_to_lba(fs, file->cur_cluster) + sec_idx;
    if (fs->write_fn(fs->ctx, lba, 1u, file->sec_buf) < 0)
        return -1;
    file->pos     += valid_bytes;
    file->sec_fill = 0u;
    return 0;
}

int fat32_write(fat32_fs_t *fs, fat32_file_t *file, const void *src, uint32_t len)
{
    if (!fs || !fs->mounted || !fs->write_fn || !file || !file->writing)
        return -1;
    const uint8_t *in = (const uint8_t *)src;
    uint32_t written = 0u;
    while (written < len) {
        if (file->sec_fill == 0u && (len - written) >= 512u) {
            uint32_t sec_idx = (file->pos / 512u) % fs->sec_per_clus;
            if (ensure_write_cluster(fs, file, sec_idx) < 0)
                return -1;
            uint32_t rem_clus = fs->sec_per_clus - sec_idx;
            uint32_t n_secs   = (len - written) / 512u;
            if (n_secs > rem_clus)
                n_secs = rem_clus;
            if (n_secs > 8u)
                n_secs = 8u;
            uint32_t lba = clus_to_lba(fs, file->cur_cluster) + sec_idx;
            if (fs->write_fn(fs->ctx, lba, n_secs, in + written) < 0)
                return -1;
            uint32_t bytes = n_secs * 512u;
            file->pos  += bytes;
            file->size += bytes;
            written    += bytes;
            continue;
        }
        uint32_t room = 512u - file->sec_fill;
        uint32_t take = ((len - written) < room) ? (len - written) : room;
        mem_copy(file->sec_buf + file->sec_fill, in + written, take);
        file->sec_fill += (uint16_t)take;
        file->size     += take;
        written        += take;
        if (file->sec_fill == 512u) {
            if (flush_write_sector(fs, file, 512u) < 0)
                return -1;
        }
    }
    return (int)written;
}

int fat32_close(fat32_fs_t *fs, fat32_file_t *file)
{
    if (!fs || !file)
        return -1;
    if (!file->writing)
        return 0;
    if (file->sec_fill > 0u) {
        if (flush_write_sector(fs, file, file->sec_fill) < 0)
            return -1;
    }
    int rc = update_dirent(fs, file);
    file->writing = 0u;
    return rc;
}
