// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 19: Opt-In OTA Updates via GitHub Releases (SPEC-017)

#include "ota_mgr.h"
#include "panotune_regs.h"
#include "clock_cron.h"
#include "spi_flash.h"

#define OTA_MANIFEST_BUF_CAP 12288u
static inline const char *ota_target_name(void)
{
    if (BOARD_IS_G2C()) return "panologic-g2-c";
    return BOARD_IS_G2() ? "panologic-g2" : "panologic-g1";
}

static ota_ops_t    g_ops;
static ota_status_t g_st;
static char         g_manifest_raw[OTA_MANIFEST_BUF_CAP];
static uint8_t      g_io_chunk[4096];
static int          g_cron_id = -1;
static uint8_t      g_inited = 0u;
static uint8_t      g_boot_checked = 0u;
static uint8_t      g_cron_due = 0u;
static uint32_t     g_ready_since_ms = 0u;
static uint32_t     g_idle_since_ms = 0u;
static uint8_t      g_idle_armed = 0u;

/* ------------------------------------------------------------------------- */
/* Minimal String & Hex Helpers (freestanding)                               */
/* ------------------------------------------------------------------------- */
static uint32_t o_slen(const char *s)
{
    uint32_t n = 0u;
    if (!s) return 0u;
    while (s[n]) n++;
    return n;
}

static void o_scpy(char *dst, uint32_t cap, const char *src)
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

static void o_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0u; i < n; i++) b[i] = 0u;
}

static char o_tolower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int o_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    uint32_t i = 0u;
    while (a[i] && b[i]) {
        if (a[i] != b[i]) return 0;
        i++;
    }
    return (a[i] == 0 && b[i] == 0);
}

static int o_eq_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    uint32_t i = 0u;
    while (a[i] && b[i]) {
        if (o_tolower(a[i]) != o_tolower(b[i])) return 0;
        i++;
    }
    return (a[i] == 0 && b[i] == 0);
}

static void o_hex_lower(const uint8_t *in, uint32_t n, char *out)
{
    static const char hx[] = "0123456789abcdef";
    for (uint32_t i = 0u; i < n; i++) {
        out[i * 2u]      = hx[(in[i] >> 4) & 0xFu];
        out[i * 2u + 1u] = hx[in[i] & 0xFu];
    }
    out[n * 2u] = 0;
}

static int o_parse_u32_hex(const char *s, uint32_t *out)
{
    if (!s || !s[0] || !out) return -1;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    uint32_t v = 0u, d = 0u;
    for (; *s; s++) {
        char c = *s;
        uint32_t nib;
        if (c >= '0' && c <= '9') nib = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') nib = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') nib = (uint32_t)(c - 'A' + 10);
        else break;
        v = (v << 4) | nib;
        d++;
    }
    if (d == 0u) return -1;
    *out = v;
    return 0;
}

static void o_log(const char *msg)
{
    if (g_ops.log_fn && msg)
        g_ops.log_fn(msg);
}

static uint32_t o_jstr(char *out, uint32_t p, uint32_t max_len, const char *s)
{
    if (!out || max_len == 0u) return p;
    if (!s) s = "";
    while (*s && (p + 1u) < max_len)
        out[p++] = *s++;
    out[p] = 0;
    return p;
}

static uint32_t o_jesc(char *out, uint32_t p, uint32_t max_len, const char *s)
{
    if (!out || max_len == 0u) return p;
    if (!s) s = "";
    while (*s && (p + 1u) < max_len) {
        char c = *s++;
        if (c == '"' || c == '\\') {
            if (p + 2u >= max_len) break;
            out[p++] = '\\';
            out[p++] = c;
        } else if ((unsigned char)c >= 0x20u) {
            out[p++] = c;
        }
    }
    out[p] = 0;
    return p;
}

static uint32_t o_ju32(char *out, uint32_t p, uint32_t max_len, uint32_t v)
{
    char tmp[12];
    int n = 0;
    if (v == 0u) tmp[n++] = '0';
    else {
        while (v > 0u) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0 && (p + 1u) < max_len)
        out[p++] = tmp[--n];
    if (max_len > 0u) out[p] = 0;
    return p;
}

static uint32_t o_ji32(char *out, uint32_t p, uint32_t max_len, int32_t v)
{
    if (v < 0) {
        p = o_jstr(out, p, max_len, "-");
        return o_ju32(out, p, max_len, (uint32_t)(-(int64_t)v));
    }
    return o_ju32(out, p, max_len, (uint32_t)v);
}

static uint32_t o_jhex8(char *out, uint32_t p, uint32_t max_len, uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    for (int sh = 28; sh >= 0 && (p + 1u) < max_len; sh -= 4)
        out[p++] = hx[(v >> sh) & 0xFu];
    if (max_len > 0u) out[p] = 0;
    return p;
}

/* ------------------------------------------------------------------------- */
/* Freestanding FIPS 180-4 SHA-256                                           */
/* ------------------------------------------------------------------------- */
typedef struct {
    uint32_t state[8];
    uint32_t count_lo;
    uint32_t count_hi;
    uint8_t  buf[64];
    uint32_t buf_len;
} ota_sha256_ctx_t;

static inline uint32_t ror32(uint32_t x, uint32_t n)
{
    return (x >> n) | (x << (32u - n));
}

