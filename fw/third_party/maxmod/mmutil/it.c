// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008, Mukunda Johnson (mukunda@maxmod.org)
// Copyright (c) 2025-2026 Antonio Niño Díaz

#include "defs.h"
#include "mas.h"
#include "it.h"
#include "files.h"
#include "log.h"
#include "errors.h"
#include "samples.h"

#ifndef ID4
#define ID4(a, b, c, d) ((u32)(a) | ((u32)(b) << 8) | ((u32)(c) << 16) | ((u32)(d) << 24))
#endif

static bool Load_IT_Envelope(Instrument_Envelope *env, bool unsign)
{
    bool env_loop = false;
    bool env_sus = false;
    bool env_enabled = false;
    bool env_filter = false;

    mm_memset(env, 0, sizeof(Instrument_Envelope));

    u8 a = read8();
    if (a & 1u) env_enabled = true;
    if (!(a & 2u)) { env->loop_start = 255; env->loop_end = 255; }
    else env_loop = true;
    if (!(a & 4u)) { env->sus_start = 255; env->sus_end = 255; }
    else env_sus = true;
    if (a & 128u) { unsign = false; env_filter = true; env->env_filter = env_filter; }

    u8 node_count = read8();
    if (node_count != 0)
        env->env_valid = true;
    env->node_count = (node_count > 25u) ? 25u : node_count;

    if (env_loop)
    {
        env->loop_start = read8();
        env->loop_end = read8();
    }
    else
        skip8(2);

    if (env_sus)
    {
        env->sus_start = read8();
        env->sus_end = read8();
    }
    else
        skip8(2);

    for (int x = 0; x < 25; x++)
    {
        env->node_y[x] = read8();
        if (unsign)
            env->node_y[x] = (u8)(env->node_y[x] + 32u);
        env->node_x[x] = read16();
    }

    (void)read8();
    env->env_enabled = env_enabled;
    return env_enabled;
}

static int Load_IT_Instrument(Instrument *inst)
{
    mm_memset(inst, 0, sizeof(Instrument));
    inst->is_valid = true;

    skip8(17);
    inst->nna = read8();
    inst->dct = read8();
    inst->dca = read8();

    u16 fadeout = read16();
    if (fadeout > 255) fadeout = 255;
    inst->fadeout = fadeout;

    (void)read8();
    (void)read8();

    inst->global_volume = read8();

    u8 pan = read8();
    if (pan & (1u << 7))
    {
        inst->setpan = 0;
    }
    else
    {
        pan = (u8)((pan & 127u) * 2u);
        if (pan > 127u) pan = 127u;
        inst->setpan = (u8)(pan | (1u << 7));
    }

    inst->random_volume = read8();
    (void)read8();
    (void)read16();
    (void)read8();
    skip8(1);

    for (int x = 0; x < 26; x++)
        inst->name[x] = (char)read8();

    skip8(6);

    for (int x = 0; x < 120; x++)
        inst->notemap[x] = read16();

    inst->env_flags = 0;
    (void)Load_IT_Envelope(&inst->envelope_volume, false);
    if (inst->envelope_volume.env_valid)
        inst->env_flags |= MAS_INSTR_FLAG_VOL_ENV_EXISTS;
    if (inst->envelope_volume.env_enabled)
        inst->env_flags |= MAS_INSTR_FLAG_VOL_ENV_ENABLED;

    (void)Load_IT_Envelope(&inst->envelope_pan, true);
    if (inst->envelope_pan.env_valid)
        inst->env_flags |= MAS_INSTR_FLAG_PAN_ENV_EXISTS;
    if (inst->envelope_pan.env_enabled)
        inst->env_flags |= MAS_INSTR_FLAG_PAN_ENV_ENABLED;

    (void)Load_IT_Envelope(&inst->envelope_pitch, true);
    if (inst->envelope_pitch.env_valid)
        inst->env_flags |= MAS_INSTR_FLAG_PITCH_ENV_EXISTS;
    if (inst->envelope_pitch.env_enabled)
        inst->env_flags |= MAS_INSTR_FLAG_PITCH_ENV_ENABLED;

    skip8(7);
    return 0;
}

static void Create_IT_Instrument(Instrument *inst, int sample)
{
    mm_memset(inst, 0, sizeof(Instrument));
    inst->is_valid = true;
    inst->global_volume = 128;
    for (int x = 0; x < 120; x++)
        inst->notemap[x] = (u16)(x + sample * 256);
}

