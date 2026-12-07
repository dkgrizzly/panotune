// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room streaming LZ4 raw block decompressor (reads directly from SPI flash stream).

#include <stdint.h>

typedef uint8_t (*lz4_read_byte_fn)(void *ctx);

int lz4_decompress_stream(lz4_read_byte_fn read_byte, void *ctx,
                          uint32_t comp_size, uint8_t *dst, uint32_t max_uncomp)
{
    uint32_t in_pos = 0;
    uint32_t out_pos = 0;

    while (in_pos < comp_size) {
        uint8_t token = read_byte(ctx);
        in_pos++;

        uint32_t lit_len = (uint32_t)(token >> 4);
        if (lit_len == 15u) {
            uint8_t b;
            do {
                if (in_pos >= comp_size) return -1;
                b = read_byte(ctx);
                in_pos++;
                lit_len += b;
            } while (b == 255u);
        }

        if (in_pos + lit_len > comp_size || out_pos + lit_len > max_uncomp)
            return -2;

        for (uint32_t i = 0; i < lit_len; i++) {
            dst[out_pos++] = read_byte(ctx);
            in_pos++;
        }

        if (in_pos >= comp_size)
            break;

        if (in_pos + 2u > comp_size)
            return -3;

        uint32_t lo = read_byte(ctx);
        uint32_t hi = read_byte(ctx);
        in_pos += 2u;
        uint32_t offset = lo | (hi << 8);
        if (offset == 0u || offset > out_pos)
            return -4;

        uint32_t match_len = (uint32_t)(token & 0x0Fu) + 4u;
        if ((token & 0x0Fu) == 15u) {
            uint8_t b;
            do {
                if (in_pos >= comp_size) return -5;
                b = read_byte(ctx);
                in_pos++;
                match_len += b;
            } while (b == 255u);
        }

        if (out_pos + match_len > max_uncomp)
            return -6;

        uint32_t ref_pos = out_pos - offset;
        for (uint32_t i = 0; i < match_len; i++) {
            dst[out_pos++] = dst[ref_pos++];
        }
    }

    return (int)out_pos;
}
