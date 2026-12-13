// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Persistent Extended M3U Playlist Storage & Sequencer Engine

#include "playlist.h"

static char pl_low(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static uint32_t pl_slen(const char *s)
{
    uint32_t n = 0u;
    if (!s) return 0u;
    while (s[n]) n++;
    return n;
}

static void pl_scpy(char *dst, uint32_t cap, const char *src)
{
    if (!dst || cap == 0u) return;
    if (!src) src = "";
    uint32_t i = 0u;
    while (src[i] && i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void pl_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0u; i < n; i++) b[i] = 0u;
}

static int pl_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (pl_low(*a++) != pl_low(*b++))
            return 0;
    }
    return (*a == 0 && *b == 0);
}

static int pl_cmp_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = pl_low(*a++);
        char cb = pl_low(*b++);
        if (ca != cb)
            return (ca < cb) ? -1 : 1;
    }
    if (*a == 0 && *b == 0) return 0;
    return (*a == 0) ? -1 : 1;
}

static int pl_starts_ci(const char *s, const char *pfx)
{
    while (*pfx) {
        if (pl_low(*s++) != pl_low(*pfx++))
            return 0;
    }
    return 1;
}

static int pl_ends_ci(const char *s, const char *sfx)
{
    uint32_t ls = pl_slen(s);
    uint32_t lx = pl_slen(sfx);
    if (ls < lx) return 0;
    return pl_eq_ci(s + ls - lx, sfx);
}

