// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit Test (ASan+UBSan+LSan) for jpeg.pmod and png.pmod Artwork Decoders

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pmod_loader.h"

int  jpeg_pmod_init(const pmod_kernel_api_t *api);
void jpeg_pmod_exit(void);
int  png_pmod_init(const pmod_kernel_api_t *api);
void png_pmod_exit(void);

static const pmod_image_ops_t *g_imgs[4];
static int g_img_cnt = 0;

static void m_log(const char *s) { (void)s; }
static void m_poll(void) {}
static int m_reg_img(const pmod_image_ops_t *ops)
{
    assert(g_img_cnt < 4);
    g_imgs[g_img_cnt++] = ops;
    return 0;
}

static const pmod_image_ops_t *find_img(const char *name)
{
    for (int i = 0; i < g_img_cnt; i++) {
        if (strcmp(g_imgs[i]->name, name) == 0)
            return g_imgs[i];
    }
    return 0;
}

static uint8_t *read_file_all(const char *path, uint32_t *len_out)
{
    FILE *f = fopen(path, "rb");
    assert(f != 0);
    assert(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    assert(sz > 0 && sz < 4 * 1024 * 1024);
    assert(fseek(f, 0, SEEK_SET) == 0);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != 0);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    *len_out = (uint32_t)sz;
    return buf;
}

static void unpack565(uint16_t p, int *r, int *g, int *b)
{
    *r = ((p >> 11) & 0x1F) * 255 / 31;
    *g = ((p >> 5)  & 0x3F) * 255 / 63;
    *b = (p & 0x1F) * 255 / 31;
}

static void check_quadrant_color(const uint16_t *fb, uint32_t x, uint32_t y,
                                 int er, int eg, int eb, int tol, const char *label)
{
    int r, g, b;
    unpack565(fb[y * 256u + x], &r, &g, &b);
    if (abs(r - er) > tol || abs(g - eg) > tol || abs(b - eb) > tol) {
        fprintf(stderr, "FAIL %s at (%u,%u): got RGB(%d,%d,%d) exp RGB(%d,%d,%d) tol=%d\n",
                label, x, y, r, g, b, er, eg, eb, tol);
        abort();
    }
}

static void check_4quads(const uint16_t *fb, int tol, const char *label)
{
    /* TL=Red(255,0,0), TR=Green(0,255,0), BL=Blue(0,0,255), BR=Yellow(255,255,0) */
    check_quadrant_color(fb, 64,  64,  255,   0,   0, tol, label);
    check_quadrant_color(fb, 192, 64,    0, 255,   0, tol, label);
    check_quadrant_color(fb, 64,  192,   0,   0, 255, tol, label);
    check_quadrant_color(fb, 192, 192, 255, 255,   0, tol, label);
}

static void check_step_equivalence(const pmod_image_ops_t *ops, const uint8_t *raw, uint32_t flen,
                                   const uint16_t *expected_fb, uint32_t scratch_sz, const char *label)
{
    assert(ops->ops_size >= sizeof(pmod_image_ops_t));
    assert(ops->decode_begin != 0 && ops->decode_step != 0);
    void *scratch2 = malloc(scratch_sz);
    uint16_t *fb2  = (uint16_t *)malloc(256u * 256u * 2u);
    assert(scratch2 != 0 && fb2 != 0);
    assert(ops->decode_begin(raw, flen, fb2, 256u, 256u, scratch2, scratch_sz) == 0);
    int steps = 0;
    int rc;
    while ((rc = ops->decode_step(scratch2)) > 0)
        steps++;
    assert(rc == 0);
    assert(steps > 1);
    if (memcmp(expected_fb, fb2, 256u * 256u * 2u) != 0) {
        fprintf(stderr, "FAIL %s: incremental decode_step output differed from decode_rgb565\n", label);
        abort();
    }
    free(fb2);
    free(scratch2);
}

static void run_cmd(const char *cmd)
{
    int rc = system(cmd);
    assert(rc == 0);
}