static int Load_IT_Sample(Sample *samp)
{
    mm_memset(samp, 0, sizeof(Sample));
    samp->msl_index = 0xFFFFu;

    if (read32() != ID4('I', 'M', 'P', 'S'))
        return ERR_UNKNOWNSAMPLE;

    for (int x = 0; x < 12; x++)
        samp->filename[x] = (char)read8();

    if (read8() != 0)
        return ERR_UNKNOWNSAMPLE;

    samp->global_volume = read8();
    u8 flg = read8();

    bool bit16 = (flg & 2u) != 0;
    bool hasloop = (flg & 16u) != 0;
    bool pingpong = (flg & 64u) != 0;

    samp->default_volume = read8();
    for (int x = 0; x < 26; x++)
        samp->name[x] = (char)read8();

    bool samp_unsigned = false;
    u8 cvt = read8();

    u8 pan = read8();
    if (pan & (1u << 7))
    {
        pan = (u8)((pan & 127u) * 2u);
        if (pan > 127u) pan = 127u;
        samp->default_panning = (u8)(pan | (1u << 7));
    }
    else
    {
        samp->default_panning = 0;
    }

    if (!(cvt & 1u))
        samp_unsigned = true;

    samp->it_compression = 0;
    if (flg & (1u << 3))
        samp->it_compression = (cvt & (1u << 2)) ? 0x0215u : 0x0214u;
    else
    {
        if (!bit16 && cvt == 0xFFu)
            return ERR_UNKNOWNSAMPLE;
        if (cvt & (1u << 1))
            return ERR_UNKNOWNSAMPLE;
    }

    u32 samp_length = read32();
    u32 loop_start = read32();
    u32 loop_end = read32();
    u32 c5spd = read32();

    samp->frequency = c5spd;
    samp->sample_length = samp_length;
    samp->loop_start = loop_start;
    samp->loop_end = loop_end;
    samp->original_sample_length = samp_length;
    samp->original_loop_start = loop_start;
    samp->original_loop_end = loop_end;

    (void)read32();
    (void)read32();

    u32 data_address = read32();
    samp->vibspeed = read8();
    samp->vibdepth = read8();
    samp->vibrate = read8();
    samp->vibtype = read8();
    samp->datapointer = data_address;

    samp->loop_type = hasloop ? (pingpong ? 2u : 1u) : 0u;
    samp->format = (u8)((bit16 ? SAMPF_16BIT : 0u) | (samp_unsigned ? 0u : SAMPF_SIGNED));
    if (samp->sample_length == 0)
        samp->loop_type = 0;

    return 0;
}

static int Load_IT_SampleData(Sample *samp)
{
    if (samp->sample_length == 0)
        return 0;

    samp->data = Sample_AllocateData(samp->sample_length);
    if (!samp->data)
        return ERR_NOMEM;
    Sample_ReadData_MOD(samp->data, samp->sample_length, samp->format, samp->it_compression);
    Sample_Process(samp, INPUT_TYPE_IT);
    return 0;
}

static int Empty_IT_Pattern(Pattern *patt)
{
    mm_memset(patt, 0, sizeof(Pattern));
    if (Pattern_Alloc(patt, 64u) != ERR_NONE)
        return ERR_NOMEM;
    for (int x = 0; x < patt->nrows * MAS_MAX_CHANNELS; x++)
    {
        patt->data[x].note = 250;
        patt->data[x].vol = 255;
    }
    return ERR_NONE;
}

static int IT_Waveform_To_MAS(u8 param)
{
    static const int result[4] =
    {
        MAS_WAVE_SINE_CONTINUE,
        MAS_WAVE_DOWN_RAMP_NORMAL_CONTINUE,
        MAS_WAVE_SQUARE_HALF_CONTINUE,
        MAS_WAVE_RANDOM,
    };
    if (param & 0xCu)
        param = 0;
    return result[param & 3u];
}