static int pl_is_ws(char c)
{
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

static int pl_is_http(const char *uri)
{
    return uri && (pl_starts_ci(uri, "http://") || pl_starts_ci(uri, "https://"));
}

static uint32_t pl_next_rng(pl_mgr_t *mgr, uint32_t seed)
{
    uint32_t x = mgr->rng_state ^ seed;
    if (x == 0u) x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (x == 0u) x = 0x12345678u;
    mgr->rng_state = x;
    return x;
}

int pl_sanitize_name(const char *raw, char *out, uint32_t cap)
{
    if (!raw || !out || cap < 2u)
        return -1;

    while (*raw && pl_is_ws(*raw)) raw++;
    uint32_t len = pl_slen(raw);
    while (len > 0u && pl_is_ws(raw[len - 1u])) len--;

    if (len >= 5u && pl_low(raw[len - 5u]) == '.' && pl_low(raw[len - 4u]) == 'm' &&
        raw[len - 3u] == '3' && pl_low(raw[len - 2u]) == 'u' && raw[len - 1u] == '8') {
        len -= 5u;
    } else if (len >= 4u && raw[len - 4u] == '.' && pl_low(raw[len - 3u]) == 'm' &&
               raw[len - 2u] == '3' && pl_low(raw[len - 1u]) == 'u') {
        len -= 4u;
    }
    while (len > 0u && pl_is_ws(raw[len - 1u])) len--;

    if (len == 0u || len >= cap)
        return -1;
    if (raw[0] == '.' || raw[len - 1u] == '.')
        return -1;

    for (uint32_t i = 0u; i < len; i++) {
        uint8_t c = (uint8_t)raw[i];
        if (c < 0x20u || c == 0x7Fu)
            return -1;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|')
            return -1;
        if (i + 1u < len && c == '.' && raw[i + 1u] == '.')
            return -1;
        out[i] = (char)c;
    }
    out[len] = 0;

    if (pl_eq_ci(out, ".") || pl_eq_ci(out, ".."))
        return -1;
    return 0;
}

int pl_build_path(const char *name, char *out, uint32_t cap)
{
    char clean[PLAYLIST_NAME_MAX];
    if (pl_sanitize_name(name, clean, sizeof(clean)) != 0)
        return -1;
    uint32_t dl = pl_slen(PLAYLIST_DIR);
    uint32_t nl = pl_slen(clean);
    if (dl + 1u + nl + 4u + 1u > cap)
        return -1;
    uint32_t p = 0u;
    for (uint32_t i = 0u; i < dl; i++) out[p++] = PLAYLIST_DIR[i];
    out[p++] = '/';
    for (uint32_t i = 0u; i < nl; i++) out[p++] = clean[i];
    out[p++] = '.'; out[p++] = 'm'; out[p++] = '3'; out[p++] = 'u';
    out[p] = 0;
    return 0;
}

int pl_is_valid_uri(const char *uri)
{
    if (!uri || uri[0] == 0)
        return 0;
    uint32_t len = pl_slen(uri);
    if (len >= PLAYLIST_URI_MAX)
        return 0;

    if (pl_is_http(uri)) {
        const char *h = pl_starts_ci(uri, "https://") ? (uri + 8) : (uri + 7);
        if (*h == 0 || *h == '/' || *h == ':' || *h == '@')
            return 0;
        for (uint32_t i = 0u; i < len; i++) {
            uint8_t c = (uint8_t)uri[i];
            if (c <= 0x20u || c == 0x7Fu)
                return 0;
        }
        return 1;
    }

    if (uri[0] != '/' || uri[1] == 0)
        return 0;

    uint32_t seg_start = 1u;
    for (uint32_t i = 1u; i <= len; i++) {
        uint8_t c = (uint8_t)uri[i];
        if (i < len) {
            if (c < 0x20u || c == 0x7Fu || c == '\\')
                return 0;
        }
        if (i == len || c == '/') {
            uint32_t sl = i - seg_start;
            if (sl == 2u && uri[seg_start] == '.' && uri[seg_start + 1u] == '.')
                return 0;
            if (sl == 1u && uri[seg_start] == '.')
                return 0;
            seg_start = i + 1u;
        }
    }
    return 1;
}

static void pl_clean_title(const char *in, char *out, uint32_t cap)
{
    if (!out || cap == 0u) return;
    if (!in) { out[0] = 0; return; }
    while (*in && pl_is_ws(*in)) in++;
    uint32_t len = pl_slen(in);
    while (len > 0u && pl_is_ws(in[len - 1u])) len--;
    uint32_t o = 0u;
    for (uint32_t i = 0u; i < len && o + 1u < cap; i++) {
        uint8_t c = (uint8_t)in[i];
        if (c == '\r' || c == '\n' || c < 0x20u || c == 0x7Fu)
            c = ' ';
        out[o++] = (char)c;
    }
    while (o > 0u && out[o - 1u] == ' ') o--;
    out[o] = 0;
}

int pl_parse_m3u(const uint8_t *data, uint32_t len, pl_doc_t *doc)
{
    if (!doc) return -1;
    doc->count = 0u;
    if (!data || len == 0u) return 0;

    uint32_t pos = 0u;
    if (len >= 3u && data[0] == 0xEFu && data[1] == 0xBBu && data[2] == 0xBFu)
        pos = 3u;

    char pending_title[PLAYLIST_TITLE_MAX];
    pending_title[0] = 0;

    while (pos < len) {
        uint32_t ls = pos;
        while (pos < len && data[pos] != '\n' && data[pos] != '\r')
            pos++;
        uint32_t le = pos;
        while (pos < len && (data[pos] == '\r' || data[pos] == '\n'))
            pos++;

        while (ls < le && (data[ls] == ' ' || data[ls] == '\t')) ls++;
        while (le > ls && (data[le - 1u] == ' ' || data[le - 1u] == '\t')) le--;
        if (ls >= le)
            continue;

        if (data[ls] == '#') {
            if (le - ls >= 8u && pl_starts_ci((const char *)(data + ls), "#EXTINF:")) {
                uint32_t comma = ls + 8u;
                while (comma < le && data[comma] != ',')
                    comma++;
                if (comma + 1u < le) {
                    char tmp[PLAYLIST_TITLE_MAX];
                    uint32_t tl = le - (comma + 1u);
                    if (tl >= sizeof(tmp)) tl = sizeof(tmp) - 1u;
                    for (uint32_t k = 0u; k < tl; k++)
                        tmp[k] = (char)data[comma + 1u + k];
                    tmp[tl] = 0;
                    pl_clean_title(tmp, pending_title, sizeof(pending_title));
                } else {
                    pending_title[0] = 0;
                }
            }
            continue;
        }

        if (doc->count < PLAYLIST_MAX_ENTRIES && (le - ls) < PLAYLIST_URI_MAX) {
            char uri[PLAYLIST_URI_MAX];
            uint32_t ul = le - ls;
            for (uint32_t k = 0u; k < ul; k++)
                uri[k] = (char)data[ls + k];
            uri[ul] = 0;
            if (pl_is_valid_uri(uri)) {
                pl_entry_t *e = &doc->entries[doc->count++];
                pl_scpy(e->uri, sizeof(e->uri), uri);
                pl_scpy(e->title, sizeof(e->title), pending_title);
            }
        }
        pending_title[0] = 0;
    }
    return 0;
}

static int ser_put(uint8_t *out, uint32_t cap, uint32_t *pos, const char *s)
{
    while (*s) {
        if (*pos >= cap) return -1;
        out[(*pos)++] = (uint8_t)*s++;
    }
    return 0;
}

int pl_serialize_m3u(const pl_doc_t *doc, uint8_t *out, uint32_t cap)
{
    if (!doc || !out || cap < 9u)
        return -1;
    uint32_t pos = 0u;
    if (ser_put(out, cap, &pos, "#EXTM3U\n") < 0)
        return -1;

    uint32_t n = doc->count;
    if (n > PLAYLIST_MAX_ENTRIES) n = PLAYLIST_MAX_ENTRIES;
    for (uint32_t i = 0u; i < n; i++) {
        if (!pl_is_valid_uri(doc->entries[i].uri))
            continue;
        char ctitle[PLAYLIST_TITLE_MAX];
        pl_clean_title(doc->entries[i].title, ctitle, sizeof(ctitle));
        if (ctitle[0]) {
            if (ser_put(out, cap, &pos, "#EXTINF:-1,") < 0 ||
                ser_put(out, cap, &pos, ctitle) < 0 ||
                ser_put(out, cap, &pos, "\n") < 0)
                return -1;
        }
        if (ser_put(out, cap, &pos, doc->entries[i].uri) < 0 ||
            ser_put(out, cap, &pos, "\n") < 0)
            return -1;
    }
    return (int)pos;
}

static const char *skip_json_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static const char *parse_json_string(const char *p, char *out, uint32_t cap)
{
    p = skip_json_ws(p);
    if (*p != '"')
        return 0;
    p++;
    uint32_t o = 0u;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            char e = *p++;
            if (e == 'n') c = ' ';
            else if (e == 'r') c = ' ';
            else if (e == 't') c = ' ';
            else c = e;
        }
        if (out && o + 1u < cap)
            out[o++] = c;
    }
    if (*p != '"')
        return 0;
    if (out && cap > 0u)
        out[o] = 0;
    return p + 1;
}

