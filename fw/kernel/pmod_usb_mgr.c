// SPDX-License-Identifier: GPL-3.0-or-later
// USB FAT32 /pmods Storage, Persistent Enable/Disable Toggles & Exclusive Speaker Protocol Manager (M15)

#include "pmod_usb_mgr.h"

static void u_copy(char *dst, uint32_t max_len, const char *src)
{
    uint32_t i = 0u;
    if (!dst || max_len == 0u)
        return;
    while (src && src[i] && i + 1u < max_len) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static uint32_t u_strlen(const char *s)
{
    uint32_t n = 0u;
    while (s && s[n])
        n++;
    return n;
}

static char u_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int u_eq_ci(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *b) {
        if (u_lower(*a++) != u_lower(*b++))
            return 0;
    }
    return (*a == 0 && *b == 0);
}

static int u_ends_ci(const char *s, const char *sfx)
{
    uint32_t sl = u_strlen(s);
    uint32_t xl = u_strlen(sfx);
    if (xl > sl)
        return 0;
    for (uint32_t i = 0u; i < xl; i++) {
        if (u_lower(s[sl - xl + i]) != u_lower(sfx[i]))
            return 0;
    }
    return 1;
}

static void u_join_path(char *dst, uint32_t max_len, const char *dir, const char *name)
{
    uint32_t p = 0u;
    while (dir && *dir && p + 1u < max_len)
        dst[p++] = *dir++;
    if (p > 0u && dst[p - 1u] != '/' && p + 1u < max_len)
        dst[p++] = '/';
    while (name && *name && p + 1u < max_len)
        dst[p++] = *name++;
    dst[p] = 0;
}

static int valid_mod_name(const char *name)
{
    if (!name || !name[0] || u_strlen(name) >= 32u)
        return 0;
    if (u_eq_ci(name, ".") || u_eq_ci(name, ".."))
        return 0;
    for (uint32_t i = 0u; name[i]; i++) {
        if (name[i] == '/' || name[i] == '\\')
            return 0;
    }
    return 1;
}

static void strip_pmod_ext(const char *in, char *out, uint32_t max_len)
{
    u_copy(out, max_len, in);
    uint32_t l = u_strlen(out);
    if (l >= 5u && u_ends_ci(out, ".pmod"))
        out[l - 5u] = 0;
}

static pmod_usb_load_fn_t get_loader(const pmod_usb_ctx_t *ctx)
{
    return (ctx && ctx->load_fn) ? ctx->load_fn : pmod_load;
}

static void u_log2(const pmod_usb_ctx_t *ctx, const char *a, const char *b)
{
    if (ctx && ctx->log_fn) {
        ctx->log_fn(a);
        if (b)
            ctx->log_fn(b);
        ctx->log_fn("\n");
    }
}

static int file_exists_size(vfs_fs_t *fs, const char *path, uint32_t *size_out)
{
    vfs_file_t f;
    if (!fs || !fs->mounted || vfs_open(fs, path, &f) != 0)
        return 0;
    if (size_out)
        *size_out = f.size;
    (void)vfs_close(fs, &f);
    return 1;
}

static void unload_slot_by_name(pmod_usb_ctx_t *ctx, const char *name)
{
    if (!ctx || !ctx->mgr || !name)
        return;
    int sl = pmod_is_loaded(ctx->mgr, name);
    if (sl < 0)
        return;
    if (ctx->on_before_unload)
        ctx->on_before_unload(ctx->mgr->slots[sl].name);
    (void)pmod_unload(ctx->mgr, ctx->mgr->slots[sl].name);
}

static int read_usb_and_load(pmod_usb_ctx_t *ctx, const char *path, const char *mod_name)
{
    if (!ctx || !ctx->mgr || !ctx->fs || !ctx->fs->mounted || !ctx->stage_buf || ctx->stage_cap == 0u)
        return -1;
    vfs_file_t f;
    if (vfs_open(ctx->fs, path, &f) != 0)
        return -3;
    if (f.size == 0u || f.size > ctx->stage_cap) {
        (void)vfs_close(ctx->fs, &f);
        return -4;
    }

    uint32_t got = 0u;
    while (got < f.size) {
        int n = vfs_read(ctx->fs, &f, ctx->stage_buf + got, f.size - got);
        if (n <= 0)
            break;
        got += (uint32_t)n;
    }
    (void)vfs_close(ctx->fs, &f);
    if (got != f.size)
        return -5;

    return get_loader(ctx)(ctx->mgr, mod_name, ctx->stage_buf, got);
}

