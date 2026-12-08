// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)
// Copyright (c) 2025-2026 Antonio Niño Díaz

#include "defs.h"
#include "mas.h"
#include "xm.h"
#include "files.h"
#include "log.h"
#include "simple.h"
#include "errors.h"
#include "samples.h"

#ifndef ID4
#define ID4(a, b, c, d) ((u32)(a) | ((u32)(b) << 8) | ((u32)(c) << 16) | ((u32)(d) << 24))
#endif

static u32 Get_XM_Frequency(s8 relnote, s8 finetune)
{
    static const u32 xm_semi_q16[12] = {
        548077568u, 580667956u, 615196270u, 651777743u,
        690534465u, 731595781u, 775098730u, 821188499u,
        870018908u, 921752924u, 976563206u, 1034632676u
    };
    static const u16 xm_ft_q15[17] = {
        32768u, 32887u, 33005u, 33125u, 33245u, 33365u, 33486u, 33607u,
        33728u, 33850u, 33973u, 34095u, 34219u, 34343u, 34467u, 34591u, 34716u
    };

    int step = (int)relnote * 128 + (int)finetune;
    int oct = 0;
    while (step < 0)
    {
        oct--;
        step += 1536;
    }
    while (step >= 1536)
    {
        oct++;
        step -= 1536;
    }
    int semi = step >> 7;
    int ft = step & 127;
    int idx = ft >> 3;
    int frac = ft & 7;
    u32 ft_scale = (u32)xm_ft_q15[idx] + (u32)(((xm_ft_q15[idx + 1] - xm_ft_q15[idx]) * frac) >> 3);

    u64 prod = (u64)xm_semi_q16[semi] * (u64)ft_scale;
    u32 freq = (u32)(prod >> 31);
    if (oct > 0)
        freq <<= (oct > 10) ? 10 : oct;
    else if (oct < 0)
        freq >>= (-oct > 16) ? 16 : -oct;
    if (freq < 100u)
        freq = 100u;
    return freq;
}