static void sha256_block(ota_sha256_ctx_t *ctx, const uint8_t blk[64])
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };

    uint32_t w[64];
    for (uint32_t i = 0u; i < 16u; i++) {
        w[i] = ((uint32_t)blk[i * 4u] << 24) |
               ((uint32_t)blk[i * 4u + 1u] << 16) |
               ((uint32_t)blk[i * 4u + 2u] << 8) |
               ((uint32_t)blk[i * 4u + 3u]);
    }
    for (uint32_t i = 16u; i < 64u; i++) {
        uint32_t s0 = ror32(w[i - 15u], 7u) ^ ror32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = ror32(w[i - 2u], 17u) ^ ror32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (uint32_t i = 0u; i < 64u; i++) {
        uint32_t S1 = ror32(e, 6u) ^ ror32(e, 11u) ^ ror32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = ror32(a, 2u) ^ ror32(a, 13u) ^ ror32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(ota_sha256_ctx_t *ctx)
{
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->count_lo = 0u;
    ctx->count_hi = 0u;
    ctx->buf_len  = 0u;
}

static void sha256_update(ota_sha256_ctx_t *ctx, const uint8_t *data, uint32_t len)
{
    if (!data || len == 0u) return;
    uint32_t add_lo = len << 3;
    uint32_t add_hi = len >> 29;
    uint32_t old_lo = ctx->count_lo;
    ctx->count_lo += add_lo;
    if (ctx->count_lo < old_lo)
        ctx->count_hi++;
    ctx->count_hi += add_hi;
    uint32_t off = 0u;
    if (ctx->buf_len > 0u) {
        uint32_t take = 64u - ctx->buf_len;
        if (take > len) take = len;
        for (uint32_t i = 0u; i < take; i++)
            ctx->buf[ctx->buf_len + i] = data[i];
        ctx->buf_len += take;
        off += take;
        if (ctx->buf_len == 64u) {
            sha256_block(ctx, ctx->buf);
            ctx->buf_len = 0u;
        }
    }
    while (off + 64u <= len) {
        sha256_block(ctx, data + off);
        off += 64u;
    }
    while (off < len)
        ctx->buf[ctx->buf_len++] = data[off++];
}

static void sha256_final(ota_sha256_ctx_t *ctx, uint8_t out[32])
{
    ctx->buf[ctx->buf_len++] = 0x80u;
    if (ctx->buf_len > 56u) {
        while (ctx->buf_len < 64u)
            ctx->buf[ctx->buf_len++] = 0u;
        sha256_block(ctx, ctx->buf);
        ctx->buf_len = 0u;
    }
    while (ctx->buf_len < 56u)
        ctx->buf[ctx->buf_len++] = 0u;
    ctx->buf[56] = (uint8_t)(ctx->count_hi >> 24);
    ctx->buf[57] = (uint8_t)(ctx->count_hi >> 16);
    ctx->buf[58] = (uint8_t)(ctx->count_hi >> 8);
    ctx->buf[59] = (uint8_t)(ctx->count_hi);
    ctx->buf[60] = (uint8_t)(ctx->count_lo >> 24);
    ctx->buf[61] = (uint8_t)(ctx->count_lo >> 16);
    ctx->buf[62] = (uint8_t)(ctx->count_lo >> 8);
    ctx->buf[63] = (uint8_t)(ctx->count_lo);
    sha256_block(ctx, ctx->buf);
    for (uint32_t i = 0u; i < 8u; i++) {
        out[i * 4u]      = (uint8_t)(ctx->state[i] >> 24);
        out[i * 4u + 1u] = (uint8_t)(ctx->state[i] >> 16);
        out[i * 4u + 2u] = (uint8_t)(ctx->state[i] >> 8);
        out[i * 4u + 3u] = (uint8_t)(ctx->state[i]);
    }
}

void ota_sha256(const uint8_t *data, uint32_t len, uint8_t digest_out[32])
{
    ota_sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, digest_out);
}

void ota_sha256_hex(const uint8_t *data, uint32_t len, char hex_out[65])
{
    uint8_t d[32];
    ota_sha256(data, len, d);
    o_hex_lower(d, 32u, hex_out);
}

int ota_sha256_vfs(vfs_fs_t *vfs, const char *path, char hex_out[65], uint32_t *size_out)
{
    if (!vfs || !path || !hex_out || !vfs_is_mounted(vfs))
        return -1;
    vfs_file_t f;
    if (vfs_open(vfs, path, &f) < 0)
        return -2;
    ota_sha256_ctx_t ctx;
    sha256_init(&ctx);
    uint32_t tot = 0u;
    for (;;) {
        int r = vfs_read(vfs, &f, g_io_chunk, sizeof(g_io_chunk));
        if (r < 0) {
            (void)vfs_close(vfs, &f);
            return -3;
        }
        if (r == 0)
            break;
        sha256_update(&ctx, g_io_chunk, (uint32_t)r);
        tot += (uint32_t)r;
    }
    (void)vfs_close(vfs, &f);
    uint8_t d[32];
    sha256_final(&ctx, d);
    o_hex_lower(d, 32u, hex_out);
    if (size_out) *size_out = tot;
    return 0;
}

static int sha256_flash_region(uint32_t flash_off, uint32_t len, char hex_out[65])
{
    if (!g_ops.read_flash || len == 0u)
        return -1;
    ota_sha256_ctx_t ctx;
    sha256_init(&ctx);
    uint32_t off = 0u;
    while (off < len) {
        uint32_t chunk = ((len - off) > sizeof(g_io_chunk)) ? (uint32_t)sizeof(g_io_chunk) : (len - off);
        if (g_ops.read_flash(flash_off + off, g_io_chunk, chunk) != 0)
            return -2;
        sha256_update(&ctx, g_io_chunk, chunk);
        off += chunk;
    }
    uint8_t d[32];
    sha256_final(&ctx, d);
    o_hex_lower(d, 32u, hex_out);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* SemVer Comparison & Manifest JSON Parser                                  */
/* ------------------------------------------------------------------------- */
static void parse_semver(const char *s, uint32_t nums[3], int *has_pre)
{
    nums[0] = nums[1] = nums[2] = 0u;
    *has_pre = 0;
    if (!s) return;
    if (*s == 'v' || *s == 'V') s++;
    for (int part = 0; part < 3 && *s; part++) {
        uint32_t val = 0u;
        while (*s >= '0' && *s <= '9') {
            val = val * 10u + (uint32_t)(*s - '0');
            s++;
        }
        nums[part] = val;
        if (*s == '.') {
            s++;
            continue;
        }
        break;
    }
    if (*s == '-')
        *has_pre = 1;
}

int ota_semver_cmp(const char *a, const char *b)
{
    uint32_t va[3], vb[3];
    int pa = 0, pb = 0;
    parse_semver(a, va, &pa);
    parse_semver(b, vb, &pb);
    for (int i = 0; i < 3; i++) {
        if (va[i] > vb[i]) return 1;
        if (va[i] < vb[i]) return -1;
    }
    if (pa != pb)
        return pa ? -1 : 1;
    return 0;
}

static const char *skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    return p;
}

static const char *parse_json_str(const char *p, const char *end, char *out, uint32_t cap)
{
    if (p >= end || *p != '"')
        return 0;
    p++;
    uint32_t w = 0u;
    while (p < end && *p != '"') {
        char c = *p++;
        if (c == '\\' && p < end)
            c = *p++;
        if (out && w + 1u < cap)
            out[w++] = c;
    }
    if (out && cap > 0u)
        out[w] = 0;
    if (p >= end || *p != '"')
        return 0;
    return p + 1;
}

static const char *skip_json_val(const char *p, const char *end)
{
    p = skip_ws(p, end);
    if (p >= end) return end;
    if (*p == '"') {
        const char *q = parse_json_str(p, end, 0, 0u);
        return q ? q : end;
    }
    if (*p == '{' || *p == '[') {
        char open = *p, close = (open == '{') ? '}' : ']';
        int depth = 0;
        while (p < end) {
            if (*p == '"') {
                const char *q = parse_json_str(p, end, 0, 0u);
                if (!q) return end;
                p = q;
                continue;
            }
            if (*p == open) depth++;
            else if (*p == close && --depth <= 0)
                return p + 1;
            p++;
        }
        return end;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']')
        p++;
    return p;
}

static const char *parse_json_u32(const char *p, const char *end, uint32_t *out)
{
    p = skip_ws(p, end);
    uint32_t v = 0u;
    int any = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        v = v * 10u + (uint32_t)(*p - '0');
        p++;
        any = 1;
    }
    if (!any) return 0;
    *out = v;
    return p;
}

