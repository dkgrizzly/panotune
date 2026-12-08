// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)
// Copyright (c) 2025-2026 Antonio Niño Díaz

#include "defs.h"
#include "mas.h"
#include "s3m.h"
#include "log.h"
#include "files.h"
#include "simple.h"
#include "errors.h"
#include "samples.h"

#define S3M_NOTE(a) ((((a) & 15) + ((a) >> 4) * 12) + 12)

#ifndef ID4
#define ID4(a, b, c, d) ((u32)(a) | ((u32)(b) << 8) | ((u32)(c) << 16) | ((u32)(d) << 24))
#endif

static int Load_S3M_SampleData(Sample *samp, u8 ffi)
{
    if (samp->sample_length == 0)
        return ERR_NONE;

    samp->data = Sample_AllocateData(samp->sample_length);
    if (!samp->data)
        return ERR_NOMEM;

    u16 fmt_flags = 0;
    if (ffi == 1)
        fmt_flags |= SAMPF_SIGNED;
    else if (ffi != 2)
        return ERR_UNKNOWNSAMPLE;

    Sample_ReadData_MOD(samp->data, samp->sample_length, (u8)((samp->format & SAMPF_16BIT) | fmt_flags), 0);
    Sample_Process(samp, INPUT_TYPE_S3M);
    return ERR_NONE;
}

static int Load_S3M_Sample(Sample *samp)
{
    mm_memset(samp, 0, sizeof(Sample));
    samp->msl_index = 0xFFFFu;

    u8 type = read8();
    if (type == 0)
        return ERR_NONE;

    if (type == 1)
    {
        for (u32 x = 0; x < 12; x++)
            samp->filename[x] = (char)read8();

        samp->datapointer = (u32)((read8() * 65536u + read16()) * 16u);
        samp->sample_length = read32();
        samp->loop_start = read32();
        samp->loop_end = read32();
        samp->default_volume = read8();
        samp->global_volume = 64;
        (void)read8();

        if (read8() != 0)
            return ERR_UNKNOWNSAMPLE;

        u8 flags = read8();
        samp->loop_type = (flags & 1u) ? 1u : 0u;
        samp->original_sample_length = samp->sample_length;
        samp->original_loop_start = samp->loop_start;
        samp->original_loop_end = samp->loop_end;

        samp->format = (flags & 4u) ? SAMP_FORMAT_U16 : SAMP_FORMAT_U8;
        samp->frequency = read32();
        (void)read32();
        skip8(8);
        for (u32 x = 0; x < 28; x++)
            samp->name[x] = (char)read8();

        if (read32() != ID4('S', 'C', 'R', 'S'))
            return ERR_UNKNOWNSAMPLE;
    }

    return ERR_NONE;
}

static int S3M_Waveform_To_MAS(u8 param)
{
    static const int result[4] =
    {
        MAS_WAVE_SINE,
        MAS_WAVE_DOWN_RAMP_OFFSET,
        MAS_WAVE_SQUARE_FULL,
        MAS_WAVE_RANDOM,
    };
    return result[param & 3u];
}

static u8 Sanitize_S3M_Volume_Slide(u8 param)
{
    u8 x = param >> 4;
    u8 y = param & 0xFu;
    if ((x != 0xFu) && (y != 0xFu) && (x != 0u) && (y != 0u))
        param = y;
    return param;
}

static int Empty_S3M_Pattern(Pattern *patt)
{
    mm_memset(patt, 0, sizeof(Pattern));
    if (Pattern_Alloc(patt, 1u) != ERR_NONE)
        return ERR_NOMEM;
    for (u32 row = 0; row < MAS_MAX_CHANNELS; row++)
        patt->data[row].note = 250;
    return ERR_NONE;
}