typedef struct {
    char     names[PMOD_USB_MAX_LIST][32];
    uint32_t sizes[PMOD_USB_MAX_LIST];
    uint32_t count;
} usb_mod_scan_t;

static int scan_pmods_cb(const vfs_dirent_t *ent, void *user)
{
    usb_mod_scan_t *sc = (usb_mod_scan_t *)user;
    if ((ent->attr & 0x10u) != 0u || !u_ends_ci(ent->name, ".pmod"))
        return 0;
    if (sc->count >= PMOD_USB_MAX_LIST || u_strlen(ent->name) >= 32u)
        return 0;
    u_copy(sc->names[sc->count], sizeof(sc->names[0]), ent->name);
    sc->sizes[sc->count] = ent->size;
    sc->count++;
    return 0;
}

static void unload_other_loaded_speakers(pmod_usb_ctx_t *ctx, const char *keep_name)
{
    for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
        if (!ctx->mgr->slots[i].active)
            continue;
        if (keep_name && u_eq_ci(ctx->mgr->slots[i].name, keep_name))
            continue;
        if (pmod_slot_is_speaker_proto(ctx->mgr, i)) {
            char nm[32];
            u_copy(nm, sizeof(nm), ctx->mgr->slots[i].name);
            if (ctx->on_before_unload)
                ctx->on_before_unload(nm);
            (void)pmod_unload(ctx->mgr, nm);
        }
    }
}

static void disable_other_enabled_speakers(pmod_usb_ctx_t *ctx, const char *keep_name)
{
    unload_other_loaded_speakers(ctx, keep_name);
    if (!ctx->fs || !ctx->fs->mounted)
        return;
    (void)vfs_mkdir(ctx->fs, PMOD_USB_DIR_DISABLED);
    usb_mod_scan_t sc;
    sc.count = 0u;
    if (vfs_list_dir(ctx->fs, PMOD_USB_DIR_ENABLED, scan_pmods_cb, &sc) < 0)
        return;
    for (uint32_t i = 0u; i < sc.count; i++) {
        if (keep_name && u_eq_ci(sc.names[i], keep_name))
            continue;
        if (!pmod_is_speaker_proto(sc.names[i]))
            continue;
        unload_slot_by_name(ctx, sc.names[i]);
        char src[96], dst[96];
        u_join_path(src, sizeof(src), PMOD_USB_DIR_ENABLED, sc.names[i]);
        u_join_path(dst, sizeof(dst), PMOD_USB_DIR_DISABLED, sc.names[i]);
        (void)vfs_move(ctx->fs, src, dst);
    }
}

int pmod_is_speaker_proto(const char *name_or_proto)
{
    if (!name_or_proto || !name_or_proto[0])
        return 0;
    char base[32];
    strip_pmod_ext(name_or_proto, base, sizeof(base));
    return (u_eq_ci(base, "slimproto") ||
            u_eq_ci(base, "snapcast") ||
            u_eq_ci(base, "sendspin") ||
            u_eq_ci(base, "mpd") ||
            u_eq_ci(base, "rtp_udp")) ? 1 : 0;
}

int pmod_slot_is_speaker_proto(const pmod_mgr_t *mgr, int slot_idx)
{
    if (!mgr || slot_idx < 0 || slot_idx >= (int)PMOD_MAX_SLOTS || !mgr->slots[slot_idx].active)
        return 0;
    if (pmod_is_speaker_proto(mgr->slots[slot_idx].name))
        return 1;
    for (int p = 0; p < (int)PMOD_MAX_PROTOS; p++) {
        const pmod_proto_entry_t *pe = &mgr->protos[p];
        if (pe->active && (int)pe->slot_idx == slot_idx && pe->ops && pe->ops->name &&
            pmod_is_speaker_proto(pe->ops->name))
            return 1;
    }
    return 0;
}