static const char *skip_json_val(const char *p)
{
    p = skip_json_ws(p);
    if (*p == '"')
        return parse_json_string(p, 0, 0u);
    if (*p == '{' || *p == '[') {
        char open_c = *p, close_c = (*p == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p = parse_json_string(p, 0, 0u);
                if (!p) return 0;
            } else {
                if (*p == open_c) depth++;
                else if (*p == close_c) depth--;
                p++;
            }
        }
        return (depth == 0) ? p : 0;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !pl_is_ws(*p))
        p++;
    return p;
}

static const char *find_json_entries_arr(const char *json)
{
    if (!json) return 0;
    int depth = 0;
    for (const char *p = json; *p; ) {
        if (*p == '"') {
            char key[32];
            const char *after = parse_json_string(p, key, sizeof(key));
            if (!after) return 0;
            if (depth == 1 && pl_eq_ci(key, "entries")) {
                const char *q = skip_json_ws(after);
                if (*q == ':') {
                    q = skip_json_ws(q + 1);
                    return (*q == '[') ? q : 0;
                }
            }
            p = after;
            continue;
        }
        if (*p == '{') depth++;
        else if (*p == '}' && depth > 0) depth--;
        p++;
    }
    return 0;
}

int pl_parse_json_entries(const char *json, pl_doc_t *doc, int append_mode)
{
    if (!doc) return -1;
    const char *p = find_json_entries_arr(json);
    if (!p || *p != '[')
        return -1;
    if (!append_mode)
        doc->count = 0u;

    int added = 0;
    p = skip_json_ws(p + 1);
    while (*p && *p != ']') {
        char uri[PLAYLIST_URI_MAX];
        char title[PLAYLIST_TITLE_MAX];
        uri[0] = 0;
        title[0] = 0;

        if (*p == '"') {
            p = parse_json_string(p, uri, sizeof(uri));
            if (!p) return -1;
        } else if (*p == '{') {
            p = skip_json_ws(p + 1);
            while (*p && *p != '}') {
                char k[24];
                p = parse_json_string(p, k, sizeof(k));
                if (!p) return -1;
                p = skip_json_ws(p);
                if (*p != ':') return -1;
                p = skip_json_ws(p + 1);
                if (pl_eq_ci(k, "uri") || pl_eq_ci(k, "path") || pl_eq_ci(k, "url")) {
                    p = parse_json_string(p, uri, sizeof(uri));
                    if (!p) return -1;
                } else if (pl_eq_ci(k, "title") || pl_eq_ci(k, "name")) {
                    if (*p == '"') {
                        p = parse_json_string(p, title, sizeof(title));
                        if (!p) return -1;
                    } else {
                        p = skip_json_val(p);
                        if (!p) return -1;
                    }
                } else {
                    p = skip_json_val(p);
                    if (!p) return -1;
                }
                p = skip_json_ws(p);
                if (*p == ',') p = skip_json_ws(p + 1);
            }
            if (*p != '}') return -1;
            p++;
        } else {
            return -1;
        }

        if (pl_is_valid_uri(uri) && doc->count < PLAYLIST_MAX_ENTRIES) {
            pl_entry_t *e = &doc->entries[doc->count++];
            pl_scpy(e->uri, sizeof(e->uri), uri);
            pl_clean_title(title, e->title, sizeof(e->title));
            added++;
        }

        p = skip_json_ws(p);
        if (*p == ',') p = skip_json_ws(p + 1);
    }
    return (*p == ']') ? added : -1;
}