static int Load_IT_Pattern(Pattern *patt, bool channel_enabled[MAS_MAX_CHANNELS])
{
    u8 old_maskvar[MAS_MAX_CHANNELS];
    u8 old_note[MAS_MAX_CHANNELS];
    u8 old_inst[MAS_MAX_CHANNELS];
    u8 old_vol[MAS_MAX_CHANNELS];
    u8 old_fx[MAS_MAX_CHANNELS];
    u8 old_param[MAS_MAX_CHANNELS];

    for (int i = 0; i < MAS_MAX_CHANNELS; i++)
    {
        old_maskvar[i] = 0;
        old_note[i] = 250;
        old_inst[i] = 0;
        old_vol[i] = 255;
        old_fx[i] = 0;
        old_param[i] = 0;
    }

    mm_memset(patt, 0, sizeof(Pattern));
    int clength = read16();
    u16 nrows = read16();
    if (nrows > MAX_ROWS)
        nrows = MAX_ROWS;
    skip8(4);
    patt->clength = clength;

    if (Pattern_Alloc(patt, nrows) != ERR_NONE)
        return ERR_NOMEM;

    for (int x = 0; x < patt->nrows * MAS_MAX_CHANNELS; x++)
    {
        patt->data[x].note = 250;
        patt->data[x].vol = 255;
    }

    for (int x = 0; x < patt->nrows; x++)
    {
        for (;;)
        {
            u8 chanvar = read8();
            if (chanvar == 0)
                break;

            u8 chan = (u8)((chanvar - 1u) & 63u);
            if (chan >= MAS_MAX_CHANNELS)
                return ERR_MANYCHANNELS;

            if (chanvar & 128u)
                old_maskvar[chan] = read8();

            u8 maskvar = old_maskvar[chan];
            int idx = x * MAS_MAX_CHANNELS + chan;

            if (maskvar & 1u)
            {
                old_note[chan] = read8();
                patt->data[idx].note = old_note[chan];
            }
            if (maskvar & 2u)
            {
                old_inst[chan] = read8();
                patt->data[idx].inst = old_inst[chan];
            }
            if (maskvar & 4u)
            {
                old_vol[chan] = read8();
                patt->data[idx].vol = old_vol[chan];
            }
            if (maskvar & 8u)
            {
                u8 fx = read8();
                u8 param = read8();
                char letter = (char)(fx + 64);

                if (letter == 'I' || letter == 'P' || letter == 'Y' || letter == 'Z' || letter > 'Z')
                {
                    fx = 0;
                    param = 0;
                }
                else if (letter == 'A')
                {
                    if (param == 0) fx = 0;
                    else fx = MAS_FX_SET_SPEED;
                }
                else if (letter == 'M')
                {
                    if (param > 0x40u) { fx = 0; param = 0; }
                }
                else if (letter == 'V')
                {
                    if (param > 0x80u) { fx = 0; param = 0; }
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
                            param = (u8)((MAS_FX_EXT_VIBRATO_WAVEFORM << 4) | IT_Waveform_To_MAS(param));
                            break;
                        case 4:
                            fx = MAS_FX_EXTENDED;
                            param = (u8)((MAS_FX_EXT_TREMOLO_WAVEFORM << 4) | IT_Waveform_To_MAS(param));
                            break;
                        case 7:
                            if ((param & 0xFu) < 3u || (param & 0xFu) == 13u || (param & 0xFu) == 14u)
                                supported = false;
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

                old_fx[chan] = fx;
                old_param[chan] = param;
                patt->data[idx].fx = fx;
                patt->data[idx].param = param;
            }

            if (maskvar & 16u) patt->data[idx].note  = old_note[chan];
            if (maskvar & 32u) patt->data[idx].inst  = old_inst[chan];
            if (maskvar & 64u) patt->data[idx].vol   = old_vol[chan];
            if (maskvar & 128u)
            {
                patt->data[idx].fx    = old_fx[chan];
                patt->data[idx].param = old_param[chan];
            }

            if (!channel_enabled[chan])
            {
                patt->data[idx].note  = 250;
                patt->data[idx].inst  = 0;
                patt->data[idx].vol   = 255;
                patt->data[idx].fx    = 0;
                patt->data[idx].param = 0;
            }
        }
    }

    return ERR_NONE;
}

static void IT_SanitizePatterns(MAS_Module *itm)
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
                u32 param = patt->data[r * MAS_MAX_CHANNELS + c].param;

                if (fx == MAS_FX_SAMPLE_OFFSET)
                {
                    if (inst == 0 || inst > itm->samp_count)
                    {
                        patt->data[r * MAS_MAX_CHANNELS + c].fx = 0;
                        patt->data[r * MAS_MAX_CHANNELS + c].param = 0;
                    }
                    else
                    {
                        Sample *samp = &itm->samples[inst - 1];
                        u32 offset = param * 256u;
                        u32 end_point = (samp->original_loop_end != 0u)
                                      ? samp->original_loop_end
                                      : samp->original_sample_length;
                        if (offset >= end_point)
                        {
                            patt->data[r * MAS_MAX_CHANNELS + c].fx = 0;
                            patt->data[r * MAS_MAX_CHANNELS + c].param = 0;
                        }
                    }
                }
            }
        }
    }
}