void pmod_usb_autoload(pmod_usb_ctx_t *ctx)
{
    if (!ctx || !ctx->mgr || !ctx->fs || !ctx->fs->mounted || !ctx->stage_buf)
        return;

    const char *dir = PMOD_USB_DIR_ENABLED;
    usb_mod_scan_t sc;
    sc.count = 0u;
    if (vfs_list_dir(ctx->fs, dir, scan_pmods_cb, &sc) < 0) {
        sc.count = 0u;
        dir = PMOD_USB_DIR_LEGACY;
        if (vfs_list_dir(ctx->fs, dir, scan_pmods_cb, &sc) < 0)
            return;
    }

    int have_speaker = 0;
    for (int i = 0; i < (int)PMOD_MAX_SLOTS; i++) {
        if (ctx->mgr->slots[i].active && pmod_slot_is_speaker_proto(ctx->mgr, i)) {
            have_speaker = 1;
            break;
        }
    }

    for (uint32_t i = 0u; i < sc.count; i++) {
        int is_spk = pmod_is_speaker_proto(sc.names[i]);
        if (is_spk && have_speaker) {
            u_log2(ctx, "PMOD SKIP ", sc.names[i]);
            continue;
        }
        char mpath[96];
        u_join_path(mpath, sizeof(mpath), dir, sc.names[i]);
        int sl = read_usb_and_load(ctx, mpath, sc.names[i]);
        u_log2(ctx, sl >= 0 ? "PMOD OK " : "PMOD ERR ", sc.names[i]);
        if (sl >= 0 && (is_spk || pmod_slot_is_speaker_proto(ctx->mgr, sl)))
            have_speaker = 1;
    }
}

static int find_item_idx(const pmod_usb_item_t *items, uint32_t count, const char *name)
{
    for (uint32_t i = 0u; i < count; i++) {
        if (u_eq_ci(items[i].name, name))
            return (int)i;
    }
    return -1;
}

static uint8_t classify_mod_kind(const pmod_mgr_t *mgr, int slot_idx, const char *name)
{
    if (pmod_is_speaker_proto(name) || (slot_idx >= 0 && pmod_slot_is_speaker_proto(mgr, slot_idx)))
        return PMOD_KIND_SPEAKER;

    if (mgr && slot_idx >= 0) {
        if (mgr->tls_active && (int)mgr->tls_slot_idx == slot_idx)
            return PMOD_KIND_SECURITY;
        for (int c = 0; c < (int)PMOD_MAX_CODECS; c++) {
            if (mgr->codecs[c].active && (int)mgr->codecs[c].slot_idx == slot_idx)
                return PMOD_KIND_CODEC;
        }
        for (int im = 0; im < (int)PMOD_MAX_IMAGES; im++) {
            if (mgr->images[im].active && (int)mgr->images[im].slot_idx == slot_idx)
                return PMOD_KIND_ARTWORK;
        }
        for (int p = 0; p < (int)PMOD_MAX_PROTOS; p++) {
            if (mgr->protos[p].active && (int)mgr->protos[p].slot_idx == slot_idx)
                return PMOD_KIND_STREAM;
        }
    }

    char base[32];
    strip_pmod_ext(name, base, sizeof(base));
    if (u_eq_ci(base, "tls"))
        return PMOD_KIND_SECURITY;
    if (u_eq_ci(base, "icecast"))
        return PMOD_KIND_STREAM;
    if (u_eq_ci(base, "flac") || u_eq_ci(base, "mp3") || u_eq_ci(base, "opus") ||
        u_eq_ci(base, "vorbis") || u_eq_ci(base, "maxmod") || u_eq_ci(base, "sample_codec"))
        return PMOD_KIND_CODEC;
    if (u_eq_ci(base, "jpeg") || u_eq_ci(base, "jpg") || u_eq_ci(base, "png") ||
        u_eq_ci(base, "webp") || u_eq_ci(base, "gif") || u_eq_ci(base, "bmp") || u_eq_ci(base, "qoi"))
        return PMOD_KIND_ARTWORK;
    return PMOD_KIND_OTHER;
}

