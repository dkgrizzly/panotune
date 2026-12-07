// SPDX-License-Identifier: GPL-3.0-or-later
// Sample Loadable Codec Module (sample_codec.pmod) Verified via Kernel Export Table

#include "pmod_loader.h"

static int sample_probe(const uint8_t *hdr, uint32_t len)
{
    return (len >= 4u && hdr[0] == 'R' && hdr[1] == 'I') ? 1 : 0;
}

static const pmod_codec_ops_t g_sample_codec = {
    .name  = "sample_wav",
    .probe = sample_probe
};

static const uint8_t g_test_vec[4] = { 0x50u, 0x4Du, 0x4Fu, 0x44u }; // "PMOD"

int pmod_init(const pmod_kernel_api_t *api)
{
    if (!api || api->abi_ver != PMOD_ABI_VER)
        return -1;
    uint32_t c = api->crc32(g_test_vec, 4u);
    if (c == 0u)
        return -2;
    api->log_puts("SAMPLE_PMOD INIT OK\n");
    return api->register_codec(&g_sample_codec);
}

void pmod_exit(void)
{
}