typedef struct {
    pl_list_item_t *items;
    uint32_t        max_items;
    uint32_t        count;
} pl_list_ctx_t;

static int pl_list_cb(const vfs_dirent_t *ent, void *user)
{
    pl_list_ctx_t *lc = (pl_list_ctx_t *)user;
    if ((ent->attr & 0x10u) != 0u)
        return 0;
    if (!pl_ends_ci(ent->name, ".m3u"))
        return 0;
    char clean[PLAYLIST_NAME_MAX];
    if (pl_sanitize_name(ent->name, clean, sizeof(clean)) != 0)
        return 0;
    if (lc->count >= lc->max_items)
        return 1;
    pl_scpy(lc->items[lc->count].name, sizeof(lc->items[lc->count].name), clean);
    lc->items[lc->count].size = ent->size;
    lc->count++;
    return 0;
}

uint32_t pl_list(vfs_fs_t *fs, pl_list_item_t *items, uint32_t max_items)
{
    if (!fs || !fs->mounted || !items || max_items == 0u)
        return 0u;
    pl_list_ctx_t lc = { items, max_items, 0u };
    if (vfs_list_dir(fs, PLAYLIST_DIR, pl_list_cb, &lc) < 0)
        return 0u;

    for (uint32_t i = 0u; i + 1u < lc.count; i++) {
        for (uint32_t j = i + 1u; j < lc.count; j++) {
            if (pl_cmp_ci(items[j].name, items[i].name) < 0) {
                pl_list_item_t tmp = items[i];
                items[i] = items[j];
                items[j] = tmp;
            }
        }
    }
    return lc.count;
}

int pl_load(vfs_fs_t *fs, const char *name, pl_doc_t *doc, uint8_t *io_buf, uint32_t io_cap)
{
    if (!fs || !fs->mounted || !name || !doc || !io_buf || io_cap < 64u)
        return -1;
    char clean[PLAYLIST_NAME_MAX];
    char path[96];
    if (pl_sanitize_name(name, clean, sizeof(clean)) != 0 ||
        pl_build_path(clean, path, sizeof(path)) != 0)
        return -2;

    vfs_file_t f;
    if (vfs_open(fs, path, &f) < 0)
        return -3;

    uint32_t tot = 0u;
    while (tot < io_cap) {
        int n = vfs_read(fs, &f, io_buf + tot, io_cap - tot);
        if (n <= 0)
            break;
        tot += (uint32_t)n;
    }
    (void)vfs_close(fs, &f);

    pl_zero(doc, sizeof(*doc));
    pl_scpy(doc->name, sizeof(doc->name), clean);
    return pl_parse_m3u(io_buf, tot, doc);
}

int pl_save(vfs_fs_t *fs, const char *name, const pl_doc_t *doc, uint8_t *io_buf, uint32_t io_cap)
{
    if (!fs || !fs->mounted || !name || !doc || !io_buf || io_cap < 64u)
        return -1;
    char clean[PLAYLIST_NAME_MAX];
    char path[96];
    if (pl_sanitize_name(name, clean, sizeof(clean)) != 0 ||
        pl_build_path(clean, path, sizeof(path)) != 0)
        return -2;
    if (vfs_mkdir(fs, PLAYLIST_DIR) != 0)
        return -3;

    int slen = pl_serialize_m3u(doc, io_buf, io_cap);
    if (slen < 0)
        return -4;

    vfs_file_t f;
    if (vfs_create(fs, path, &f) != 0)
        return -5;
    if (slen > 0 && vfs_write(fs, &f, io_buf, (uint32_t)slen) < 0) {
        (void)vfs_close(fs, &f);
        return -6;
    }
    return (vfs_close(fs, &f) == 0) ? 0 : -6;
}

