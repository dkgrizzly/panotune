// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)
// Copyright (c) 2025-2026 Antonio Niño Díaz

#include "defs.h"
#include "mas.h"
#include "mod.h"
#include "log.h"
#include "files.h"
#include "simple.h"
#include "errors.h"
#include "samples.h"

#ifndef ID4
#define ID4(a, b, c, d) ((u32)(a) | ((u32)(b) << 8) | ((u32)(c) << 16) | ((u32)(d) << 24))
#endif

static const u16 g_mod_ft_freq[16] = {
    8124, 8154, 8183, 8213, 8243, 8272, 8302, 8332,
    8363, 8393, 8423, 8454, 8484, 8515, 8546, 8577
};

static const u16 g_mod_note_max_p[120] = {
    14097, 13306, 12559, 11854, 11189, 10561, 9968, 9408, 8880, 8382, 7911, 7467,
    7048,  6653,  6279,  5927,  5594,  5280,  4984, 4704, 4440, 4191, 3955, 3733,
    3524,  3326,  3139,  2963,  2797,  2640,  2492, 2352, 2220, 2095, 1977, 1866,
    1762,  1663,  1569,  1481,  1398,  1320,  1246, 1176, 1110, 1047, 988,  933,
    881,   831,   784,   740,   699,   660,   623,  588,  555,  523,  494,  466,
    440,   415,   392,   370,   349,   330,   311,  294,  277,  261,  247,  233,
    220,   207,   196,   185,   174,   165,   155,  147,  138,  130,  123,  116,
    110,   103,   98,    92,    87,    82,    77,   73,   69,   65,   61,   58,
    55,    51,    49,    46,    43,    41,    38,   36,   34,   32,   30,   29,
    27,    25,    24,    23,    21,    20,    19,   18,   17,   16,   15,   14
};

static u8 Mod_Period_To_Note(u16 period)
{
    int lo = 0, hi = 119, ans = 0;
    while (lo <= hi)
    {
        int mid = (lo + hi) >> 1;
        if (period <= g_mod_note_max_p[mid])
        {
            ans = mid;
            lo = mid + 1;
        }
        else
        {
            hi = mid - 1;
        }
    }
    return (u8)ans;
}

static int Create_MOD_Instrument(Instrument *inst, u8 sample)
{
    mm_memset(inst, 0, sizeof(Instrument));
    inst->is_valid = true;
    inst->global_volume = 128;

    for (int x = 0; x < 120; x++)
        inst->notemap[x] = (u16)(x | ((sample + 1) << 8));

    return ERR_NONE;
}

static int Load_MOD_SampleData(Sample *samp)
{
    if (samp->sample_length > 0)
    {
        samp->data = Sample_AllocateData(samp->sample_length);
        if (!samp->data)
            return ERR_NOMEM;
        Sample_ReadData_MOD(samp->data, samp->sample_length, SAMP_FORMAT_S8, 0);
    }
    Sample_Process(samp, INPUT_TYPE_MOD);
    return ERR_NONE;
}

static int MOD_Waveform_To_MAS(u8 param)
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

static u8 Sanitize_MOD_Volume_Slide(u8 param)
{
    if (((param & 0x0Fu) != 0u) && ((param & 0xF0u) != 0u))
        param &= 0xF0u;
    return param;
}

static void Convert_MOD_Effect_To_MAS(u8 *fx, u8 *param)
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
            wpm = Sanitize_MOD_Volume_Slide(wpm);
            wfx = MAS_FX_PORTA_VOLUME;
            break;
        case 6:
            wpm = Sanitize_MOD_Volume_Slide(wpm);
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
            wpm = Sanitize_MOD_Volume_Slide(wpm);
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
            if (wpm > 63u) wpm = 0;
            break;
        case 0xE:
            switch (wpm >> 4)
            {
                case 0: case 3: case 5:
                    wfx = MAS_FX_NONE; wpm = 0;
                    break;
                case 1:
                    wfx = MAS_FX_PORTAMENTO_UP;
                    wpm = (u8)(0xF0u | (wpm & 0xFu));
                    break;
                case 2:
                    wfx = MAS_FX_PORTAMENTO_DOWN;
                    wpm = (u8)(0xF0u | (wpm & 0xFu));
                    break;
                case 4:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_VIBRATO_WAVEFORM << 4) | MOD_Waveform_To_MAS(wpm));
                    break;
                case 6:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_PATTERN_LOOP << 4) | (wpm & 0xFu));
                    break;
                case 7:
                    wfx = MAS_FX_EXTENDED;
                    wpm = (u8)((MAS_FX_EXT_TREMOLO_WAVEFORM << 4) | MOD_Waveform_To_MAS(wpm));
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
        default:
            wfx = MAS_FX_NONE;
            wpm = 0;
            break;
    }
    *fx = wfx;
    *param = wpm;
}