static int Load_IT(MAS_Module *itm)
{
    mm_memset(itm, 0, sizeof(MAS_Module));

    if (read32() != ID4('I', 'M', 'P', 'M'))
        return ERR_INVALID_MODULE;

    for (int x = 0; x < 28; x++)
        itm->title[x] = (char)read8();

    itm->order_count = read16();
    if (itm->order_count >= MAS_MAX_PATTERN_ORDERS)
        itm->order_count = MAS_MAX_PATTERN_ORDERS - 1;

    itm->inst_count = read16();
    itm->samp_count = read16();
    itm->patt_count = read16();

    (void)read16();
    (void)read16();

    u16 w = read16();
    itm->stereo = (w & 1u) != 0;
    bool instr_mode = (w & 4u) != 0;
    itm->inst_mode = instr_mode;
    itm->freq_mode = (w & 8u) ? 1u : 0u;
    itm->old_effects = (w & 16u) != 0;
    itm->link_gxx = (w & 32u) != 0;

    skip8(2);
    itm->global_volume = read8();
    (void)read8();
    itm->initial_speed = read8();
    itm->initial_tempo = read8();

    bool channel_enabled[MAS_MAX_CHANNELS];
    skip8(12);

    for (int i = 0; i < 64; i++)
    {
        u8 pan = read8();
        if (i >= MAS_MAX_CHANNELS)
            continue;
        if (pan & 128u)
        {
            channel_enabled[i] = false;
            itm->channel_panning[i] = 32;
            continue;
        }
        pan &= 127u;
        channel_enabled[i] = true;
        if (pan == 100u || pan > 64u)
            pan = 32u;
        itm->channel_panning[i] = (pan == 64u) ? 255u : (u8)(pan * 4u);
    }

    for (int x = 0; x < 64; x++)
    {
        u8 b = read8();
        if (x < MAS_MAX_CHANNELS)
            itm->channel_volume[x] = b;
    }

    for (int x = 0; x < itm->order_count; x++)
        itm->orders[x] = read8();

    u32 *parap_inst = (u32 *)mm_alloc((size_t)(itm->inst_count ? itm->inst_count : 1u) * sizeof(u32));
    u32 *parap_samp = (u32 *)mm_alloc((size_t)(itm->samp_count ? itm->samp_count : 1u) * sizeof(u32));
    u32 *parap_patt = (u32 *)mm_alloc((size_t)(itm->patt_count ? itm->patt_count : 1u) * sizeof(u32));
    if (!parap_inst || !parap_samp || !parap_patt)
        return ERR_NOMEM;

    for (int x = 0; x < itm->inst_count; x++) parap_inst[x] = read32();
    for (int x = 0; x < itm->samp_count; x++) parap_samp[x] = read32();
    for (int x = 0; x < itm->patt_count; x++) parap_patt[x] = read32();

    itm->samples = (Sample *)mm_calloc(itm->samp_count ? itm->samp_count : 1u, sizeof(Sample));
    itm->patterns = (Pattern *)mm_calloc(itm->patt_count ? itm->patt_count : 1u, sizeof(Pattern));
    if (!itm->samples || !itm->patterns)
        return ERR_NOMEM;

    if (instr_mode)
    {
        itm->instruments = (Instrument *)mm_calloc(itm->inst_count ? itm->inst_count : 1u, sizeof(Instrument));
        if (!itm->instruments)
            return ERR_NOMEM;
        for (int x = 0; x < itm->inst_count; x++)
        {
            file_seek_read((int)parap_inst[x], SEEK_SET);
            (void)Load_IT_Instrument(&itm->instruments[x]);
        }
    }

    for (int x = 0; x < itm->samp_count; x++)
    {
        file_seek_read((int)parap_samp[x], SEEK_SET);
        int rc = Load_IT_Sample(&itm->samples[x]);
        if (rc != 0)
            return rc;
    }

    if (!instr_mode)
    {
        itm->inst_count = itm->samp_count;
        itm->instruments = (Instrument *)mm_calloc(itm->inst_count ? itm->inst_count : 1u, sizeof(Instrument));
        if (!itm->instruments)
            return ERR_NOMEM;
        for (int x = 0; x < itm->samp_count; x++)
        {
            if (itm->samples[x].sample_length > 0)
                Create_IT_Instrument(&itm->instruments[x], x + 1);
        }
    }

    for (int x = 0; x < itm->patt_count; x++)
    {
        if (!Pattern_Is_Used(itm, (unsigned int)x) || parap_patt[x] == 0)
        {
            if (Empty_IT_Pattern(&itm->patterns[x]) != ERR_NONE)
                return ERR_NOMEM;
            continue;
        }
        file_seek_read((int)parap_patt[x], SEEK_SET);
        int ret = Load_IT_Pattern(&itm->patterns[x], channel_enabled);
        if (ret != ERR_NONE)
            return ret;
    }

    for (int x = 0; x < itm->samp_count; x++)
    {
        file_seek_read((int)itm->samples[x].datapointer, SEEK_SET);
        int rc = Load_IT_SampleData(&itm->samples[x]);
        if (rc != 0)
            return rc;
    }

    mm_free(parap_inst);
    mm_free(parap_samp);
    mm_free(parap_patt);

    IT_SanitizePatterns(itm);
    Sanitize_Module(itm);
    return ERR_NONE;
}