static int Load_S3M_Pattern(Pattern *patt, bool channel_enabled[MAS_MAX_CHANNELS])
{
    int clength = read16();
    mm_memset(patt, 0, sizeof(Pattern));
    patt->clength = clength;
    if (Pattern_Alloc(patt, 64u) != ERR_NONE)
        return ERR_NOMEM;

    for (int row = 0; row < 64 * MAS_MAX_CHANNELS; row++)
    {
        patt->data[row].note = 250;
        patt->data[row].vol = 255;
    }

    for (int row = 0; row < 64; row++)
    {
        u8 what;
        while ((what = read8()) != 0)
        {
            int col = what & 31;
            int z = row * MAS_MAX_CHANNELS + col;

            if (what & 32)
            {
                u8 nt = read8();
                if (nt == 255)      patt->data[z].note = 250;
                else if (nt == 254) patt->data[z].note = 254;
                else                patt->data[z].note = (u8)S3M_NOTE(nt);
                patt->data[z].inst = read8();
            }

            if (what & 64)
                patt->data[z].vol = read8();

            if (what & 128)
            {
                u8 fx = read8();
                u8 param = read8();
                char letter = (char)(fx + 64);

                if (letter == 'C')
                {
                    u32 new_row = (param & 0xFu) + (param >> 4) * 10u;
                    if (new_row < 64u)
                        param = (u8)new_row;
                    else
                    {
                        fx = 0;
                        param = 0;
                    }
                }
                else if ((letter == 'D') || (letter == 'K') || (letter == 'L') ||
                         (letter == 'N') || (letter == 'W'))
                {
                    param = Sanitize_S3M_Volume_Slide(param);
                }
                else if (letter == 'S')
                {
                    bool supported = true;
                    switch (param >> 4)
                    {
                        case 1: case 2: case 5: case 9: case 10:
                            supported = false;
                            break;
                        case 3:
                            fx = MAS_FX_EXTENDED;
                            param = (u8)((MAS_FX_EXT_VIBRATO_WAVEFORM << 4) | S3M_Waveform_To_MAS(param));
                            break;
                        case 4:
                            fx = MAS_FX_EXTENDED;
                            param = (u8)((MAS_FX_EXT_TREMOLO_WAVEFORM << 4) | S3M_Waveform_To_MAS(param));
                            break;
                        case 13:
                            if ((param & 0xFu) == 0u)
                            {
                                fx = MAS_FX_XM_SET_VOLUME;
                                param = 0;
                            }
                            break;
                        default:
                            break;
                    }
                    if (!supported)
                    {
                        fx = 0;
                        param = 0;
                    }
                }
                else if (letter == 'X')
                {
                    u32 value = (u32)param * 2u;
                    param = (u8)((value > 255u) ? 255u : value);
                }
                else if (letter == 'A')
                {
                    if (param == 0) fx = 0;
                    else fx = MAS_FX_SET_SPEED;
                }
                else if (letter == 'V')
                {
                    if (param <= 0x40u) param = (u8)(param * 2u);
                    else { fx = 0; param = 0; }
                }
                else if (letter == 'M')
                {
                    if (param > 0x40u) { fx = 0; param = 0; }
                }
                else if ((letter == 'P') || (letter == 'Y') || (letter == 'Z'))
                {
                    fx = 0;
                    param = 0;
                }

                patt->data[z].fx = fx;
                patt->data[z].param = param;
            }

            if (patt->data[z].fx == 255)
            {
                patt->data[z].fx = 0;
                patt->data[z].param = 0;
            }

            if (!channel_enabled[col])
            {
                patt->data[z].note = 250;
                patt->data[z].inst = 0;
                patt->data[z].vol = 255;
                patt->data[z].fx = 0;
                patt->data[z].param = 0;
            }
        }
    }

    return ERR_NONE;
}

static void S3M_SanitizePatterns(MAS_Module *itm)
{
    for (int p = 0; p < itm->patt_count; p++)
    {
        Pattern *patt = &itm->patterns[p];
        if (!patt->data)
            continue;
        for (int r = 0; r < patt->nrows; r++)
        {
            for (int c = 0; c < MAS_MAX_CHANNELS; c++)
            {
                u32 inst = patt->data[r * MAS_MAX_CHANNELS + c].inst;
                u32 fx = patt->data[r * MAS_MAX_CHANNELS + c].fx;
                if (fx == MAS_FX_SAMPLE_OFFSET && inst == 0)
                {
                    patt->data[r * MAS_MAX_CHANNELS + c].fx = 0;
                    patt->data[r * MAS_MAX_CHANNELS + c].param = 0;
                }
            }
        }
    }
}