static int parse_artifact_obj(const char *obj, const char *end, ota_artifact_t *art)
{
    o_zero(art, sizeof(*art));
    const char *p = skip_ws(obj, end);
    if (p >= end || *p != '{')
        return -1;
    p++;
    while (p < end) {
        p = skip_ws(p, end);
        if (p < end && *p == '}')
            return 0;
        if (p < end && *p == ',') {
            p++;
            continue;
        }
        char key[32];
        const char *np = parse_json_str(p, end, key, sizeof(key));
        if (!np) return -1;
        p = skip_ws(np, end);
        if (p >= end || *p != ':') return -1;
        p = skip_ws(p + 1, end);

        if (o_eq(key, "name")) {
            p = parse_json_str(p, end, art->name, sizeof(art->name));
        } else if (o_eq(key, "filename")) {
            p = parse_json_str(p, end, art->filename, sizeof(art->filename));
        } else if (o_eq(key, "url")) {
            p = parse_json_str(p, end, art->url, sizeof(art->url));
        } else if (o_eq(key, "sha256")) {
            p = parse_json_str(p, end, art->sha256, sizeof(art->sha256));
        } else if (o_eq(key, "crc32")) {
            char crc_s[16];
            p = parse_json_str(p, end, crc_s, sizeof(crc_s));
            if (p) (void)o_parse_u32_hex(crc_s, &art->crc32);
        } else if (o_eq(key, "size")) {
            p = parse_json_u32(p, end, &art->size);
        } else {
            p = skip_json_val(p, end);
        }
        if (!p) return -1;
    }
    return -1;
}