int main(void)
{
    pmod_kernel_api_t api;
    memset(&api, 0, sizeof(api));
    api.abi_ver        = PMOD_ABI_VER;
    api.api_size       = (uint32_t)sizeof(api);
    api.log_puts       = m_log;
    api.net_poll_rx    = m_poll;
    api.register_image = m_reg_img;

    assert(jpeg_pmod_init(&api) == 0);
    assert(png_pmod_init(&api) == 0);

    const pmod_image_ops_t *jpg = find_img("jpeg");
    const pmod_image_ops_t *png = find_img("png");
    assert(jpg != 0 && png != 0);

    uint32_t scratch_sz = 2u * 1024u * 1024u;
    void *scratch = malloc(scratch_sz);
    uint16_t *fb = (uint16_t *)malloc(256u * 256u * 2u);
    assert(scratch != 0 && fb != 0);

    /* Create base 256x256 4-quadrant PPM in /tmp */
    run_cmd("convert -size 256x256 xc:none "
            "-fill '#ff0000' -draw 'rectangle 0,0 127,127' "
            "-fill '#00ff00' -draw 'rectangle 128,0 255,127' "
            "-fill '#0000ff' -draw 'rectangle 0,128 127,255' "
            "-fill '#ffff00' -draw 'rectangle 128,128 255,255' "
            "/tmp/pt_quad256.ppm");

    /* JPEG cases */
    const struct { const char *cmd; const char *path; const char *name; int gray; } jcases[] = {
        {"convert /tmp/pt_quad256.ppm -sampling-factor 4:2:0 -quality 95 /tmp/pt_j420.jpg",
         "/tmp/pt_j420.jpg", "jpeg_420", 0},
        {"convert /tmp/pt_quad256.ppm -sampling-factor 4:2:2 -quality 95 /tmp/pt_j422.jpg",
         "/tmp/pt_j422.jpg", "jpeg_422", 0},
        {"convert /tmp/pt_quad256.ppm -sampling-factor 4:4:4 -quality 95 /tmp/pt_j444.jpg",
         "/tmp/pt_j444.jpg", "jpeg_444", 0},
        {"convert /tmp/pt_quad256.ppm -colorspace Gray -quality 95 /tmp/pt_jgray.jpg",
         "/tmp/pt_jgray.jpg", "jpeg_gray", 1},
        {"convert /tmp/pt_quad256.ppm -sampling-factor 4:2:0 -define jpeg:restart-interval=4 -quality 95 /tmp/pt_jdri.jpg",
         "/tmp/pt_jdri.jpg", "jpeg_dri", 0},
        {"convert /tmp/pt_quad256.ppm -sampling-factor 4:2:0 -interlace Plane -quality 95 /tmp/pt_jprog.jpg",
         "/tmp/pt_jprog.jpg", "jpeg_prog", 0},
    };
    for (size_t i = 0; i < sizeof(jcases) / sizeof(jcases[0]); i++) {
        run_cmd(jcases[i].cmd);
        uint32_t flen = 0u;
        uint8_t *raw = read_file_all(jcases[i].path, &flen);
        assert(jpg->probe(raw, flen) == 1);
        assert(png->probe(raw, flen) == 0);
        int rc = jpg->decode_rgb565(raw, flen, fb, 256u, 256u, scratch, scratch_sz);
        assert(rc == 0);
        check_step_equivalence(jpg, raw, flen, fb, scratch_sz, jcases[i].name);
        if (!jcases[i].gray) {
            check_4quads(fb, 20, jcases[i].name);
        } else {
            /* Luminance spot check */
            int r, g, b;
            unpack565(fb[192u * 256u + 192u], &r, &g, &b); /* Yellow luma ~226 > Blue luma ~29 */
            int r2, g2, b2;
            unpack565(fb[192u * 256u + 64u], &r2, &g2, &b2);
            assert(r > r2 + 120);
        }
        free(raw);
    }

    /* Non-square JPEG 256x160 -> letterboxed vertically on black */
    run_cmd("convert -size 256x160 xc:'#ff0000' -fill '#00ff00' -draw 'rectangle 128,0 255,159' /tmp/pt_jrect.jpg");
    {
        uint32_t flen = 0u;
        uint8_t *raw = read_file_all("/tmp/pt_jrect.jpg", &flen);
        assert(jpg->decode_rgb565(raw, flen, fb, 256u, 256u, scratch, scratch_sz) == 0);
        check_quadrant_color(fb, 128, 10,  0, 0, 0, 4, "jpeg_rect_top_bar");
        check_quadrant_color(fb, 128, 245, 0, 0, 0, 4, "jpeg_rect_bot_bar");
        check_quadrant_color(fb, 64,  128, 255, 0, 0, 20, "jpeg_rect_left");
        check_quadrant_color(fb, 192, 128, 0, 255, 0, 20, "jpeg_rect_right");
        free(raw);
    }

    /* PNG cases */
    const char *pcases[][2] = {
        {"convert /tmp/pt_quad256.ppm -define png:color-type=2 /tmp/pt_prgb24.png", "/tmp/pt_prgb24.png"},
        {"convert /tmp/pt_quad256.ppm -define png:color-type=6 /tmp/pt_prgba.png", "/tmp/pt_prgba.png"},
        {"convert /tmp/pt_quad256.ppm -colors 16 PNG8:/tmp/pt_p8.png", "/tmp/pt_p8.png"},
        {"convert /tmp/pt_quad256.ppm -depth 16 -define png:color-type=2 /tmp/pt_p16.png", "/tmp/pt_p16.png"},
        {"convert /tmp/pt_quad256.ppm -interlace PNG -define png:color-type=2 /tmp/pt_padam7.png", "/tmp/pt_padam7.png"},
    };
    for (size_t i = 0; i < sizeof(pcases) / sizeof(pcases[0]); i++) {
        run_cmd(pcases[i][0]);
        uint32_t flen = 0u;
        uint8_t *raw = read_file_all(pcases[i][1], &flen);
        assert(png->probe(raw, flen) == 1);
        assert(jpg->probe(raw, flen) == 0);
        assert(png->decode_rgb565(raw, flen, fb, 256u, 256u, scratch, scratch_sz) == 0);
        check_step_equivalence(png, raw, flen, fb, scratch_sz, pcases[i][1]);
        check_4quads(fb, 10, pcases[i][1]);
        free(raw);
    }

    /* PNG RGBA with transparent border (composited onto black) + 8-bit grayscale + 160x256 pillarbox */
    run_cmd("convert -size 256x256 xc:none -fill '#00ffff' -draw 'rectangle 32,32 223,223' /tmp/pt_palpha.png");
    {
        uint32_t flen = 0u;
        uint8_t *raw = read_file_all("/tmp/pt_palpha.png", &flen);
        assert(png->decode_rgb565(raw, flen, fb, 256u, 256u, scratch, scratch_sz) == 0);
        check_quadrant_color(fb, 10,  10,  0,   0,   0,   4, "png_alpha_border");
        check_quadrant_color(fb, 128, 128, 0, 255, 255,   8, "png_alpha_center");
        free(raw);
    }

    run_cmd("convert -size 160x256 xc:'#ff00ff' /tmp/pt_prect.png");
    {
        uint32_t flen = 0u;
        uint8_t *raw = read_file_all("/tmp/pt_prect.png", &flen);
        assert(png->decode_rgb565(raw, flen, fb, 256u, 256u, scratch, scratch_sz) == 0);
        check_quadrant_color(fb, 10,  128, 0,   0,   0,   4, "png_rect_left_bar");
        check_quadrant_color(fb, 245, 128, 0,   0,   0,   4, "png_rect_right_bar");
        check_quadrant_color(fb, 128, 128, 255, 0, 255,   8, "png_rect_center");
        free(raw);
    }

    run_cmd("convert /tmp/pt_quad256.ppm -colorspace Gray -define png:color-type=0 /tmp/pt_pgray.png");
    {
        uint32_t flen = 0u;
        uint8_t *raw = read_file_all("/tmp/pt_pgray.png", &flen);
        assert(png->decode_rgb565(raw, flen, fb, 256u, 256u, scratch, scratch_sz) == 0);
        int r1, g1, b1, r2, g2, b2;
        unpack565(fb[192u * 256u + 192u], &r1, &g1, &b1);
        unpack565(fb[192u * 256u + 64u],  &r2, &g2, &b2);
        assert(r1 > r2 + 120);
        free(raw);
    }

    /* Truncated / corrupt inputs return clean errors */
    static const uint8_t bad_jpg[16] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F'};
    static const uint8_t bad_png[16] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13};
    assert(jpg->decode_rgb565(bad_jpg, sizeof(bad_jpg), fb, 256u, 256u, scratch, scratch_sz) < 0);
    assert(png->decode_rgb565(bad_png, sizeof(bad_png), fb, 256u, 256u, scratch, scratch_sz) < 0);

    jpeg_pmod_exit();
    png_pmod_exit();
    free(fb);
    free(scratch);
    printf("PASS: test_img_unit verified baseline/progressive JPEG (4:2:0,4:2:2,4:4:4,gray,DRI,rect) and PNG (RGB24,RGBA,PNG8,Gray,RGB16,Adam7,rect).\n");
    return 0;
}