static int Load_XM_Instrument(Instrument *inst, MAS_Module *mas, u8 *p_nextsample)
{
    int ns = *p_nextsample;
    bool samp_stereo[64];

    mm_memset(inst, 0, sizeof(Instrument));

    u32 inst_headstart = (u32)file_tell_read();
    u32 inst_size = read32();

    for (int x = 0; x < 22; x++)
        inst->name[x] = (char)read8();

    (void)read8();
    int nsamples = read16();
    if (nsamples > 64)
        return ERR_TOOMANYSAMPLES;

    if (nsamples > 0)
    {
        inst->is_valid = true;
        u32 samp_headsize = read32();

        for (int x = 0; x < 96; x++)
            inst->notemap[x + 12] = (u16)(((read8() + ns + 1) << 8) | (x + 12));
        for (int x = 0; x < 12; x++)
            inst->notemap[x] = (u16)((inst->notemap[12] & 0xFF00u) | (u16)x);
        for (int x = 96; x < 120; x++)
            inst->notemap[x] = (u16)((inst->notemap[12] & 0xFF00u) | (u16)x);

        for (int x = 0; x < 12; x++)
        {
            inst->envelope_volume.node_x[x] = read16();
            inst->envelope_volume.node_y[x] = (u8)read16();
        }
        for (int x = 0; x < 12; x++)
        {
            inst->envelope_pan.node_x[x] = read16();
            inst->envelope_pan.node_y[x] = (u8)read16();
        }

        inst->global_volume = 128;
        inst->envelope_volume.node_count = read8();
        inst->envelope_pan.node_count = read8();
        inst->envelope_volume.sus_start = inst->envelope_volume.sus_end = read8();
        inst->envelope_volume.loop_start = read8();
        inst->envelope_volume.loop_end = read8();
        inst->envelope_pan.sus_start = inst->envelope_pan.sus_end = read8();
        inst->envelope_pan.loop_start = read8();
        inst->envelope_pan.loop_end = read8();

        u8 volbits = read8();
        u8 panbits = read8();
        inst->env_flags = 0;
        if (volbits & 1)
            inst->env_flags |= MAS_INSTR_FLAG_VOL_ENV_EXISTS | MAS_INSTR_FLAG_VOL_ENV_ENABLED;
        if (panbits & 1)
            inst->env_flags |= MAS_INSTR_FLAG_PAN_ENV_EXISTS | MAS_INSTR_FLAG_PAN_ENV_ENABLED;

        if (!(volbits & 2))
            inst->envelope_volume.sus_start = inst->envelope_volume.sus_end = 255;
        if (!(panbits & 2))
            inst->envelope_pan.sus_start = inst->envelope_pan.sus_end = 255;
        if (!(volbits & 4))
            inst->envelope_volume.loop_start = inst->envelope_volume.loop_end = 255;
        if (!(panbits & 4))
            inst->envelope_pan.loop_start = inst->envelope_pan.loop_end = 255;

        u8 vibtype = read8();
        u16 vibsweep = (u16)(32768u / ((u32)read8() + 1u));
        u8 vibdepth = read8();
        u8 vibrate = read8();
        inst->fadeout = read16() / 32u;
        file_seek_read((int)(inst_headstart + inst_size), SEEK_SET);

        for (int x = 0; x < nsamples; x++)
        {
            if (ns + x >= 256)
                return ERR_TOOMANYSAMPLES;
            u32 samp_headstart = (u32)file_tell_read();
            Sample *samp = &mas->samples[ns + x];

            mm_memset(samp, 0, sizeof(Sample));
            samp->msl_index = 0xFFFFu;
            samp->sample_length = read32();
            samp->loop_start = read32();
            samp->loop_end = read32() + samp->loop_start;
            samp->default_volume = read8();
            samp->global_volume = 64;

            samp->vibtype = vibtype;
            samp->vibdepth = vibdepth;
            samp->vibspeed = vibrate;
            samp->vibrate = vibsweep;

            s8 finetune = (s8)read8();
            u8 flags = read8();
            samp->default_panning = (u8)((read8() >> 1) | 128u);
            s8 relnote = (s8)read8();
            (void)read8();

            for (int y = 0; y < 22; y++)
            {
                samp->name[y] = (char)read8();
                if (y < 12)
                    samp->filename[y] = samp->name[y];
            }

            samp->frequency = Get_XM_Frequency(relnote, finetune);

            bool stereo = (flags & (1u << 5)) != 0;
            samp_stereo[x] = stereo;
            samp->format = (flags & 16u) ? SAMP_FORMAT_U16 : SAMP_FORMAT_U8;
            if (samp->format & SAMPF_16BIT)
            {
                samp->sample_length /= 2u;
                samp->loop_start /= 2u;
                samp->loop_end /= 2u;
            }
            if (stereo)
            {
                samp->sample_length /= 2u;
                samp->loop_start /= 2u;
                samp->loop_end /= 2u;
            }
            samp->original_sample_length = samp->sample_length;
            samp->original_loop_start = samp->loop_start;
            samp->original_loop_end = samp->loop_end;
            samp->loop_type = flags & 3u;

            file_seek_read((int)(samp_headstart + samp_headsize), SEEK_SET);
        }

        for (int x = 0; x < nsamples; x++)
        {
            Sample *samp = &mas->samples[ns + x];
            if (samp->sample_length == 0)
                continue;

            samp->data = Sample_AllocateData(samp->sample_length);
            if (!samp->data)
                return ERR_NOMEM;
            Sample_ReadData_MOD(samp->data, samp->sample_length, (u8)((samp->format & SAMPF_16BIT) | SAMPF_SIGNED), 0);
            Sample_UnpackDeltaCoding(samp->data, samp->sample_length);
            if (samp_stereo[x])
                skip8(samp->sample_length * ((samp->format & SAMPF_16BIT) ? 2u : 1u));
            Sample_Process(samp, INPUT_TYPE_XM);
        }

        *p_nextsample = (u8)(ns + nsamples);
    }
    else
    {
        inst->is_valid = false;
        file_seek_read((int)(inst_headstart + inst_size), SEEK_SET);
    }

    return ERR_NONE;
}

static int XM_Waveform_To_MAS(u8 param)
{
    static const int result[8] =
    {
        MAS_WAVE_SINE,
        MAS_WAVE_DOWN_RAMP_BROKEN,
        MAS_WAVE_SQUARE_FULL,
        MAS_WAVE_RANDOM,
        MAS_WAVE_SINE_CONTINUE,
        MAS_WAVE_DOWN_RAMP_BROKEN_CONTINUE,
        MAS_WAVE_SQUARE_FULL_CONTINUE,
        MAS_WAVE_RANDOM,
    };
    return result[param & 7u];
}