int ota_parse_manifest(const char *json, uint32_t len, ota_manifest_t *out)
{
    if (!json || len < 2u || !out)
        return -1;
    o_zero(out, sizeof(*out));
    const char *p = skip_ws(json, json + len);
    const char *end = json + len;
    if (p >= end || *p != '{')
        return -1;
    p++;
    while (p < end) {
        p = skip_ws(p, end);
        if (p >= end) break;
        if (*p == '}')
            break;
        if (*p == ',') {
            p++;
            continue;
        }
        char key[32];
        const char *np = parse_json_str(p, end, key, sizeof(key));
        if (!np) return -2;
        p = skip_ws(np, end);
        if (p >= end || *p != ':') return -2;
        p = skip_ws(p + 1, end);

        if (o_eq(key, "target")) {
            p = parse_json_str(p, end, out->target, sizeof(out->target));
        } else if (o_eq(key, "version")) {
            p = parse_json_str(p, end, out->version, sizeof(out->version));
        } else if (o_eq(key, "git_rev")) {
            p = parse_json_str(p, end, out->git_rev_str, sizeof(out->git_rev_str));
            (void)o_parse_u32_hex(out->git_rev_str, &out->git_rev);
        } else if (o_eq(key, "dirty")) {
            if (p < end && (*p == 't' || *p == 'f')) {
                out->dirty = (*p == 't') ? 1u : 0u;
                p = skip_json_val(p, end);
            } else {
                uint32_t d = 0u;
                p = parse_json_u32(p, end, &d);
                out->dirty = d ? 1u : 0u;
            }
        } else if (o_eq(key, "gateware")) {
            const char *ve = skip_json_val(p, end);
            if (parse_artifact_obj(p, ve, &out->gateware) != 0)
                return -3;
            p = ve;
        } else if (o_eq(key, "firmware")) {
            const char *ve = skip_json_val(p, end);
            if (parse_artifact_obj(p, ve, &out->firmware) != 0)
                return -4;
            p = ve;
        } else if (o_eq(key, "pmods") && p < end && *p == '[') {
            p++;
            while (p < end) {
                p = skip_ws(p, end);
                if (p >= end) return -5;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                const char *ve = skip_json_val(p, end);
                if (out->pmod_count < OTA_MAX_PMODS) {
                    if (parse_artifact_obj(p, ve, &out->pmods[out->pmod_count]) != 0)
                        return -6;
                    if (!out->pmods[out->pmod_count].filename[0] && out->pmods[out->pmod_count].name[0]) {
                        o_scpy(out->pmods[out->pmod_count].filename,
                               sizeof(out->pmods[out->pmod_count].filename),
                               out->pmods[out->pmod_count].name);
                        uint32_t fl = o_slen(out->pmods[out->pmod_count].filename);
                        o_scpy(out->pmods[out->pmod_count].filename + fl,
                               (uint32_t)(sizeof(out->pmods[out->pmod_count].filename) - fl),
                               ".pmod");
                    }
                    out->pmod_count++;
                }
                p = ve;
            }
        } else {
            p = skip_json_val(p, end);
        }
        if (!p) return -2;
    }

    if (!out->version[0])
        return -7;
    if (out->target[0] && !o_eq(out->target, ota_target_name()))
        return -8;
    if (o_slen(out->firmware.sha256) != 64u || !out->firmware.url[0] || out->firmware.size < 64u)
        return -9;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Stage Path, SPIFS Mirroring & Verification Helpers                        */
/* ------------------------------------------------------------------------- */
static void make_stage_path(const char *sub, char *out, uint32_t cap)
{
    uint32_t p = o_jstr(out, 0u, cap, OTA_STAGE_DIR "/");
    (void)o_jstr(out, p, cap, sub ? sub : "");
}

static void make_pmod_vfs_path(int enabled_dir, const char *filename, char *out, uint32_t cap)
{
    uint32_t p = o_jstr(out, 0u, cap, enabled_dir ? PMOD_USB_DIR_ENABLED : PMOD_USB_DIR_DISABLED);
    p = o_jstr(out, p, cap, "/");
    (void)o_jstr(out, p, cap, filename ? filename : "");
}

static int write_buf_vfs(vfs_fs_t *vfs, int force_spi, const char *path, const uint8_t *data, uint32_t len)
{
    if (!vfs || !path || (!data && len > 0u))
        return -1;
    vfs_file_t f;
    int rc = force_spi ? vfs_spi_create(vfs, path, &f) : vfs_create(vfs, path, &f);
    if (rc < 0)
        return -2;
    uint32_t off = 0u;
    while (off < len) {
        uint32_t chunk = ((len - off) > 4096u) ? 4096u : (len - off);
        int w = vfs_write(vfs, &f, data + off, chunk);
        if (w <= 0) {
            (void)vfs_close(vfs, &f);
            return -3;
        }
        off += (uint32_t)w;
    }
    return (vfs_close(vfs, &f) < 0) ? -4 : 0;
}

static int read_vfs_into_stage(const char *path, uint32_t max_len, uint32_t *len_out)
{
    if (!g_ops.vfs || !g_ops.stage_buf || !vfs_is_mounted(g_ops.vfs))
        return -1;
    vfs_file_t f;
    if (vfs_open(g_ops.vfs, path, &f) < 0)
        return -2;
    if (f.size == 0u || f.size > max_len) {
        (void)vfs_close(g_ops.vfs, &f);
        return -3;
    }
    uint32_t off = 0u;
    while (off < f.size) {
        uint32_t want = ((f.size - off) > 4096u) ? 4096u : (f.size - off);
        int r = vfs_read(g_ops.vfs, &f, g_ops.stage_buf + off, want);
        if (r <= 0) {
            (void)vfs_close(g_ops.vfs, &f);
            return -4;
        }
        off += (uint32_t)r;
    }
    (void)vfs_close(g_ops.vfs, &f);
    if (len_out) *len_out = off;
    return 0;
}

static void stage_subpath_for(const ota_artifact_t *a, int is_pmod, char *out, uint32_t cap)
{
    if (is_pmod) {
        uint32_t p = o_jstr(out, 0u, cap, "pmods/");
        (void)o_jstr(out, p, cap, a->filename);
    } else {
        (void)o_jstr(out, 0u, cap, a->filename);
    }
}

static int is_artifact_staged(const ota_artifact_t *a, int is_pmod)
{
    if (!g_ops.vfs || !vfs_is_mounted(g_ops.vfs) || !a->filename[0] || o_slen(a->sha256) != 64u)
        return 0;
    char sub[64], path[96], sha[65];
    uint32_t sz = 0u;
    stage_subpath_for(a, is_pmod, sub, sizeof(sub));
    make_stage_path(sub, path, sizeof(path));
    if (ota_sha256_vfs(g_ops.vfs, path, sha, &sz) != 0)
        return 0;
    return (sz == a->size && o_eq_ci(sha, a->sha256)) ? 1 : 0;
}

static void evaluate_manifest(void)
{
    ota_manifest_t *m = &g_st.manifest;
    const char *cur_ver = g_ops.get_fw_version ? g_ops.get_fw_version() : PT_FW_VERSION;

    g_st.updates_needed = 0u;
    g_st.all_staged = 1u;

    /* Firmware check */
    int vcmp = ota_semver_cmp(m->version, cur_ver);
    m->firmware.need_update = (vcmp > 0) ? 1u : 0u;
    if (m->firmware.need_update) {
        m->firmware.staged = (uint8_t)is_artifact_staged(&m->firmware, 0);
        if (!m->firmware.staged) g_st.all_staged = 0u;
        g_st.updates_needed++;
    } else {
        m->firmware.staged = 0u;
    }

    /* Gateware check: only needed if present, new release version, AND flash SHA-256 differs */
    m->gateware.need_update = 0u;
    m->gateware.staged = 0u;
    if (vcmp > 0 && o_slen(m->gateware.sha256) == 64u &&
        m->gateware.size >= 64u && m->gateware.size <= gateware_max_slot() &&
        m->gateware.url[0]) {
        char cur_gw_sha[65];
        if (sha256_flash_region(gateware_flash_offset(), m->gateware.size, cur_gw_sha) != 0 ||
            !o_eq_ci(cur_gw_sha, m->gateware.sha256)) {
            m->gateware.need_update = 1u;
            m->gateware.staged = (uint8_t)is_artifact_staged(&m->gateware, 0);
            if (!m->gateware.staged) g_st.all_staged = 0u;
            g_st.updates_needed++;
        }
    }

    /* Modules (.pmod) check against active VFS (/pmods & /pmods-disabled) */
    int has_vfs = (g_ops.vfs && vfs_is_mounted(g_ops.vfs)) ? 1 : 0;
    for (uint32_t i = 0u; i < m->pmod_count; i++) {
        ota_artifact_t *pm = &m->pmods[i];
        pm->need_update = 0u;
        pm->staged = 0u;
        pm->was_enabled = 0u;
        pm->was_loaded = (g_ops.pmod && pmod_is_loaded(g_ops.pmod, pm->filename) >= 0) ? 1u : 0u;

        if (o_slen(pm->sha256) != 64u || !pm->url[0] || pm->size == 0u)
            continue;

        if (has_vfs) {
            char p_en[80], p_dis[80], cur_sha[65];
            uint32_t cur_sz = 0u;
            make_pmod_vfs_path(1, pm->filename, p_en, sizeof(p_en));
            make_pmod_vfs_path(0, pm->filename, p_dis, sizeof(p_dis));

            uint8_t is_dir = 0u;
            if (vfs_stat(g_ops.vfs, p_en, &is_dir, &cur_sz) == 0 && !is_dir) {
                pm->was_enabled = 1u;
                if (cur_sz != pm->size ||
                    ota_sha256_vfs(g_ops.vfs, p_en, cur_sha, 0) != 0 ||
                    !o_eq_ci(cur_sha, pm->sha256)) {
                    pm->need_update = 1u;
                }
            } else if (vfs_stat(g_ops.vfs, p_dis, &is_dir, &cur_sz) == 0 && !is_dir) {
                pm->was_enabled = 0u;
                if (cur_sz != pm->size ||
                    ota_sha256_vfs(g_ops.vfs, p_dis, cur_sha, 0) != 0 ||
                    !o_eq_ci(cur_sha, pm->sha256)) {
                    pm->need_update = 1u;
                }
            } else {
                /* Newly added .pmod -> install into /pmods-disabled */
                pm->was_enabled = 0u;
                pm->need_update = 1u;
            }
        }

        if (pm->need_update) {
            pm->staged = (uint8_t)is_artifact_staged(pm, 1);
            if (!pm->staged) g_st.all_staged = 0u;
            g_st.updates_needed++;
        }
    }

    g_st.update_available = (g_st.updates_needed > 0u) ? 1u : 0u;
    if (!g_st.update_available) {
        g_st.all_staged = 0u;
        g_st.state = OTA_ST_UP_TO_DATE;
    } else if (g_st.all_staged) {
        g_st.state = OTA_ST_DOWNLOADED;
    } else {
        g_st.state = OTA_ST_AVAILABLE;
    }
}

/* ------------------------------------------------------------------------- */
/* Streaming Download into LPDDR Stage Buffer + SHA-256 Verify               */
/* ------------------------------------------------------------------------- */
typedef struct {
    uint8_t         *buf;
    uint32_t         cap;
    uint32_t         len;
    ota_sha256_ctx_t sha;
    int              overflow;
} ota_dl_ctx_t;

static int ota_stream_sink(const uint8_t *data, uint32_t len, void *user)
{
    ota_dl_ctx_t *dl = (ota_dl_ctx_t *)user;
    if (!dl || !data || len == 0u) return 0;
    if ((dl->len + len) > dl->cap) {
        dl->overflow = 1;
        return -1;
    }
    for (uint32_t i = 0u; i < len; i++)
        dl->buf[dl->len + i] = data[i];
    dl->len += len;
    sha256_update(&dl->sha, data, len);
    g_st.progress_done += len;
    return 0;
}

static int download_and_verify_artifact(const ota_artifact_t *a, uint32_t *len_out)
{
    if (!g_ops.https_fetch_stream || !g_ops.stage_buf || a->size == 0u || a->size > g_ops.stage_cap) {
        g_st.last_err = -20;
        o_scpy(g_st.error, sizeof(g_st.error), "stage_capacity");
        return -20;
    }
    o_scpy(g_st.cur_item, sizeof(g_st.cur_item), a->filename);

    ota_dl_ctx_t dl;
    dl.buf      = g_ops.stage_buf;
    dl.cap      = g_ops.stage_cap;
    dl.len      = 0u;
    dl.overflow = 0;
    sha256_init(&dl.sha);

    https_fetch_res_t res;
    int rc = g_ops.https_fetch_stream(a->url, ota_stream_sink, &dl, &res);
    if (rc != 0 || !res.ok || dl.overflow) {
        g_st.last_err = (res.err_code != 0) ? res.err_code : rc;
        o_scpy(g_st.error, sizeof(g_st.error), dl.overflow ? "too_large" : (res.error[0] ? res.error : "fetch_err"));
        return -21;
    }
    if (dl.len != a->size) {
        g_st.last_err = -22;
        o_scpy(g_st.error, sizeof(g_st.error), "size_mismatch");
        return -22;
    }
    uint8_t digest[32];
    char hex[65];
    sha256_final(&dl.sha, digest);
    o_hex_lower(digest, 32u, hex);
    if (!o_eq_ci(hex, a->sha256)) {
        g_st.last_err = -23;
        o_scpy(g_st.error, sizeof(g_st.error), "sha256_mismatch");
        return -23;
    }
    if (len_out) *len_out = dl.len;
    return 0;
}

static int obtain_verified_artifact(const ota_artifact_t *a, int is_pmod, uint32_t *len_out)
{
    if (is_artifact_staged(a, is_pmod)) {
        char sub[64], path[96];
        stage_subpath_for(a, is_pmod, sub, sizeof(sub));
        make_stage_path(sub, path, sizeof(path));
        if (read_vfs_into_stage(path, g_ops.stage_cap, len_out) == 0) {
            char hex[65];
            ota_sha256_hex(g_ops.stage_buf, *len_out, hex);
            if (*len_out == a->size && o_eq_ci(hex, a->sha256)) {
                o_scpy(g_st.cur_item, sizeof(g_st.cur_item), a->filename);
                g_st.progress_done += *len_out;
                return 0;
            }
        }
    }
    return download_and_verify_artifact(a, len_out);
}

static int ptfw_validate_buf(const uint8_t *buf, uint32_t len)
{
    if (!buf || len < (uint32_t)sizeof(ptfw_header_t) || len > PTFW_MAX_SLOT)
        return -1;
    ptfw_header_t hdr;
    uint8_t *hd = (uint8_t *)(void *)&hdr;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(hdr); i++)
        hd[i] = buf[i];
    if (hdr.magic != PTFW_MAGIC || hdr.version != PTFW_VERSION)
        return -2;
    if (spi_flash_crc32(buf, (uint32_t)(sizeof(hdr) - 4u)) != hdr.header_crc32)
        return -3;
    if (hdr.comp_size == 0u || ((uint32_t)sizeof(hdr) + hdr.comp_size) != len)
        return -4;
    if (hdr.uncomp_size == 0u || hdr.uncomp_size > 0x00100000u)
        return -5;
    if ((hdr.flags & PTFW_FLAG_LZ4) == 0u) {
        if (hdr.comp_size != hdr.uncomp_size ||
            spi_flash_crc32(buf + sizeof(hdr), hdr.uncomp_size) != hdr.payload_crc32)
            return -6;
    }
    return 0;
}

