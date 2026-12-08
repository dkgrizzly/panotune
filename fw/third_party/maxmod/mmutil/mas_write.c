// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)
// Copyright (c) 2025-2026 Antonio Niño Díaz

#include "defs.h"
#include "errors.h"
#include "files.h"
#include "mas.h"
#include "version.h"

static u32 MAS_OFFSET = 0;

static int Pattern_Alloc(Pattern *patt, u16 nrows)
{
    if (nrows == 0)
        nrows = 1;
    patt->nrows = nrows;
    patt->data = (PatternEntry *)mm_calloc((size_t)nrows * MAS_MAX_CHANNELS, sizeof(PatternEntry));
    patt->cmarks = (bool *)mm_calloc(nrows, sizeof(bool));
    if (!patt->data || !patt->cmarks)
        return ERR_NOMEM;
    return ERR_NONE;
}

static int CalcEnvelopeSize(Instrument_Envelope *env)
{
    return (env->node_count * 4) + 8;
}

static int CalcInstrumentSize(Instrument *instr)
{
    int size = 12;

    if (instr->env_flags & MAS_INSTR_FLAG_VOL_ENV_EXISTS)
        size += CalcEnvelopeSize(&instr->envelope_volume);
    if (instr->env_flags & MAS_INSTR_FLAG_PAN_ENV_EXISTS)
        size += CalcEnvelopeSize(&instr->envelope_pan);
    if (instr->env_flags & MAS_INSTR_FLAG_PITCH_ENV_EXISTS)
        size += CalcEnvelopeSize(&instr->envelope_pitch);

    return size;
}

static bool Pattern_Is_Used(MAS_Module *mod, unsigned int index)
{
    for (u32 i = 0; i < mod->order_count; i++)
    {
        if (mod->orders[i] == index)
            return true;
    }
    return false;
}

static void Sanitize_Module(MAS_Module *mod)
{
    for (int i = 0; i < mod->inst_count; i++)
    {
        Instrument *inst = &(mod->instruments[i]);
        for (int x = 0; x < 120; x++)
        {
            int sample = (inst->notemap[x] >> 8) & 0xFF;
            if (sample > 0 && sample <= mod->samp_count)
            {
                if (mod->samples[sample - 1].sample_length == 0)
                    inst->notemap[x] &= 0xFFu;
            }
        }
    }

    for (int p = 0; p < mod->patt_count; p++)
    {
        Pattern *patt = &mod->patterns[p];
        if (!patt->data)
            continue;
        for (int r = 0; r < patt->nrows; r++)
        {
            for (int c = 0; c < MAS_MAX_CHANNELS; c++)
            {
                PatternEntry *pe = &(patt->data[r * MAS_MAX_CHANNELS + c]);
                if (pe->note >= 120 && pe->note != 254 && pe->note != 255 && pe->note != 250)
                    pe->note = 254;
                if (pe->inst > mod->inst_count)
                {
                    pe->inst = 0;
                }
                else if (pe->inst > 0)
                {
                    Instrument *inst = &(mod->instruments[pe->inst - 1]);
                    if (!inst->is_valid)
                        pe->inst = 0;
                }
            }
        }
    }
}

static void Write_Instrument_Envelope(Instrument_Envelope *env)
{
    write8((u8)(env->node_count * 4 + 8));
    write8(env->loop_start);
    write8(env->loop_end);
    write8(env->sus_start);
    write8(env->sus_end);
    write8(env->node_count);
    write8(env->env_filter ? 1 : 0);
    write8(BYTESMASHER);

    if (env->node_count > 1)
    {
        for (int x = 0; x < env->node_count; x++)
        {
            int base = env->node_y[x];
            int delta;
            int range;

            if (x != env->node_count - 1)
            {
                range = env->node_x[x + 1] - env->node_x[x];
                if (range > 511) range = 511;
                if (range < 1)   range = 1;

                delta = (((env->node_y[x + 1] - base) * 512) + (range / 2)) / range;
                if (delta > 32767)  delta = 32767;
                if (delta < -32768) delta = -32768;

                while ((base + ((delta * range) >> 9)) > 64) delta--;
                while ((base + ((delta * range) >> 9)) < 0)  delta++;
            }
            else
            {
                range = 0;
                delta = 0;
            }
            write16((u16)delta);
            write16((u16)((base & 0x7F) | ((range & 0x1FF) << 7)));
        }
    }
}

