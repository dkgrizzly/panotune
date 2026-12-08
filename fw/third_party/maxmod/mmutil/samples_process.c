// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)
// Copyright (c) 2026 Antonio Niño Díaz

#define GBA_MIN_LOOP_SIZE 512

#include "defs.h"
#include "mas.h"
#include "files.h"
#include "samples.h"

static void Sample_PadEnd(Sample *samp, u32 count)
{
    if (count == 0 || !samp->data)
        return;

    u32 lpoint = samp->loop_start;
    u32 length = samp->sample_length;
    void *nd = mm_realloc(samp->data, (size_t)Sample_GetPaddedLength(length + count) * 2u);
    if (!nd)
        return;
    samp->data = nd;

    s16 *sdata = Sample_GetFirstSample(samp->data);
    if (samp->loop_type && samp->loop_end > samp->loop_start)
    {
        u32 loop_len = samp->loop_end - samp->loop_start;
        u32 lidx = 0;
        for (u32 x = 0; x < count; x++)
        {
            sdata[length + x] = sdata[lpoint + lidx];
            if (++lidx >= loop_len)
                lidx = 0;
        }
    }
    else
    {
        for (u32 x = 0; x < count; x++)
            sdata[length + x] = 0;
    }

    samp->sample_length = length + count;
    if (samp->loop_type)
    {
        u32 loop_len = samp->loop_end - samp->loop_start;
        samp->loop_start = samp->sample_length - loop_len;
        samp->loop_end = samp->sample_length;
    }
}

static void Unroll_Sample_Loop(Sample *samp, u32 count)
{
    if (!samp->loop_type || samp->loop_end <= samp->loop_start)
        return;
    u32 addition = count * (samp->loop_end - samp->loop_start);
    Sample_PadEnd(samp, addition);
    if (samp->loop_start >= addition)
        samp->loop_start -= addition;
    else
        samp->loop_start = 0;
}

static void Unroll_BIDI_Sample(Sample *samp)
{
    if (!samp->data || samp->loop_end <= samp->loop_start)
        return;

    u32 length = samp->loop_end;
    u32 looplen = samp->loop_end - samp->loop_start;

    void *nd = mm_realloc(samp->data, (size_t)Sample_GetPaddedLength(length + looplen) * 2u);
    if (!nd)
        return;
    samp->data = nd;

    s16 *sdata = Sample_GetFirstSample(samp->data);
    for (u32 x = 0; x < looplen; x++)
        sdata[length + x] = sdata[length - 1u - x];

    samp->loop_type = 1;
    samp->sample_length = samp->loop_end = length + looplen;
}

static void FixSample_GBA(Sample *samp)
{
    if (samp->loop_type == 2)
        Unroll_BIDI_Sample(samp);

    if (samp->loop_type && samp->loop_end > samp->loop_start)
    {
        u32 loop_length = samp->loop_end - samp->loop_start;
        if (loop_length < GBA_MIN_LOOP_SIZE)
            Unroll_Sample_Loop(samp, (GBA_MIN_LOOP_SIZE / loop_length) + 1u);
    }
}

static void Sample_Process(Sample *samp, InputTypes input_file_format)
{
    if (samp->sample_length == 0 || !samp->data)
    {
        samp->sample_length = 0;
        samp->loop_end = 0;
        samp->loop_start = 0;
        return;
    }

    if (samp->frequency < 100u)
        samp->frequency = 8363u;
    if (samp->frequency > 96000u)
        samp->frequency = 96000u;

    if (samp->loop_type)
    {
        if (samp->loop_start > samp->sample_length)
            samp->loop_start = samp->sample_length;
        if (samp->loop_end > samp->sample_length)
            samp->loop_end = samp->sample_length;
        if (samp->loop_end <= samp->loop_start)
            samp->loop_type = 0;
    }

    if ((samp->loop_type != 0) && (samp->loop_end != samp->sample_length))
    {
        if (input_file_format == INPUT_TYPE_MOD && samp->loop_start == 0)
            Sample_PadEnd(samp, samp->loop_end - samp->loop_start);
        else
            samp->sample_length = samp->loop_end;
    }

    FixSample_GBA(samp);

    const s16 *src = Sample_GetFirstSample(samp->data);
    if (samp->format & SAMPF_16BIT)
    {
        s16 *dst = (s16 *)samp->data;
        for (u32 x = 0; x < samp->sample_length; x++)
            dst[x] = src[x];
        samp->format = SAMPF_16BIT | SAMPF_SIGNED;
    }
    else
    {
        u8 *dst = (u8 *)samp->data;
        for (u32 x = 0; x < samp->sample_length; x++)
        {
            u8 top = (u8)(((u16)src[x]) >> 8);
            dst[x] = (u8)(top ^ 0x80u);
        }
        samp->format = SAMP_FORMAT_U8;
    }
}