static void sync_pmod_to_spifs_if_mirrored(const char *dir_path, const char *filename,
                                            const uint8_t *buf, uint32_t len)
{
    if (!g_ops.vfs || !g_ops.vfs->spi_mounted || g_ops.vfs->active_backend != VFS_USB)
        return;
    (void)vfs_spi_mkdir(g_ops.vfs, dir_path);
    char dst[96];
    uint32_t p = o_jstr(dst, 0u, sizeof(dst), dir_path);
    p = o_jstr(dst, p, sizeof(dst), "/");
    (void)o_jstr(dst, p, sizeof(dst), filename);
    (void)write_buf_vfs(g_ops.vfs, 1, dst, buf, len);
}

static uint32_t calc_total_update_bytes(void)
{
    uint32_t tot = 0u;
    if (g_st.manifest.firmware.need_update) tot += g_st.manifest.firmware.size;
    if (g_st.manifest.gateware.need_update) tot += g_st.manifest.gateware.size;
    for (uint32_t i = 0u; i < g_st.manifest.pmod_count; i++) {
        if (g_st.manifest.pmods[i].need_update)
            tot += g_st.manifest.pmods[i].size;
    }
    return tot;
}

/* ------------------------------------------------------------------------- */
/* Cron Callback & Public Lifecycle                                          */
/* ------------------------------------------------------------------------- */
static void ota_cron_cb(void *ctx)
{
    (void)ctx;
    if (g_st.mode != OTA_MODE_DISABLED)
        g_cron_due = 1u;
}

const char *ota_mode_name(uint8_t mode)
{
    switch (mode) {
        case OTA_MODE_DISABLED: return "disabled";
        case OTA_MODE_CHECK:    return "check";
        case OTA_MODE_DOWNLOAD: return "download";
        case OTA_MODE_APPLY:    return "apply";
        default:                return "disabled";
    }
}

const char *ota_state_name(ota_state_t st)
{
    switch (st) {
        case OTA_ST_IDLE:        return "idle";
        case OTA_ST_CHECKING:    return "checking";
        case OTA_ST_AVAILABLE:   return "available";
        case OTA_ST_UP_TO_DATE:  return "up_to_date";
        case OTA_ST_DOWNLOADING: return "downloading";
        case OTA_ST_DOWNLOADED:  return "downloaded";
        case OTA_ST_APPLYING:    return "applying";
        case OTA_ST_REBOOTING:   return "rebooting";
        case OTA_ST_DONE:        return "done";
        case OTA_ST_ERROR:       return "error";
        default:                 return "idle";
    }
}

void ota_mgr_init(const ota_ops_t *ops)
{
    o_zero(&g_st, sizeof(g_st));
    o_zero(&g_ops, sizeof(g_ops));
    if (ops)
        g_ops = *ops;
    o_scpy(g_st.manifest_url, sizeof(g_st.manifest_url), OTA_DEFAULT_URL);
    g_st.mode = OTA_MODE_DISABLED;
    g_st.sched_hour = 4u;
    g_st.sched_minute = 0u;
    g_st.state = OTA_ST_IDLE;
    g_cron_id = cron_register("ota_check", (int8_t)g_st.sched_minute, (int8_t)g_st.sched_hour,
                              -1, -1, -1, 0, ota_cron_cb, 0);
    g_boot_checked = 0u;
    g_cron_due = 0u;
    g_ready_since_ms = 0u;
    g_idle_since_ms = 0u;
    g_idle_armed = 0u;
    g_inited = 1u;
}

void ota_mgr_apply_cfg(uint8_t mode, uint8_t hour, uint8_t minute,
                       const char *manifest_url, uint8_t gw_reboot_pending,
                       uint32_t gw_prev_rev)
{
    if (mode > OTA_MODE_APPLY) mode = OTA_MODE_DISABLED;
    if (hour > 23u) hour = 4u;
    if (minute > 59u) minute = 0u;
    g_st.mode = mode;
    g_st.sched_hour = hour;
    g_st.sched_minute = minute;
    g_st.gw_reboot_pending = gw_reboot_pending ? 1u : 0u;
    g_st.gw_prev_rev = gw_prev_rev;
    if (manifest_url && manifest_url[0])
        o_scpy(g_st.manifest_url, sizeof(g_st.manifest_url), manifest_url);
    else
        o_scpy(g_st.manifest_url, sizeof(g_st.manifest_url), OTA_DEFAULT_URL);
    if (g_cron_id >= 0) {
        (void)cron_update(g_cron_id, (int8_t)minute, (int8_t)hour, -1, -1, -1,
                          (mode != OTA_MODE_DISABLED) ? 1 : 0);
    }
    if (mode != OTA_MODE_APPLY) {
        g_st.auto_apply_armed = 0u;
        g_idle_armed = 0u;
    }
}