static void Write_Instrument(Instrument *inst)
{
    align32();
    inst->parapointer = (u32)file_tell_write() - MAS_OFFSET;

    write8(inst->global_volume);
    write8((u8)inst->fadeout);
    write8(inst->random_volume);
    write8(inst->dct);
    write8(inst->nna);
    write8(inst->env_flags);
    write8(inst->setpan);
    write8(inst->dca);

    int full_notemap = 0;
    int first_notemap_samp = (inst->notemap[0] >> 8);
    for (int y = 0; y < 120; y++)
    {
        if (((inst->notemap[y] & 0xFF) != y) ||
            ((inst->notemap[y] >> 8) != first_notemap_samp))
        {
            full_notemap = 1;
            break;
        }
    }

    if (full_notemap)
        write16((u16)CalcInstrumentSize(inst));
    else
        write16((u16)(0x8000 | first_notemap_samp));

    write16(0);

    if (inst->env_flags & MAS_INSTR_FLAG_VOL_ENV_EXISTS)
        Write_Instrument_Envelope(&inst->envelope_volume);
    if (inst->env_flags & MAS_INSTR_FLAG_PAN_ENV_EXISTS)
        Write_Instrument_Envelope(&inst->envelope_pan);
    if (inst->env_flags & MAS_INSTR_FLAG_PITCH_ENV_EXISTS)
        Write_Instrument_Envelope(&inst->envelope_pitch);

    if (full_notemap)
    {
        for (int y = 0; y < 120; y++)
            write16(inst->notemap[y]);
    }
}

static void Write_SampleData(Sample *samp)
{
    u32 sample_length = samp->sample_length;
    u32 sample_looplen = samp->loop_end - samp->loop_start;
    u8 is16 = (samp->format & SAMPF_16BIT) ? 1u : 0u;

    write32(sample_length);
    write32(samp->loop_type ? sample_looplen : 0xFFFFFFFFu);
    write8(is16 ? MM_SFORMAT_16BIT : MM_SFORMAT_8BIT);
    write8(BYTESMASHER);
    write16((u16)((samp->frequency * 1024u + (15768u / 2u)) / 15768u));

    if (sample_length > 0 && samp->data)
    {
        if (is16)
        {
            const u16 *src16 = (const u16 *)samp->data;
            for (u32 x = 0; x < sample_length; x++)
                write16(src16[x]);
            if (samp->loop_type && sample_length >= (samp->loop_start + 2u))
            {
                write16(src16[samp->loop_start]);
                write16(src16[samp->loop_start + 1u]);
            }
            else
            {
                write16(0);
                write16(0);
            }
        }
        else
        {
            const u8 *src8 = (const u8 *)samp->data;
            for (u32 x = 0; x < sample_length; x++)
                write8(src8[x]);
            if (samp->loop_type && sample_length >= (samp->loop_start + 4u))
            {
                write8(src8[samp->loop_start]);
                write8(src8[samp->loop_start + 1u]);
                write8(src8[samp->loop_start + 2u]);
                write8(src8[samp->loop_start + 3u]);
            }
            else
            {
                for (u32 x = 0; x < 4u; x++)
                    write8(128u);
            }
        }
    }
    else
    {
        for (u32 x = 0; x < 4u; x++)
            write8(128u);
    }
}

static void Write_Sample(Sample *samp)
{
    align32();
    samp->parapointer = (u32)file_tell_write() - MAS_OFFSET;

    write8(samp->default_volume);
    write8(samp->default_panning);
    write16((u16)(samp->frequency / 4u));
    write8(samp->vibtype);
    write8(samp->vibdepth);
    write8(samp->vibspeed);
    write8(samp->global_volume);
    write16(samp->vibrate);
    write16(samp->msl_index);

    if (samp->msl_index == 0xFFFFu)
        Write_SampleData(samp);
}

#define COMPR_FLAG_NOTE     (1 << 0)
#define COMPR_FLAG_INSTR    (1 << 1)
#define COMPR_FLAG_VOLC     (1 << 2)
#define COMPR_FLAG_EFFC     (1 << 3)
#define MMU_MF_START        (1 << 4)
#define MMU_MF_DVOL         (2 << 4)
#define MMU_MF_HASVCMD      (4 << 4)
#define MMU_MF_HASFX        (8 << 4)