static u8 Sanitize_XM_Volume_Slide(u8 param)
{
    if (((param & 0x0Fu) != 0u) && ((param & 0xF0u) != 0u))
        param &= 0xF0u;
    return param;
}

static void Convert_XM_Effect_To_MAS(u8 *fx, u8 *param)
{
    u8 wfx = *fx;
    u8 wpm = *param;

    switch (wfx)
    {
        case 0:
            if (wpm != 0) wfx = MAS_FX_ARPEGGIO;
            else { wfx = MAS_FX_NONE; wpm = 0; }
            break;
        case 1:
            wfx = MAS_FX_PORTAMENTO_UP;
            if (wpm >= 0xE0u) wpm = 0xDFu;
            break;
        case 2:
            wfx = MAS_FX_PORTAMENTO_DOWN;
            if (wpm >= 0xE0u) wpm = 0xDFu;
            break;
        case 3:
            wfx = MAS_FX_GLISSANDO;
            break;
        case 4:
            wfx = MAS_FX_VIBRATO;
            break;
        case 5:
            wpm = Sanitize_XM_Volume_Slide(wpm);
            wfx = MAS_FX_PORTA_VOLUME;
            break;
        case 6:
            wpm = Sanitize_XM_Volume_Slide(wpm);
            wfx = MAS_FX_VIBRATO_VOLUME;
            break;
        case 7:
            wfx = MAS_FX_TREMOLO;
            break;
        case 8:
            wfx = MAS_FX_SET_PANNING;
            break;
        case 9:
            wfx = MAS_FX_SAMPLE_OFFSET;
            break;
        case 0xA:
            wpm = Sanitize_XM_Volume_Slide(wpm);
            wfx = MAS_FX_VOLUME_SLIDE;
            break;
        case 0xB:
            wfx = MAS_FX_POSITION_JUMP;
            break;
        case 0xC:
            wfx = MAS_FX_XM_SET_VOLUME;
            if (wpm > 0x40u) wpm = 0x40u;
            break;
        case 0xD:
            wfx = MAS_FX_PATTERN_BREAK;
            wpm = (u8)((wpm & 0xFu) + (wpm >> 4) * 10u);
            break;
        case 0xE:
            switch (wpm >> 4)
            {
                case 0: case 3: case 5:
                    wfx = MAS_FX_NONE; wpm = 0; break;
                case 1:
                    wfx = MAS_FX_PORTAMENTO_UP;
                    wpm = ((wpm & 0xFu) == 0u) ? 0u : (u8)(0xF0u | (wpm & 0xFu));
                    break;
                case 2:
                    wfx = MAS_FX_PORTAMENTO_DOWN;
                    wpm = ((wpm & 0xFu) == 0u) ? 0u : (u8)(0xF0u | (wpm & 0xFu));
                    break;
                case 4:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_VIBRATO_WAVEFORM << 4) | XM_Waveform_To_MAS(wpm));
                    break;
                case 6:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_PATTERN_LOOP << 4) | (wpm & 0xFu));
                    break;
                case 7:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_TREMOLO_WAVEFORM << 4) | XM_Waveform_To_MAS(wpm));
                    break;
                case 8:
                    wfx = MAS_FX_SET_PANNING;
                    wpm = (u8)((wpm & 0xFu) * 16u);
                    break;
                case 9:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_OLD_RETRIGGER << 4) | (wpm & 0xFu));
                    break;
                case 10:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_FINE_VOL_SLIDE_UP << 4) | (wpm & 0xFu));
                    break;
                case 11:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_FINE_VOL_SLIDE_DOWN << 4) | (wpm & 0xFu));
                    break;
                case 12:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_NOTE_CUT << 4) | (wpm & 0xFu));
                    break;
                case 13:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_NOTE_DELAY << 4) | (wpm & 0xFu));
                    break;
                case 14:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_PATTERN_DELAY << 4) | (wpm & 0xFu));
                    break;
                case 15:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_SONG_MESSAGE << 4) | (wpm & 0xFu));
                    break;
            }
            break;
        case 0xF:
            if (wpm == 0u) { wfx = 0; wpm = 0; }
            else if (wpm >= 0x20u) wfx = MAS_FX_SET_TEMPO;
            else wfx = MAS_FX_SET_SPEED;
            break;
        case 16:
            wfx = MAS_FX_SET_GLOBAL_VOLUME;
            if (wpm > 0x40u) wpm = 0x40u;
            break;
        case 17:
            wfx = MAS_FX_GLOBAL_VOLUME_SLIDE;
            break;
        case 20:
            wfx = MAS_FX_XM_KEY_OFF;
            break;
        case 21:
            wfx = MAS_FX_XM_ENVELOPE_POS;
            break;
        case 25:
            wfx = MAS_FX_PANNING_SLIDE;
            break;
        case 27:
            wfx = MAS_FX_RETRIGGER;
            break;
        case 29:
            wfx = MAS_FX_XM_TREMOR;
            break;
        case 33:
            if ((wpm >> 4) == 1u)
            {
                wfx = MAS_FX_PORTAMENTO_UP;
                wpm = ((wpm & 0xFu) == 0u) ? 0u : (u8)(0xE0u | (wpm & 0xFu));
            }
            else if ((wpm >> 4) == 2u)
            {
                wfx = MAS_FX_PORTAMENTO_DOWN;
                wpm = ((wpm & 0xFu) == 0u) ? 0u : (u8)(0xE0u | (wpm & 0xFu));
            }
            else if ((wpm >> 4) == 6u)
            {
                wfx = MAS_FX_EXTENDED;
                wpm = (u8)((MAS_FX_EXT_FINE_PATTERN_DELAY << 4) | (wpm & 0xFu));
            }
            else
            {
                wfx = MAS_FX_NONE;
                wpm = 0;
            }
            break;
        default:
            wfx = MAS_FX_NONE;
            wpm = 0;
            break;
    }
    *fx = wfx;
    *param = wpm;
}