static void fill_usb_item(const pmod_mgr_t *mgr, pmod_usb_item_t *it, const char *name,
                          int sl, uint8_t enabled, uint8_t on_usb, uint32_t size)
{
    u_copy(it->name, sizeof(it->name), name);
    it->loaded        = (sl >= 0) ? 1u : 0u;
    it->enabled       = enabled;
    it->on_usb        = on_usb;
    it->speaker_proto = (uint8_t)((pmod_is_speaker_proto(name) ||
                                   (sl >= 0 && pmod_slot_is_speaker_proto(mgr, sl))) ? 1u : 0u);
    it->kind          = classify_mod_kind(mgr, sl, name);
    it->size          = size;
}

uint32_t pmod_usb_list(pmod_usb_ctx_t *ctx, pmod_usb_item_t *out, uint32_t max_out)
{
    if (!ctx || !ctx->mgr || !out || max_out == 0u)
        return 0u;
    uint32_t count = 0u;

    if (ctx->fs && ctx->fs->mounted) {
        usb_mod_scan_t sc;
        sc.count = 0u;
        if (vfs_list_dir(ctx->fs, PMOD_USB_DIR_ENABLED, scan_pmods_cb, &sc) >= 0) {
            for (uint32_t i = 0u; i < sc.count && count < max_out; i++) {
                int sl = pmod_is_loaded(ctx->mgr, sc.names[i]);
                fill_usb_item(ctx->mgr, &out[count++], sc.names[i], sl, 1u, 1u, sc.sizes[i]);
            }
        }
        sc.count = 0u;
        if (vfs_list_dir(ctx->fs, PMOD_USB_DIR_DISABLED, scan_pmods_cb, &sc) >= 0) {
            for (uint32_t i = 0u; i < sc.count && count < max_out; i++) {
                if (find_item_idx(out, count, sc.names[i]) >= 0)
                    continue;
                int sl = pmod_is_loaded(ctx->mgr, sc.names[i]);
                fill_usb_item(ctx->mgr, &out[count++], sc.names[i], sl, 0u, 1u, sc.sizes[i]);
            }
        }
    }

    for (int i = 0; i < (int)PMOD_MAX_SLOTS && count < max_out; i++) {
        if (!ctx->mgr->slots[i].active)
            continue;
        if (find_item_idx(out, count, ctx->mgr->slots[i].name) >= 0)
            continue;
        fill_usb_item(ctx->mgr, &out[count++], ctx->mgr->slots[i].name,
                      i, 0u, 0u, ctx->mgr->slots[i].mem_size);
    }
    return count;
}

int pmod_usb_set_enabled(pmod_usb_ctx_t *ctx, const char *name, int enable)
{
    if (!ctx || !ctx->mgr || !ctx->fs || !ctx->fs->mounted || !valid_mod_name(name))
        return -1;
    if (vfs_mkdir(ctx->fs, PMOD_USB_DIR_ENABLED) < 0 ||
        vfs_mkdir(ctx->fs, PMOD_USB_DIR_DISABLED) < 0)
        return -2;

    char en_path[96], dis_path[96];
    u_join_path(en_path, sizeof(en_path), PMOD_USB_DIR_ENABLED, name);
    u_join_path(dis_path, sizeof(dis_path), PMOD_USB_DIR_DISABLED, name);

    if (!enable) {
        int was_loaded = (pmod_is_loaded(ctx->mgr, name) >= 0);
        int in_en      = file_exists_size(ctx->fs, en_path, 0);
        int in_dis     = file_exists_size(ctx->fs, dis_path, 0);
        if (!was_loaded && !in_en && !in_dis)
            return -3;
        unload_slot_by_name(ctx, name);
        if (in_en)
            return vfs_move(ctx->fs, en_path, dis_path);
        return 0;
    }

    int in_en  = file_exists_size(ctx->fs, en_path, 0);
    int in_dis = file_exists_size(ctx->fs, dis_path, 0);
    if (!in_en && !in_dis)
        return -3;

    int sl_cur = pmod_is_loaded(ctx->mgr, name);
    int is_spk = pmod_is_speaker_proto(name) || (sl_cur >= 0 && pmod_slot_is_speaker_proto(ctx->mgr, sl_cur));
    if (is_spk)
        disable_other_enabled_speakers(ctx, name);

    if (in_dis) {
        int mrc = vfs_move(ctx->fs, dis_path, en_path);
        if (mrc < 0)
            return mrc;
    }

    if (pmod_is_loaded(ctx->mgr, name) < 0) {
        int lrc = read_usb_and_load(ctx, en_path, name);
        if (lrc < 0)
            return lrc;
        if (!is_spk && pmod_slot_is_speaker_proto(ctx->mgr, lrc))
            disable_other_enabled_speakers(ctx, name);
    }
    return 0;
}