static void Empty_MOD_Pattern(Pattern *patt)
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

static int Load_MOD_Pattern(Pattern *patt, u8 nchannels, u16 *inst_count)
{
    mm_memset(patt, 0, sizeof(Pattern));
    if (Pattern_Alloc(patt, 64u) != ERR_NONE)
        return ERR_NOMEM;

    for (u32 i = 0; i < 64u * MAS_MAX_CHANNELS; i++)
        patt->data[i].note = 250;

    for (u32 row = 0; row < 64u; row++)
    {
        for (u32 col = 0; col < nchannels; col++)
        {
            u8 data1 = read8();
            u8 data2 = read8();
            u8 data3 = read8();
            u8 data4 = read8();

            u16 period = (u16)((data1 & 0xFu) * 256u + data2);
            u8 inst = (u8)((data1 & 0xF0u) + (data3 >> 4));
            u8 effect = (u8)(data3 & 0xFu);
            u8 param = data4;

            PatternEntry *p = &patt->data[row * MAS_MAX_CHANNELS + col];
            p->inst = inst;
            Convert_MOD_Effect_To_MAS(&effect, &param);
            p->fx = effect;
            p->param = param;

            if (period != 0u)
                p->note = Mod_Period_To_Note(period);

            if (*inst_count < (u16)(inst + 1u))
            {
                *inst_count = (u16)(inst + 1u);
                if (*inst_count > 31u)
                    *inst_count = 31u;
            }
        }
    }

    return ERR_NONE;
}

static void Load_MOD_Sample(Sample *samp)
{
    mm_memset(samp, 0, sizeof(Sample));
    samp->msl_index = 0xFFFFu;

    for (int x = 0; x < 22; x++)
        samp->name[x] = (char)read8();
    for (int x = 0; x < 12; x++)
        samp->filename[x] = samp->name[x];

    samp->sample_length = (u32)((read8() * 256u + read8()) * 2u);

    int finetune = (int)(read8() & 0xFu);
    if (finetune >= 8)
        finetune -= 16;

    samp->default_volume = read8();
    samp->loop_start = (u32)((read8() * 256u + read8()) * 2u);
    samp->loop_end = samp->loop_start + (u32)((read8() * 256u + read8()) * 2u);

    samp->frequency = g_mod_ft_freq[finetune + 8];

    samp->global_volume = 64u;
    if ((samp->loop_end - samp->loop_start) <= 2u)
    {
        samp->loop_type = 0;
        samp->loop_start = 0;
        samp->loop_end = 0;
    }
    else
    {
        samp->loop_type = 1;
    }

    samp->original_sample_length = samp->sample_length;
    samp->original_loop_start = samp->loop_start;
    samp->original_loop_end = samp->loop_end;
}

static void MOD_SanitizePatterns(MAS_Module *itm)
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