static void Sanitize_XM_VolumeCommand(u8 *cmd)
{
    u8 volcmd = *cmd;
    if (volcmd < 0x10u || (volcmd > 0x50u && volcmd < 0x60u))
        volcmd = 0;
    else if (volcmd >= 0xD0u && volcmd < 0xE0u && (volcmd - 0xD0u) == 0u)
        volcmd = 0xC0u;
    else if (volcmd >= 0xE0u && volcmd < 0xF0u && (volcmd - 0xE0u) == 0u)
        volcmd = 0;
    *cmd = volcmd;
}

static void Empty_XM_Pattern(Pattern *patt)
{
    if (!patt->data)
        return;
    patt->nrows = 1;
    for (u32 row = 0; row < MAS_MAX_CHANNELS; row++)
    {
        patt->data[row].note = 250;
        patt->data[row].inst = 0;
        patt->data[row].vol = 0;
        patt->data[row].fx = 0;
        patt->data[row].param = 0;
    }
}

static int Load_XM_Pattern(Pattern *patt, u32 nchannels)
{
    u32 headstart = (u32)file_tell_read();
    u32 headsize = read32();
    if (read8() != 0)
        return ERR_UNKNOWNPATTERN;

    mm_memset(patt, 0, sizeof(Pattern));
    u16 nrows = read16();
    if (nrows > MAX_ROWS)
        nrows = MAX_ROWS;

    u16 clength = read16();
    if (Pattern_Alloc(patt, nrows) != ERR_NONE)
        return ERR_NOMEM;

    for (u32 row = 0; row < (u32)patt->nrows * MAS_MAX_CHANNELS; row++)
    {
        patt->data[row].note = 250;
        patt->data[row].vol = 0;
    }

    file_seek_read((int)(headstart + headsize), SEEK_SET);
    if (clength == 0)
        return ERR_NONE;

    u32 total_data_read = 0;
    for (u32 row = 0; row < patt->nrows; row++)
    {
        for (u32 col = 0; col < nchannels; col++)
        {
            u32 e = row * MAS_MAX_CHANNELS + col;
            u8 b = read8();
            total_data_read++;

            if (b & 128u)
            {
                if (b & 1u)
                {
                    u8 nt = read8();
                    total_data_read++;
                    patt->data[e].note = (nt == 97u) ? 255u : (u8)(nt + 11u);
                }
                if (b & 2u)
                {
                    patt->data[e].inst = read8();
                    total_data_read++;
                }
                if (b & 4u)
                {
                    u8 volcmd = read8();
                    Sanitize_XM_VolumeCommand(&volcmd);
                    patt->data[e].vol = volcmd;
                    total_data_read++;
                }
                u8 fx = 0, param = 0;
                if (b & 8u)  { fx = read8(); total_data_read++; }
                if (b & 16u) { param = read8(); total_data_read++; }
                if (fx != 0 || param != 0)
                {
                    Convert_XM_Effect_To_MAS(&fx, &param);
                    patt->data[e].fx = fx;
                    patt->data[e].param = param;
                }
            }
            else
            {
                patt->data[e].note = (b == 97u) ? 255u : (u8)(b + 11u);
                patt->data[e].inst = read8();
                u8 volcmd = read8();
                Sanitize_XM_VolumeCommand(&volcmd);
                patt->data[e].vol = volcmd;
                u8 fx = read8();
                u8 param = read8();
                Convert_XM_Effect_To_MAS(&fx, &param);
                patt->data[e].fx = fx;
                patt->data[e].param = param;
                total_data_read += 4u;
            }
        }
    }

    if (total_data_read > clength)
        return ERR_INVALID_MODULE;
    while (total_data_read < clength)
    {
        (void)read8();
        total_data_read++;
    }
    return ERR_NONE;
}