void ota_mgr_clear_gw_reboot_pending(void)
{
    g_st.gw_reboot_pending = 0u;
    g_st.gw_prev_rev = 0u;
}

int ota_mgr_set_manifest_from_buf(const char *json, uint32_t len)
{
    int prc = ota_parse_manifest(json, len, &g_st.manifest);
    if (prc != 0) {
        g_st.manifest_valid = 0u;
        g_st.state = OTA_ST_ERROR;
        g_st.last_err = prc;
        o_scpy(g_st.error, sizeof(g_st.error), "manifest_parse");
        return prc;
    }
    g_st.manifest_valid = 1u;
    g_st.last_err = 0;
    g_st.error[0] = 0;
    g_st.last_check_ms = g_ops.now_ms ? g_ops.now_ms() : 0u;
    if (clock_is_synced())
        g_st.last_check_utc = clock_now_utc(g_st.last_check_ms);
    evaluate_manifest();
    return 0;
}

int ota_mgr_check(int evaluate_only)
{
    if (!g_inited) return -1;
    if (evaluate_only && g_st.manifest_valid) {
        evaluate_manifest();
        return 0;
    }
    if (!g_ops.https_fetch_url || !g_st.manifest_url[0]) {
        g_st.state = OTA_ST_ERROR;
        g_st.last_err = -1;
        o_scpy(g_st.error, sizeof(g_st.error), "no_https");
        return -1;
    }

    g_st.state = OTA_ST_CHECKING;
    g_st.last_err = 0;
    g_st.error[0] = 0;
    o_scpy(g_st.cur_item, sizeof(g_st.cur_item), "manifest.json");

    https_fetch_res_t res;
    int rc = g_ops.https_fetch_url(g_st.manifest_url,
                                   (uint8_t *)g_manifest_raw, sizeof(g_manifest_raw) - 1u,
                                   &res);
    if (rc != 0 || !res.ok || res.bytes_received == 0u ||
        res.bytes_received >= (sizeof(g_manifest_raw) - 1u)) {
        g_st.state = OTA_ST_ERROR;
        g_st.last_err = (res.err_code != 0) ? res.err_code : rc;
        o_scpy(g_st.error, sizeof(g_st.error), res.error[0] ? res.error : "manifest_fetch");
        return -2;
    }
    g_manifest_raw[res.bytes_received] = 0;

    rc = ota_mgr_set_manifest_from_buf(g_manifest_raw, res.bytes_received);
    if (rc != 0)
        return rc;

    if (g_ops.vfs && vfs_is_mounted(g_ops.vfs) && g_st.update_available) {
        if (vfs_mkdir(g_ops.vfs, OTA_STAGE_DIR) == 0) {
            char mpath[64];
            make_stage_path("manifest.json", mpath, sizeof(mpath));
            (void)write_buf_vfs(g_ops.vfs, 0, mpath,
                                (const uint8_t *)g_manifest_raw, res.bytes_received);
        }
    }
    if (g_st.mode == OTA_MODE_APPLY && g_st.update_available)
        g_st.auto_apply_armed = 1u;
    return 0;
}

int ota_mgr_download(void)
{
    if (!g_inited) return -1;
    if (!g_st.manifest_valid) {
        int crc = ota_mgr_check(0);
        if (crc != 0) return crc;
    } else {
        evaluate_manifest();
    }
    if (!g_st.update_available)
        return 0;

    if (!g_ops.vfs || !vfs_is_mounted(g_ops.vfs)) {
        g_st.state = OTA_ST_ERROR;
        g_st.last_err = -10;
        o_scpy(g_st.error, sizeof(g_st.error), "no_storage");
        return -10;
    }
    if (vfs_mkdir(g_ops.vfs, OTA_STAGE_DIR) < 0 ||
        vfs_mkdir(g_ops.vfs, OTA_STAGE_DIR "/pmods") < 0) {
        g_st.state = OTA_ST_ERROR;
        g_st.last_err = -11;
        o_scpy(g_st.error, sizeof(g_st.error), "mkdir_failed");
        return -11;
    }

    uint32_t need_bytes = calc_total_update_bytes();
    if (g_ops.vfs->active_backend == VFS_SPI) {
        uint32_t tot_b = 0u, used_b = 0u, free_b = 0u;
        if (vfs_spi_stats(g_ops.vfs, &tot_b, &used_b, &free_b) == 0 &&
            free_b < (need_bytes + 32768u)) {
            g_st.state = OTA_ST_ERROR;
            g_st.last_err = -12;
            o_scpy(g_st.error, sizeof(g_st.error), "spifs_full");
            return -12;
        }
    }

    g_st.state = OTA_ST_DOWNLOADING;
    g_st.last_err = 0;
    g_st.error[0] = 0;
    g_st.progress_done = 0u;
    g_st.progress_total = need_bytes;

    for (uint32_t i = 0u; i < g_st.manifest.pmod_count; i++) {
        ota_artifact_t *pm = &g_st.manifest.pmods[i];
        if (!pm->need_update) continue;
        if (pm->staged) {
            g_st.progress_done += pm->size;
            continue;
        }
        uint32_t dl_len = 0u;
        if (download_and_verify_artifact(pm, &dl_len) != 0) {
            g_st.state = OTA_ST_ERROR;
            return -20;
        }
        char sub[64], spath[96];
        stage_subpath_for(pm, 1, sub, sizeof(sub));
        make_stage_path(sub, spath, sizeof(spath));
        if (write_buf_vfs(g_ops.vfs, 0, spath, g_ops.stage_buf, dl_len) != 0) {
            g_st.state = OTA_ST_ERROR;
            g_st.last_err = -24;
            o_scpy(g_st.error, sizeof(g_st.error), "stage_write");
            return -24;
        }
        pm->staged = 1u;
    }

    ota_artifact_t *bins[2] = { &g_st.manifest.firmware, &g_st.manifest.gateware };
    for (int b = 0; b < 2; b++) {
        ota_artifact_t *ar = bins[b];
        if (!ar->need_update) continue;
        if (ar->staged) {
            g_st.progress_done += ar->size;
            continue;
        }
        uint32_t dl_len = 0u;
        if (download_and_verify_artifact(ar, &dl_len) != 0) {
            g_st.state = OTA_ST_ERROR;
            return -21;
        }
        char spath[96];
        make_stage_path(ar->filename, spath, sizeof(spath));
        if (write_buf_vfs(g_ops.vfs, 0, spath, g_ops.stage_buf, dl_len) != 0) {
            g_st.state = OTA_ST_ERROR;
            g_st.last_err = -24;
            o_scpy(g_st.error, sizeof(g_st.error), "stage_write");
            return -24;
        }
        ar->staged = 1u;
    }

    evaluate_manifest();
    if (g_st.mode == OTA_MODE_APPLY && g_st.update_available)
        g_st.auto_apply_armed = 1u;
    o_log("OTA DOWNLOAD OK\n");
    return 0;
}