int pl_delete(vfs_fs_t *fs, const char *name)
{
    if (!fs || !fs->mounted || !name)
        return -1;
    char path[96];
    if (pl_build_path(name, path, sizeof(path)) != 0)
        return -2;
    return vfs_delete_recursive(fs, path);
}

int pl_rename(vfs_fs_t *fs, const char *old_name, const char *new_name)
{
    if (!fs || !fs->mounted || !old_name || !new_name)
        return -1;
    char old_path[96], new_path[96];
    if (pl_build_path(old_name, old_path, sizeof(old_path)) != 0 ||
        pl_build_path(new_name, new_path, sizeof(new_path)) != 0)
        return -2;
    return vfs_move(fs, old_path, new_path);
}

void pl_mgr_init(pl_mgr_t *mgr, vfs_fs_t *fs, uint8_t *io_buf, uint32_t io_cap)
{
    if (!mgr) return;
    pl_zero(mgr, sizeof(*mgr));
    mgr->fs        = fs;
    mgr->io_buf    = io_buf;
    mgr->io_cap    = io_cap;
    mgr->rng_state = 0x9E3779B9u;
}

void pl_deactivate(pl_mgr_t *mgr)
{
    if (!mgr) return;
    mgr->active        = 0;
    mgr->awaiting_eos  = 0;
    mgr->last_error[0] = 0;
}

void pl_set_repeat(pl_mgr_t *mgr, pl_repeat_t rep)
{
    if (!mgr) return;
    if (rep >= PL_REPEAT_OFF && rep <= PL_REPEAT_ONE)
        mgr->repeat = rep;
}

const char *pl_repeat_name(pl_repeat_t rep)
{
    switch (rep) {
        case PL_REPEAT_ALL: return "all";
        case PL_REPEAT_ONE: return "one";
        default:            return "off";
    }
}

int pl_parse_repeat(const char *s, pl_repeat_t *out)
{
    if (!s || !out) return -1;
    if (pl_eq_ci(s, "off")) { *out = PL_REPEAT_OFF; return 0; }
    if (pl_eq_ci(s, "all")) { *out = PL_REPEAT_ALL; return 0; }
    if (pl_eq_ci(s, "one")) { *out = PL_REPEAT_ONE; return 0; }
    return -1;
}

static void pl_build_order(pl_mgr_t *mgr, uint32_t start_entry, int pin_first, uint32_t seed)
{
    uint32_t cnt = mgr->doc.count;
    if (cnt > PLAYLIST_MAX_ENTRIES) cnt = PLAYLIST_MAX_ENTRIES;
    for (uint32_t i = 0u; i < cnt; i++)
        mgr->order[i] = (uint8_t)i;
    if (!mgr->shuffle || cnt <= 1u)
        return;

    uint32_t begin = 0u;
    if (pin_first && start_entry < cnt) {
        uint8_t tmp = mgr->order[0];
        mgr->order[0] = mgr->order[start_entry];
        mgr->order[start_entry] = tmp;
        begin = 1u;
    }
    for (uint32_t i = cnt - 1u; i > begin; i--) {
        uint32_t span = (i - begin) + 1u;
        uint32_t j = begin + (pl_next_rng(mgr, seed) % span);
        uint8_t tmp = mgr->order[i];
        mgr->order[i] = mgr->order[j];
        mgr->order[j] = tmp;
    }
}

void pl_set_shuffle(pl_mgr_t *mgr, int shuffle, uint32_t seed)
{
    if (!mgr) return;
    int sh = shuffle ? 1 : 0;
    if (mgr->shuffle == sh)
        return;
    mgr->shuffle = sh;
    if (!mgr->active || mgr->doc.count == 0u)
        return;

    if (sh) {
        pl_build_order(mgr, mgr->cur_entry, 1, seed);
        mgr->cur_pos = 0u;
    } else {
        for (uint32_t i = 0u; i < mgr->doc.count; i++)
            mgr->order[i] = (uint8_t)i;
        mgr->cur_pos = (mgr->cur_entry < mgr->doc.count) ? mgr->cur_entry : 0u;
    }
}