static void XM_SanitizePatterns(MAS_Module *itm)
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
                            patt->data[r * MAS_MAX_CHANNELS + c].fx = MAS_FX_XM_SET_VOLUME;
                            patt->data[r * MAS_MAX_CHANNELS + c].param = 0;
                        }
                    }
                }
            }
        }
    }
}

static int Load_XM(MAS_Module *mod)
{
    mm_memset(mod, 0, sizeof(MAS_Module));

    mod->old_effects = true;
    mod->xm_mode = true;
    mod->global_volume = 64;
    mod->old_mode = false;

    if ((read32() != ID4('E', 'x', 't', 'e')) ||
        (read32() != ID4('n', 'd', 'e', 'd')) ||
        (read32() != ID4(' ', 'M', 'o', 'd')) ||
        (read32() != ID4('u', 'l', 'e', ':')) ||
        (read8() != ' '))
    {
        return ERR_INVALID_MODULE;
    }

    for (int x = 0; x < 20; x++)
        mod->title[x] = (char)read8();

    if (read8() != 0x1Au)
        return ERR_INVALID_MODULE;

    skip8(20);
    (void)read16();
    u32 xm_headsize = read32();

    mod->order_count = read16();
    if (mod->order_count >= MAS_MAX_PATTERN_ORDERS)
        mod->order_count = MAS_MAX_PATTERN_ORDERS - 1;

    mod->restart_pos = read16();
    if (mod->restart_pos >= mod->order_count)
        mod->restart_pos = 0;

    u16 xm_nchannels = read16();
    if (xm_nchannels == 0 || xm_nchannels > MAS_MAX_CHANNELS)
        return ERR_MANYCHANNELS;

    mod->patt_count = read16();
    mod->inst_count = read16();
    mod->freq_mode = (u8)((read16() & 1u) ? 1u : 0u);
    mod->initial_speed = read16();
    mod->initial_tempo = read16();

    for (int x = 0; x < 32; x++)
    {
        mod->channel_volume[x] = 64;
        mod->channel_panning[x] = 128;
    }

    int z;
    for (z = 0; z < 200; z++)
    {
        if (z < mod->order_count)
            mod->orders[z] = read8();
        else
        {
            (void)read8();
            mod->orders[z] = 255;
        }
    }
    for (; z < 256; z++)
        (void)read8();

    file_seek_read((int)(60u + xm_headsize), SEEK_SET);

    mod->patterns = (Pattern *)mm_calloc(mod->patt_count ? mod->patt_count : 1u, sizeof(Pattern));
    if (!mod->patterns)
        return ERR_NOMEM;

    for (int x = 0; x < mod->patt_count; x++)
    {
        int rc = Load_XM_Pattern(&mod->patterns[x], xm_nchannels);
        if (rc != ERR_NONE)
            return rc;
        if (!Pattern_Is_Used(mod, (unsigned int)x))
            Empty_XM_Pattern(&mod->patterns[x]);
    }

    mod->instruments = (Instrument *)mm_calloc(mod->inst_count ? mod->inst_count : 1u, sizeof(Instrument));
    mod->samples = (Sample *)mm_calloc(256, sizeof(Sample));
    if (!mod->instruments || !mod->samples)
        return ERR_NOMEM;

    u8 next_sample = 0;
    for (int x = 0; x < mod->inst_count; x++)
    {
        int rc = Load_XM_Instrument(&mod->instruments[x], mod, &next_sample);
        if (rc != ERR_NONE)
            return rc;
    }

    mod->samp_count = next_sample;
    XM_SanitizePatterns(mod);
    Sanitize_Module(mod);
    return ERR_NONE;
}