static void Write_Pattern(Pattern *patt, bool xm_vol)
{
    u16 last_mask[MAS_MAX_CHANNELS];
    u16 last_note[MAS_MAX_CHANNELS];
    u16 last_inst[MAS_MAX_CHANNELS];
    u16 last_vol[MAS_MAX_CHANNELS];
    u16 last_fx[MAS_MAX_CHANNELS];
    u16 last_param[MAS_MAX_CHANNELS];

    patt->parapointer = (u32)file_tell_write() - MAS_OFFSET;
    write8((u8)(patt->nrows - 1));

    patt->cmarks[0] = true;
    u8 emptyvol = xm_vol ? 0 : 255;

    for (int row = 0; row < patt->nrows; row++)
    {
        if (patt->cmarks[row])
        {
            for (int col = 0; col < MAS_MAX_CHANNELS; col++)
            {
                last_mask[col]  = 256;
                last_note[col]  = 256;
                last_inst[col]  = 256;
                last_vol[col]   = 256;
                last_fx[col]    = 256;
                last_param[col] = 256;
            }
        }

        for (int col = 0; col < MAS_MAX_CHANNELS; col++)
        {
            PatternEntry *pe = &patt->data[row * MAS_MAX_CHANNELS + col];

            if ((pe->note != 250) || (pe->inst != 0) || (pe->vol != emptyvol) ||
                (pe->fx != 0) || (pe->param != 0))
            {
                u8 maskvar = 0;
                u8 chanvar = (u8)(col + 1);

                if (pe->note != 250)
                    maskvar |= COMPR_FLAG_NOTE | MMU_MF_START;
                if (pe->inst != 0)
                    maskvar |= COMPR_FLAG_INSTR | MMU_MF_DVOL;
                if (pe->note > 250)
                    maskvar &= (u8)~(MMU_MF_START | MMU_MF_DVOL);
                if (pe->vol != emptyvol)
                    maskvar |= COMPR_FLAG_VOLC | MMU_MF_HASVCMD;
                if (pe->fx != 0 || pe->param != 0)
                    maskvar |= COMPR_FLAG_EFFC | MMU_MF_HASFX;

                if (maskvar & COMPR_FLAG_NOTE)
                {
                    if (pe->note == last_note[col])
                    {
                        maskvar &= (u8)~COMPR_FLAG_NOTE;
                    }
                    else
                    {
                        last_note[col] = pe->note;
                        if (last_note[col] == 254 || last_note[col] == 255)
                            last_note[col] = 256;
                    }
                }
                if (maskvar & COMPR_FLAG_INSTR)
                {
                    if (pe->inst == last_inst[col])
                        maskvar &= (u8)~COMPR_FLAG_INSTR;
                    else
                        last_inst[col] = pe->inst;
                }
                if (maskvar & COMPR_FLAG_VOLC)
                {
                    if (pe->vol == last_vol[col])
                        maskvar &= (u8)~COMPR_FLAG_VOLC;
                    else
                        last_vol[col] = pe->vol;
                }
                if (maskvar & COMPR_FLAG_EFFC)
                {
                    if ((pe->fx == last_fx[col]) && (pe->param == last_param[col]))
                        maskvar &= (u8)~COMPR_FLAG_EFFC;
                    else
                    {
                        last_fx[col] = pe->fx;
                        last_param[col] = pe->param;
                    }
                }

                if (maskvar != last_mask[col])
                {
                    chanvar |= 1u << 7;
                    last_mask[col] = maskvar;
                }

                write8(chanvar);
                if (chanvar & (1u << 7))
                    write8(maskvar);
                if (maskvar & COMPR_FLAG_NOTE)
                    write8(pe->note);
                if (maskvar & COMPR_FLAG_INSTR)
                    write8(pe->inst);
                if (maskvar & COMPR_FLAG_VOLC)
                    write8(pe->vol);
                if (maskvar & COMPR_FLAG_EFFC)
                {
                    write8(pe->fx);
                    write8(pe->param);
                }
            }
        }
        write8(0);
    }
}

static void Mark_Pattern_Row(MAS_Module *mod, int order, int row)
{
    if (order < 0 || order >= MAS_MAX_PATTERN_ORDERS || row < 0)
        return;

    if (mod->orders[order] == 255)
        order = 0;

    while (order < MAS_MAX_PATTERN_ORDERS && mod->orders[order] >= 254)
    {
        if (mod->orders[order] == 255)
            return;
        if (mod->orders[order] == 254)
            order++;
    }
    if (order >= MAS_MAX_PATTERN_ORDERS)
        return;

    u8 pidx = mod->orders[order];
    if (pidx >= mod->patt_count)
        return;
    Pattern *p = &(mod->patterns[pidx]);
    if (p->cmarks && row < p->nrows)
        p->cmarks[row] = true;
}