static int Load_MOD(MAS_Module *mod)
{
    mm_memset(mod, 0, sizeof(MAS_Module));

    u32 file_start = (u32)file_tell_read();
    file_seek_read(0x438, SEEK_SET);

    u32 sig = read32();
    u32 mod_channels = 0;

    switch (sig)
    {
        case ID4('1', 'C', 'H', 'N'): case ID4('T', 'D', 'Z', '1'):
            mod_channels = 1; break;
        case ID4('2', 'C', 'H', 'N'): case ID4('T', 'D', 'Z', '2'):
            mod_channels = 2; break;
        case ID4('3', 'C', 'H', 'N'): case ID4('T', 'D', 'Z', '3'):
            mod_channels = 3; break;
        case ID4('M', '.', 'K', '.'): case ID4('M', '!', 'K', '!'):
        case ID4('F', 'L', 'T', '4'): case ID4('4', 'C', 'H', 'N'):
            mod_channels = 4; break;
        case ID4('5', 'C', 'H', 'N'):
            mod_channels = 5; break;
        case ID4('6', 'C', 'H', 'N'):
            mod_channels = 6; break;
        case ID4('7', 'C', 'H', 'N'):
            mod_channels = 7; break;
        case ID4('8', 'C', 'H', 'N'): case ID4('F', 'L', 'T', '8'):
        case ID4('C', 'D', '8', '1'): case ID4('O', 'C', 'T', 'A'):
            mod_channels = 8; break;
        case ID4('9', 'C', 'H', 'N'):
            mod_channels = 9; break;
        default:
        {
            u8 c0 = (u8)(sig & 0xFFu);
            u8 c1 = (u8)((sig >> 8) & 0xFFu);
            u8 c2 = (u8)((sig >> 16) & 0xFFu);
            u8 c3 = (u8)((sig >> 24) & 0xFFu);
            if (c2 == 'C' && c3 == 'H' && c0 >= '0' && c0 <= '9' && c1 >= '0' && c1 <= '9')
                mod_channels = (u32)((c0 - '0') * 10u + (c1 - '0'));
            else
                return ERR_INVALID_MODULE;
            break;
        }
    }

    if (mod_channels == 0 || mod_channels > MAS_MAX_CHANNELS)
        return ERR_MANYCHANNELS;

    file_seek_read((int)file_start, SEEK_SET);
    for (int x = 0; x < 20; x++)
        mod->title[x] = (char)read8();

    for (int x = 0; x < MAS_MAX_CHANNELS; x++)
    {
        if ((x & 3) != 1 && (x & 3) != 2)
            mod->channel_panning[x] = (u8)clamp_u8(128 - (PANNING_SEP / 2));
        else
            mod->channel_panning[x] = (u8)clamp_u8(128 + (PANNING_SEP / 2));
        mod->channel_volume[x] = 64;
    }

    mod->freq_mode = 0;
    mod->global_volume = 64;
    mod->initial_speed = 6;
    mod->initial_tempo = 125;
    mod->inst_count = 0;
    mod->inst_mode = false;
    mod->instruments = (Instrument *)mm_calloc(31, sizeof(Instrument));
    mod->samples = (Sample *)mm_calloc(31, sizeof(Sample));
    if (!mod->instruments || !mod->samples)
        return ERR_NOMEM;
    mod->link_gxx = false;
    mod->old_effects = true;
    mod->restart_pos = 0;
    mod->samp_count = 0;
    mod->stereo = true;
    mod->xm_mode = true;
    mod->old_mode = true;

    for (int x = 0; x < 31; x++)
    {
        Load_MOD_Sample(&mod->samples[x]);
        if (mod->samples[x].sample_length != 0)
            Create_MOD_Instrument(&mod->instruments[x], (u8)x);
    }

    mod->order_count = read8();
    if (mod->order_count >= MAS_MAX_PATTERN_ORDERS)
        mod->order_count = MAS_MAX_PATTERN_ORDERS - 1;

    mod->restart_pos = read8();
    if (mod->restart_pos >= 127 || mod->restart_pos >= mod->order_count)
        mod->restart_pos = 0;

    int npatterns = 0;
    for (int x = 0; x < 128; x++)
    {
        mod->orders[x] = read8();
        if (mod->orders[x] >= npatterns)
            npatterns = mod->orders[x] + 1;
    }

    (void)read32();

    mod->patt_count = (u16)npatterns;
    mod->patterns = (Pattern *)mm_calloc(mod->patt_count ? mod->patt_count : 1u, sizeof(Pattern));
    if (!mod->patterns)
        return ERR_NOMEM;

    for (int x = 0; x < mod->patt_count; x++)
    {
        int rc = Load_MOD_Pattern(&mod->patterns[x], (u8)mod_channels, &(mod->inst_count));
        if (rc != ERR_NONE)
            return rc;
        if (!Pattern_Is_Used(mod, (unsigned int)x))
            Empty_MOD_Pattern(&mod->patterns[x]);
    }

    mod->samp_count = mod->inst_count;
    for (int x = 0; x < 31; x++)
    {
        int rc = Load_MOD_SampleData(&mod->samples[x]);
        if (rc != ERR_NONE)
            return rc;
    }

    MOD_SanitizePatterns(mod);
    Sanitize_Module(mod);
    return ERR_NONE;
}