int pmod_usb_temp_load(pmod_usb_ctx_t *ctx, const char *name)
{
    if (!ctx || !ctx->mgr || !ctx->fs || !ctx->fs->mounted || !valid_mod_name(name))
        return -1;

    char en_path[96], dis_path[96];
    u_join_path(en_path, sizeof(en_path), PMOD_USB_DIR_ENABLED, name);
    u_join_path(dis_path, sizeof(dis_path), PMOD_USB_DIR_DISABLED, name);

    const char *src_path = 0;
    if (file_exists_size(ctx->fs, en_path, 0))
        src_path = en_path;
    else if (file_exists_size(ctx->fs, dis_path, 0))
        src_path = dis_path;
    else
        return -3;

    int is_spk = pmod_is_speaker_proto(name);
    if (is_spk)
        unload_other_loaded_speakers(ctx, name);

    int lrc = read_usb_and_load(ctx, src_path, name);
    if (lrc < 0)
        return lrc;
    if (!is_spk && pmod_slot_is_speaker_proto(ctx->mgr, lrc))
        unload_other_loaded_speakers(ctx, name);
    return 0;
}

int pmod_usb_temp_unload(pmod_usb_ctx_t *ctx, const char *name)
{
    if (!ctx || !ctx->mgr || !name || !name[0])
        return -1;
    int sl = pmod_is_loaded(ctx->mgr, name);
    if (sl < 0)
        return -2;
    unload_slot_by_name(ctx, name);
    return 0;
}

int pmod_usb_handle_upload(pmod_usb_ctx_t *ctx, const char *name, const uint8_t *data, uint32_t len)
{
    if (!ctx || !ctx->mgr || !name || !name[0] || !data || len == 0u)
        return -1;

    int persist = (ctx->fs && ctx->fs->mounted && valid_mod_name(name) && u_ends_ci(name, ".pmod"));
    int is_spk  = pmod_is_speaker_proto(name);
    if (is_spk) {
        if (persist)
            disable_other_enabled_speakers(ctx, name);
        else
            unload_other_loaded_speakers(ctx, name);
    }

    int sl = get_loader(ctx)(ctx->mgr, name, data, len);
    if (sl < 0)
        return sl;

    if (!is_spk && pmod_slot_is_speaker_proto(ctx->mgr, sl)) {
        if (persist)
            disable_other_enabled_speakers(ctx, name);
        else
            unload_other_loaded_speakers(ctx, name);
    }

    if (persist) {
        if (vfs_mkdir(ctx->fs, PMOD_USB_DIR_ENABLED) < 0)
            return -20;
        char en_path[96], dis_path[96];
        u_join_path(en_path, sizeof(en_path), PMOD_USB_DIR_ENABLED, name);
        u_join_path(dis_path, sizeof(dis_path), PMOD_USB_DIR_DISABLED, name);
        (void)vfs_delete_recursive(ctx->fs, dis_path);

        vfs_file_t f;
        if (vfs_create(ctx->fs, en_path, &f) < 0)
            return -21;
        uint32_t off = 0u;
        while (off < len) {
            uint32_t chunk = ((len - off) > 4096u) ? 4096u : (len - off);
            int w = vfs_write(ctx->fs, &f, data + off, chunk);
            if (w <= 0) {
                (void)vfs_close(ctx->fs, &f);
                (void)vfs_delete_recursive(ctx->fs, en_path);
                return -22;
            }
            off += (uint32_t)w;
        }
        if (vfs_close(ctx->fs, &f) < 0)
            return -23;
    }
    return sl;
}