int ota_mgr_apply(int stop_if_busy)
{
    if (!g_inited) return -1;
    if (!g_st.manifest_valid) {
        int crc = ota_mgr_check(0);
        if (crc != 0) return crc;
    } else {
        evaluate_manifest();
    }
    if (!g_st.update_available)
        return 0;

    if (g_ops.stream_is_idle_or_standby && !g_ops.stream_is_idle_or_standby()) {
        if (stop_if_busy && g_ops.stop_playback) {
            g_ops.stop_playback();
        } else {
            g_st.last_err = -30;
            o_scpy(g_st.error, sizeof(g_st.error), "playback_active");
            return -30;
        }
    }

    g_st.state = OTA_ST_APPLYING;
    g_st.last_err = 0;
    g_st.error[0] = 0;
    g_st.fw_applied = 0u;
    g_st.gw_applied = 0u;
    g_st.progress_done = 0u;
    g_st.progress_total = calc_total_update_bytes();

    /* 1. Update changed or new .pmod modules (pass 0: all others, pass 1: tls.pmod last) */
    int has_vfs = (g_ops.vfs && vfs_is_mounted(g_ops.vfs)) ? 1 : 0;
    if (has_vfs) {
        (void)vfs_mkdir(g_ops.vfs, PMOD_USB_DIR_ENABLED);
        (void)vfs_mkdir(g_ops.vfs, PMOD_USB_DIR_DISABLED);
        for (int pass = 0; pass < 2; pass++) {
            for (uint32_t i = 0u; i < g_st.manifest.pmod_count; i++) {
                ota_artifact_t *pm = &g_st.manifest.pmods[i];
                if (!pm->need_update) continue;
                int is_tls = o_eq_ci(pm->filename, "tls.pmod");
                if ((pass == 0 && is_tls) || (pass == 1 && !is_tls))
                    continue;

                uint32_t blen = 0u;
                if (obtain_verified_artifact(pm, 1, &blen) != 0) {
                    g_st.state = OTA_ST_ERROR;
                    return -31;
                }
                if (pm->was_loaded && g_ops.pmod_usb)
                    (void)pmod_usb_temp_unload(g_ops.pmod_usb, pm->filename);

                char dst_path[96];
                make_pmod_vfs_path(pm->was_enabled ? 1 : 0, pm->filename, dst_path, sizeof(dst_path));
                if (write_buf_vfs(g_ops.vfs, 0, dst_path, g_ops.stage_buf, blen) != 0) {
                    g_st.state = OTA_ST_ERROR;
                    g_st.last_err = -32;
                    o_scpy(g_st.error, sizeof(g_st.error), "pmod_write");
                    return -32;
                }
                char v_sha[65];
                uint32_t v_sz = 0u;
                if (ota_sha256_vfs(g_ops.vfs, dst_path, v_sha, &v_sz) != 0 ||
                    v_sz != pm->size || !o_eq_ci(v_sha, pm->sha256)) {
                    g_st.state = OTA_ST_ERROR;
                    g_st.last_err = -33;
                    o_scpy(g_st.error, sizeof(g_st.error), "pmod_verify");
                    return -33;
                }
                sync_pmod_to_spifs_if_mirrored(pm->was_enabled ? PMOD_USB_DIR_ENABLED : PMOD_USB_DIR_DISABLED,
                                               pm->filename, g_ops.stage_buf, blen);
                if (pm->was_loaded && g_ops.pmod_usb)
                    (void)pmod_usb_temp_load(g_ops.pmod_usb, pm->filename);
                pm->applied = 1u;
                pm->need_update = 0u;
            }
        }
    }

    /* 2. Flash firmware (net_app.ptfw) */
    if (g_st.manifest.firmware.need_update) {
        ota_artifact_t *fw = &g_st.manifest.firmware;
        uint32_t blen = 0u;
        if (obtain_verified_artifact(fw, 0, &blen) != 0) {
            g_st.state = OTA_ST_ERROR;
            return -34;
        }
        if (ptfw_validate_buf(g_ops.stage_buf, blen) != 0) {
            g_st.state = OTA_ST_ERROR;
            g_st.last_err = -35;
            o_scpy(g_st.error, sizeof(g_st.error), "bad_ptfw");
            return -35;
        }
        if (!g_ops.write_flash_image ||
            g_ops.write_flash_image(ptfw_flash_offset(), g_ops.stage_buf, blen) != 0) {
            g_st.state = OTA_ST_ERROR;
            g_st.last_err = -36;
            o_scpy(g_st.error, sizeof(g_st.error), "fw_flash_err");
            return -36;
        }
        fw->applied = 1u;
        fw->need_update = 0u;
        g_st.fw_applied = 1u;
    }

    /* 3. Flash gateware (gateware.bin) if changed */
    if (g_st.manifest.gateware.need_update) {
        ota_artifact_t *gw = &g_st.manifest.gateware;
        uint32_t blen = 0u;
        if (obtain_verified_artifact(gw, 0, &blen) != 0) {
            g_st.state = OTA_ST_ERROR;
            return -37;
        }
        if (!g_ops.write_flash_image ||
            g_ops.write_flash_image(gateware_flash_offset(), g_ops.stage_buf, blen) != 0) {
            g_st.state = OTA_ST_ERROR;
            g_st.last_err = -38;
            o_scpy(g_st.error, sizeof(g_st.error), "gw_flash_err");
            return -38;
        }
        uint32_t cur_rev = g_ops.get_gw_rev ? g_ops.get_gw_rev() : 0u;
        g_st.gw_reboot_pending = 1u;
        g_st.gw_prev_rev = cur_rev;
        if (g_ops.save_cfg_gw_pending)
            (void)g_ops.save_cfg_gw_pending(1, cur_rev);
        gw->applied = 1u;
        gw->need_update = 0u;
        g_st.gw_applied = 1u;
    }

    if (has_vfs)
        (void)vfs_delete_recursive(g_ops.vfs, OTA_STAGE_DIR);

    g_st.auto_apply_armed = 0u;
    g_idle_armed = 0u;
    g_st.update_available = 0u;
    g_st.updates_needed = 0u;
    g_st.all_staged = 0u;
    g_st.cur_item[0] = 0;

    if (g_st.fw_applied && !g_st.gw_applied) {
        g_st.state = OTA_ST_REBOOTING;
        o_log("OTA APPLY OK (REBOOTING)\n");
        if (g_ops.schedule_reboot)
            g_ops.schedule_reboot(1200u);
    } else {
        g_st.state = OTA_ST_DONE;
        o_log("OTA APPLY OK\n");
    }
    return 0;
}