static int Load_S3M(MAS_Module *mod)
{
    mm_memset(mod, 0, sizeof(MAS_Module));
    for (int x = 0; x < 28; x++)
        mod->title[x] = (char)read8();

    (void)read8();
    if (read8() != 16)
        return ERR_INVALID_MODULE;

    skip8(2);
    mod->order_count = read16();
    if (mod->order_count >= MAS_MAX_PATTERN_ORDERS)
        mod->order_count = MAS_MAX_PATTERN_ORDERS - 1;

    mod->inst_count = read16();
    mod->samp_count = mod->inst_count;
    mod->patt_count = read16();

    for (int x = 0; x < 32; x++)
        mod->channel_volume[x] = 64;

    mod->freq_mode = 0;
    mod->old_effects = true;
    mod->link_gxx = false;
    mod->restart_pos = 0;
    mod->old_mode = true;

    (void)read16();
    (void)read16();
    u16 ffi = read16();
    if (read32() != ID4('S', 'C', 'R', 'M'))
        return ERR_INVALID_MODULE;

    mod->global_volume = (u8)(read8() * 2u);
    mod->initial_speed = read8();
    mod->initial_tempo = read8();

    bool stereo = (read8() >> 7) != 0;
    (void)read8();
    u8 dp = read8();
    skip8(8 + 2);

    bool channel_enabled[32];
    for (int x = 0; x < 32; x++)
    {
        u8 chn = read8();
        if (chn & (1u << 7))
        {
            channel_enabled[x] = false;
            continue;
        }
        chn &= 127u;
        channel_enabled[x] = true;
        if (stereo)
        {
            if (chn < 8)
                mod->channel_panning[x] = (u8)clamp_u8(128 - (PANNING_SEP / 2));
            else if (chn < 16)
                mod->channel_panning[x] = (u8)clamp_u8(128 + (PANNING_SEP / 2));
        }
        else
        {
            mod->channel_panning[x] = 128;
        }
    }

    for (int x = 0; x < mod->order_count; x++)
        mod->orders[x] = read8();

    u16 *parap_inst = (u16 *)mm_alloc((size_t)(mod->inst_count ? mod->inst_count : 1u) * sizeof(u16));
    u16 *parap_patt = (u16 *)mm_alloc((size_t)(mod->patt_count ? mod->patt_count : 1u) * sizeof(u16));
    if (!parap_inst || !parap_patt)
        return ERR_NOMEM;

    for (int x = 0; x < mod->inst_count; x++)
        parap_inst[x] = read16();
    for (int x = 0; x < mod->patt_count; x++)
        parap_patt[x] = read16();

    if (dp == 252)
    {
        for (int x = 0; x < 32; x++)
        {
            u8 a = read8();
            if (a & 32)
            {
                u32 v = (a & 15u) * 16u;
                mod->channel_panning[x] = (u8)(v > 255u ? 255u : v);
            }
        }
    }
    else
    {
        for (int x = 0; x < 32; x++)
        {
            if (stereo)
                mod->channel_panning[x] = (u8)((x & 1)
                    ? clamp_u8(128 - (PANNING_SEP / 2))
                    : clamp_u8(128 + (PANNING_SEP / 2)));
            else
                mod->channel_panning[x] = 128;
        }
    }

    mod->instruments = (Instrument *)mm_calloc(mod->inst_count ? mod->inst_count : 1u, sizeof(Instrument));
    mod->samples = (Sample *)mm_calloc(mod->samp_count ? mod->samp_count : 1u, sizeof(Sample));
    mod->patterns = (Pattern *)mm_calloc(mod->patt_count ? mod->patt_count : 1u, sizeof(Pattern));
    if (!mod->instruments || !mod->samples || !mod->patterns)
        return ERR_NOMEM;

    for (int x = 0; x < mod->inst_count; x++)
    {
        file_seek_read((int)parap_inst[x] * 16, SEEK_SET);
        if (Load_S3M_Sample(&mod->samples[x]) != ERR_NONE)
            return ERR_UNKNOWNSAMPLE;

        mm_memset(&mod->instruments[x], 0, sizeof(Instrument));
        if (mod->samples[x].sample_length > 0)
        {
            mod->instruments[x].global_volume = 128;
            mod->instruments[x].is_valid = true;
            for (int y = 0; y < 120; y++)
                mod->instruments[x].notemap[y] = (u16)(y | ((x + 1) << 8));
        }
    }

    for (int x = 0; x < mod->patt_count; x++)
    {
        if (!Pattern_Is_Used(mod, (unsigned int)x) || parap_patt[x] == 0)
        {
            if (Empty_S3M_Pattern(&mod->patterns[x]) != ERR_NONE)
                return ERR_NOMEM;
            continue;
        }
        file_seek_read((int)parap_patt[x] * 16, SEEK_SET);
        if (Load_S3M_Pattern(&mod->patterns[x], channel_enabled) != ERR_NONE)
            return ERR_NOMEM;
    }

    for (int x = 0; x < mod->samp_count; x++)
    {
        file_seek_read((int)mod->samples[x].datapointer, SEEK_SET);
        int rc = Load_S3M_SampleData(&mod->samples[x], (u8)ffi);
        if (rc != ERR_NONE)
            return rc;
    }

    mm_free(parap_inst);
    mm_free(parap_patt);

    S3M_SanitizePatterns(mod);
    Sanitize_Module(mod);
    return ERR_NONE;
}