static int pl_play_pos_with_skip(pl_mgr_t *mgr, uint32_t start_pos)
{
    uint32_t cnt = mgr->doc.count;
    if (cnt == 0u) {
        pl_scpy(mgr->last_error, sizeof(mgr->last_error), "empty_playlist");
        pl_deactivate(mgr);
        return -1;
    }

    int last_rc = -1;
    mgr->last_error[0] = 0;

    for (uint32_t tried = 0u; tried < cnt; tried++) {
        uint32_t pos = (start_pos + tried) % cnt;
        uint32_t idx = mgr->order[pos];
        if (idx >= cnt) continue;
        const pl_entry_t *e = &mgr->doc.entries[idx];
        int is_http = pl_is_http(e->uri);
        int rc = -1;
        if (is_http)
            rc = mgr->play_http_fn ? mgr->play_http_fn(e->uri, e->title, mgr->user) : -10;
        else
            rc = mgr->play_local_fn ? mgr->play_local_fn(e->uri, e->title, mgr->user) : -11;

        if (rc == 0) {
            mgr->active       = 1;
            mgr->cur_pos      = pos;
            mgr->cur_entry    = idx;
            mgr->awaiting_eos = is_http ? 0 : 1;
            return 0;
        }
        last_rc = rc;
        if (is_http && rc == -10)
            pl_scpy(mgr->last_error, sizeof(mgr->last_error), "icecast_not_loaded");
        else
            pl_scpy(mgr->last_error, sizeof(mgr->last_error), "track_open_failed");

        if (mgr->repeat == PL_REPEAT_ONE)
            break;
    }

    char err_keep[64];
    pl_scpy(err_keep, sizeof(err_keep), mgr->last_error);
    if (mgr->stop_fn)
        mgr->stop_fn(mgr->user);
    pl_deactivate(mgr);
    pl_scpy(mgr->last_error, sizeof(mgr->last_error), err_keep);
    return (last_rc < 0) ? last_rc : -1;
}

int pl_start(pl_mgr_t *mgr, const char *name, uint32_t start_index, uint32_t seed)
{
    if (!mgr || !mgr->fs || !mgr->fs->mounted) {
        if (mgr) pl_scpy(mgr->last_error, sizeof(mgr->last_error), "usb_not_mounted");
        return -1;
    }
    int rc = pl_load(mgr->fs, name, &mgr->doc, mgr->io_buf, mgr->io_cap);
    if (rc != 0) {
        pl_scpy(mgr->last_error, sizeof(mgr->last_error), (rc == -3) ? "not_found" : "bad_playlist");
        return rc;
    }
    if (mgr->doc.count == 0u) {
        pl_deactivate(mgr);
        pl_scpy(mgr->last_error, sizeof(mgr->last_error), "empty_playlist");
        return -4;
    }
    if (start_index >= mgr->doc.count)
        start_index = 0u;
    pl_build_order(mgr, start_index, 1, seed);
    uint32_t start_pos = mgr->shuffle ? 0u : start_index;
    return pl_play_pos_with_skip(mgr, start_pos);
}

int pl_next(pl_mgr_t *mgr, int from_eos)
{
    if (!mgr || !mgr->active || mgr->doc.count == 0u)
        return -1;

    if (from_eos && mgr->repeat == PL_REPEAT_ONE)
        return pl_play_pos_with_skip(mgr, mgr->cur_pos);

    uint32_t next_pos = mgr->cur_pos + 1u;
    if (next_pos >= mgr->doc.count) {
        if (mgr->repeat != PL_REPEAT_ALL) {
            if (mgr->stop_fn)
                mgr->stop_fn(mgr->user);
            pl_deactivate(mgr);
            return 0;
        }
        next_pos = 0u;
        if (mgr->shuffle && mgr->doc.count > 1u)
            pl_build_order(mgr, mgr->cur_entry, 0, mgr->rng_state ^ 0xA5A5u);
    }
    return pl_play_pos_with_skip(mgr, next_pos);
}

int pl_prev(pl_mgr_t *mgr)
{
    if (!mgr || !mgr->active || mgr->doc.count == 0u)
        return -1;

    uint32_t prev_pos = 0u;
    if (mgr->cur_pos > 0u) {
        prev_pos = mgr->cur_pos - 1u;
    } else if (mgr->repeat == PL_REPEAT_ALL) {
        prev_pos = mgr->doc.count - 1u;
    } else {
        prev_pos = 0u;
    }
    return pl_play_pos_with_skip(mgr, prev_pos);
}

int pl_on_track_eos(pl_mgr_t *mgr)
{
    if (!mgr || !mgr->active || !mgr->awaiting_eos)
        return 0;
    return pl_next(mgr, 1);
}