void ota_mgr_poll(uint32_t now_ms)
{
    if (!g_inited) return;

    if (g_st.mode == OTA_MODE_DISABLED) {
        g_cron_due = 0u;
        g_boot_checked = 0u;
        g_idle_armed = 0u;
        return;
    }

    int net_up = (g_ops.net_ready && g_ops.net_ready()) ? 1 : 0;
    if (!net_up) {
        g_ready_since_ms = 0u;
        return;
    }
    if (g_ready_since_ms == 0u)
        g_ready_since_ms = now_ms ? now_ms : 1u;

    int tls_ready = (g_ops.pmod && pmod_has_tls(g_ops.pmod)) ? 1 : 0;
    int run_scheduled = 0;
    if (!g_boot_checked && tls_ready &&
        (uint32_t)(now_ms - g_ready_since_ms) >= OTA_BOOT_CHECK_MS) {
        g_boot_checked = 1u;
        run_scheduled = 1;
    } else if (g_cron_due && tls_ready) {
        g_cron_due = 0u;
        run_scheduled = 1;
    }

    if (run_scheduled) {
        if (ota_mgr_check(0) == 0 && g_st.update_available) {
            if (g_st.mode == OTA_MODE_DOWNLOAD) {
                (void)ota_mgr_download();
            } else if (g_st.mode == OTA_MODE_APPLY) {
                if (g_ops.vfs && vfs_is_mounted(g_ops.vfs))
                    (void)ota_mgr_download();
                g_st.auto_apply_armed = 1u;
            }
        }
    }

    if (g_st.mode == OTA_MODE_APPLY && g_st.auto_apply_armed && g_st.update_available) {
        int idle = (!g_ops.stream_is_idle_or_standby || g_ops.stream_is_idle_or_standby()) ? 1 : 0;
        if (!idle) {
            g_idle_armed = 0u;
        } else if (!g_idle_armed) {
            g_idle_armed = 1u;
            g_idle_since_ms = now_ms;
        } else if ((uint32_t)(now_ms - g_idle_since_ms) >= OTA_IDLE_APPLY_MS) {
            (void)ota_mgr_apply(0);
        }
    } else {
        g_idle_armed = 0u;
    }
}

const ota_status_t *ota_mgr_status(void)
{
    return &g_st;
}

int ota_mgr_status_json(char *out, uint32_t max_len, int saved_flag, int flash_rc)
{
    if (!out || max_len == 0u) return 0;
    const char *cur_ver = g_ops.get_fw_version ? g_ops.get_fw_version() : PT_FW_VERSION;
    uint32_t cur_gw = g_ops.get_gw_rev ? g_ops.get_gw_rev() : 0u;

    uint32_t p = o_jstr(out, 0u, max_len, "{\"ok\":true,\"mode\":\"");
    p = o_jstr(out, p, max_len, ota_mode_name(g_st.mode));
    p = o_jstr(out, p, max_len, "\",\"mode_id\":");
    p = o_ju32(out, p, max_len, g_st.mode);
    p = o_jstr(out, p, max_len, ",\"hour\":");
    p = o_ju32(out, p, max_len, g_st.sched_hour);
    p = o_jstr(out, p, max_len, ",\"minute\":");
    p = o_ju32(out, p, max_len, g_st.sched_minute);
    p = o_jstr(out, p, max_len, ",\"manifest_url\":\"");
    p = o_jesc(out, p, max_len, g_st.manifest_url);
    p = o_jstr(out, p, max_len, "\",\"default_url\":\"");
    p = o_jesc(out, p, max_len, OTA_DEFAULT_URL);
    p = o_jstr(out, p, max_len, "\",\"state\":\"");
    p = o_jstr(out, p, max_len, ota_state_name(g_st.state));
    p = o_jstr(out, p, max_len, "\",\"cur_version\":\"");
    p = o_jesc(out, p, max_len, cur_ver);
    p = o_jstr(out, p, max_len, "\",\"cur_gw_rev\":\"");
    p = o_jhex8(out, p, max_len, cur_gw);
    p = o_jstr(out, p, max_len, "\",\"manifest_valid\":");
    p = o_jstr(out, p, max_len, g_st.manifest_valid ? "true" : "false");
    p = o_jstr(out, p, max_len, ",\"update_available\":");
    p = o_jstr(out, p, max_len, g_st.update_available ? "true" : "false");
    p = o_jstr(out, p, max_len, ",\"updates_needed\":");
    p = o_ju32(out, p, max_len, g_st.updates_needed);
    p = o_jstr(out, p, max_len, ",\"all_staged\":");
    p = o_jstr(out, p, max_len, g_st.all_staged ? "true" : "false");
    p = o_jstr(out, p, max_len, ",\"gw_reboot_pending\":");
    p = o_jstr(out, p, max_len, g_st.gw_reboot_pending ? "true" : "false");
    p = o_jstr(out, p, max_len, ",\"fw_applied\":");
    p = o_jstr(out, p, max_len, g_st.fw_applied ? "true" : "false");
    p = o_jstr(out, p, max_len, ",\"gw_applied\":");
    p = o_jstr(out, p, max_len, g_st.gw_applied ? "true" : "false");
    p = o_jstr(out, p, max_len, ",\"progress_done\":");
    p = o_ju32(out, p, max_len, g_st.progress_done);
    p = o_jstr(out, p, max_len, ",\"progress_total\":");
    p = o_ju32(out, p, max_len, g_st.progress_total);
    p = o_jstr(out, p, max_len, ",\"last_check_utc\":");
    p = o_ju32(out, p, max_len, (uint32_t)g_st.last_check_utc);
    p = o_jstr(out, p, max_len, ",\"last_err\":");
    p = o_ji32(out, p, max_len, g_st.last_err);
    p = o_jstr(out, p, max_len, ",\"error\":\"");
    p = o_jesc(out, p, max_len, g_st.error);
    p = o_jstr(out, p, max_len, "\",\"cur_item\":\"");
    p = o_jesc(out, p, max_len, g_st.cur_item);
    p = o_jstr(out, p, max_len, "\"");
    if (g_st.manifest_valid) {
        p = o_jstr(out, p, max_len, ",\"remote_version\":\"");
        p = o_jesc(out, p, max_len, g_st.manifest.version);
        p = o_jstr(out, p, max_len, "\",\"remote_git_rev\":\"");
        p = o_jesc(out, p, max_len, g_st.manifest.git_rev_str);
        p = o_jstr(out, p, max_len, "\",\"fw_update\":");
        p = o_jstr(out, p, max_len, g_st.manifest.firmware.need_update ? "true" : "false");
        p = o_jstr(out, p, max_len, ",\"gw_update\":");
        p = o_jstr(out, p, max_len, g_st.manifest.gateware.need_update ? "true" : "false");
        uint32_t pm_need = 0u;
        for (uint32_t i = 0u; i < g_st.manifest.pmod_count; i++) {
            if (g_st.manifest.pmods[i].need_update)
                pm_need++;
        }
        p = o_jstr(out, p, max_len, ",\"pmod_updates\":");
        p = o_ju32(out, p, max_len, pm_need);
    }
    if (saved_flag >= 0) {
        p = o_jstr(out, p, max_len, ",\"saved\":");
        p = o_jstr(out, p, max_len, saved_flag ? "true" : "false");
        if (!saved_flag) {
            p = o_jstr(out, p, max_len, ",\"flash_rc\":");
            p = o_ji32(out, p, max_len, (int32_t)flash_rc);
        }
    }
    return (int)o_jstr(out, p, max_len, "}");
}