static void Mark_Patterns(MAS_Module *mod)
{
    for (int o = 0; o < mod->order_count && o < MAS_MAX_PATTERN_ORDERS; o++)
    {
        int p = mod->orders[o];
        if (p == 255)
            break;
        if (p == 254 || p >= mod->patt_count)
            continue;
        if (!mod->patterns[p].data)
            continue;

        for (int row = 0; row < mod->patterns[p].nrows; row++)
        {
            for (int col = 0; col < MAS_MAX_CHANNELS; col++)
            {
                PatternEntry *pe = &(mod->patterns[p].data[row * MAS_MAX_CHANNELS + col]);
                if (pe->fx == MAS_FX_PATTERN_BREAK)
                {
                    if (pe->param != 0)
                        Mark_Pattern_Row(mod, o + 1, pe->param);
                }
                else if (pe->fx == MAS_FX_EXTENDED && pe->param == 0xB0)
                {
                    Mark_Pattern_Row(mod, o, row);
                }
            }
        }
    }
}

static int Write_MAS(MAS_Module *mod, bool msl_dep)
{
    (void)file_get_byte_count();
    MAS_OFFSET = 0;

    write32(BYTESMASHER);
    write8(MAS_TYPE_SONG);
    write8(MAS_VERSION);
    write8(BYTESMASHER);
    write8(BYTESMASHER);

    MAS_OFFSET = (u32)file_tell_write();

    write16(mod->order_count);
    write16(mod->inst_count);
    write16(mod->samp_count);
    write16(mod->patt_count);

    u8 flags = (u8)((mod->link_gxx ? MAS_HEADER_FLAG_LINK_GXX : 0)
                  | (mod->old_effects ? MAS_HEADER_FLAG_OLD_EFFECTS : 0)
                  | (mod->freq_mode ? MAS_HEADER_FLAG_FREQ_MODE : 0)
                  | (mod->xm_mode ? MAS_HEADER_FLAG_XM_MODE : 0)
                  | (msl_dep ? MAS_HEADER_FLAG_MSL_DEP : 0)
                  | (mod->old_mode ? MAS_HEADER_FLAG_OLD_MODE : 0));
    write8(flags);
    write8(mod->global_volume);

    write16(mod->initial_speed);
    write16(mod->initial_tempo);
    write16(mod->restart_pos);

    write8(BYTESMASHER);
    write8(BYTESMASHER);
    write8(BYTESMASHER);
    write8(BYTESMASHER);

    for (int x = 0; x < MAS_MAX_CHANNELS; x++)
        write8(mod->channel_volume[x]);
    for (int x = 0; x < MAS_MAX_CHANNELS; x++)
        write8(mod->channel_panning[x]);

    int z;
    for (z = 0; z < mod->order_count && z < MAS_MAX_PATTERN_ORDERS - 1; z++)
    {
        if (mod->orders[z] < 254)
            write8((mod->orders[z] < mod->patt_count) ? mod->orders[z] : 254u);
        else
            write8(mod->orders[z]);
    }
    for (; z < MAS_MAX_PATTERN_ORDERS; z++)
        write8(255u);

    int fpos_pointer = file_tell_write();
    for (int x = 0; x < mod->inst_count * 4 + mod->samp_count * 4 + mod->patt_count * 4; x++)
        write8(BYTESMASHER);

    for (int x = 0; x < mod->inst_count; x++)
        Write_Instrument(&mod->instruments[x]);

    for (int x = 0; x < mod->samp_count; x++)
        Write_Sample(&mod->samples[x]);

    Mark_Patterns(mod);
    for (int x = 0; x < mod->patt_count; x++)
        Write_Pattern(&mod->patterns[x], mod->xm_mode);

    align32();

    u32 mas_size = (u32)file_tell_write() - MAS_OFFSET;

    file_seek_write((int)(MAS_OFFSET - 8u), SEEK_SET);
    write32(mas_size);

    file_seek_write(fpos_pointer, SEEK_SET);
    for (int x = 0; x < mod->inst_count; x++)
        write32(mod->instruments[x].parapointer);
    for (int x = 0; x < mod->samp_count; x++)
        write32(mod->samples[x].parapointer);
    for (int x = 0; x < mod->patt_count; x++)
        write32(mod->patterns[x].parapointer);

    return (int)mas_size;
}

static void Delete_Module(MAS_Module *mod)
{
    if (mod->instruments)
        mm_free(mod->instruments);
    if (mod->samples)
    {
        for (int x = 0; x < mod->samp_count; x++)
        {
            if (mod->samples[x].data)
                mm_free(mod->samples[x].data);
        }
        mm_free(mod->samples);
    }
    if (mod->patterns)
    {
        for (int x = 0; x < mod->patt_count; x++)
        {
            if (mod->patterns[x].data)   mm_free(mod->patterns[x].data);
            if (mod->patterns[x].cmarks) mm_free(mod->patterns[x].cmarks);
        }
        mm_free(mod->patterns);
    }
}
