// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)
// Copyright (c) 2026 Antonio Niño Díaz

#include "defs.h"
#include "mas.h"
#include "files.h"
#include "samples.h"
#include "simple.h"

static void *Sample_AllocateData(u32 sample_length)
{
    return mm_calloc(Sample_GetPaddedLength(sample_length), 2);
}

static void Sample_ReadData_MOD(void *data, u32 sample_length, u8 format, u16 it_compression)
{
    if (!data || sample_length == 0)
        return;

    s16 *sdata = Sample_GetFirstSample(data);
    if (it_compression == 0)
    {
        switch (format)
        {
            case SAMP_FORMAT_U8:
                for (u32 x = 0; x < sample_length; x++)
                    sdata[x] = (s16)(((s32)read8() - 0x80) * 256);
                break;
            case SAMP_FORMAT_S8:
                for (u32 x = 0; x < sample_length; x++)
                    sdata[x] = (s16)((s32)(s8)read8() * 256);
                break;
            case SAMP_FORMAT_U16:
                for (u32 x = 0; x < sample_length; x++)
                    sdata[x] = (s16)((u16)read16() - 0x8000u);
                break;
            case SAMP_FORMAT_S16:
                for (u32 x = 0; x < sample_length; x++)
                    sdata[x] = (s16)read16();
                break;
            default:
                break;
        }
        return;
    }

    for (u32 x = 0; x < sample_length; x++)
        sdata[x] = 0;

    u32 nbits;
    u32 dsize;
    u16 bsize;
    u16 range;

    if (format & SAMPF_16BIT)
    {
        nbits = 16;
        dsize = 4;
        bsize = 0x4000;
        range = 0xFFFF;
    }
    else
    {
        nbits = 8;
        dsize = 3;
        bsize = 0x8000;
        range = 0xFF;
    }

    for (u32 x = 0; x < sample_length; )
    {
        u32 size = read16();
        u8 *c_buffer = (u8 *)mm_alloc(size + 4u);
        if (!c_buffer)
            return;

        for (u32 i = 0; i < size; i++)
            c_buffer[i] = read8();
        for (u32 i = 0; i < 4u; i++)
            c_buffer[size + i] = 0;

        u32 block_length = bsize;
        if ((x + block_length) > sample_length)
            block_length = sample_length - x;

        u8 bit_width = (u8)(nbits + 1u);
        s16 d1 = 0;
        s16 d2 = 0;

        u32 bit_readpos = 0;
        for (u32 i = 0; i < block_length; )
        {
            if ((bit_readpos >> 3) > size + 1u)
            {
                mm_free(c_buffer);
                return;
            }
            u32 aux_value = readbits(c_buffer, bit_readpos, bit_width);
            bit_readpos += bit_width;

            if (bit_width < 7u)
            {
                if (aux_value == (1u << (bit_width - 1u)))
                {
                    aux_value = readbits(c_buffer, bit_readpos, dsize) + 1u;
                    bit_readpos += dsize;
                    bit_width = (u8)((aux_value < bit_width) ? aux_value : (aux_value + 1u));
                    continue;
                }
            }
            else if (bit_width < (nbits + 1u))
            {
                u16 border = (u16)((range >> ((nbits + 1u) - bit_width)) - (nbits / 2u));
                if (aux_value > border && aux_value <= (u32)(border + nbits))
                {
                    aux_value -= border;
                    bit_width = (u8)((aux_value < bit_width) ? aux_value : (aux_value + 1u));
                    continue;
                }
            }
            else if (bit_width == (nbits + 1u))
            {
                if (aux_value & (1u << nbits))
                {
                    bit_width = (u8)(aux_value + 1u);
                    continue;
                }
            }
            else
            {
                mm_free(c_buffer);
                return;
            }

            u32 vu = aux_value;
            if (bit_width < nbits)
            {
                u32 sign_bit = 1u << (bit_width - 1u);
                vu = (vu ^ sign_bit) - sign_bit;
            }

            u16 step = (u16)(vu << (16u - nbits));
            d1 = (s16)((u16)d1 + step);
            d2 = (s16)((u16)d2 + (u16)d1);

            s16 outv = (it_compression == 0x0215) ? d2 : d1;
            sdata[x++] = outv;
            i++;
        }

        mm_free(c_buffer);
    }
}

static void Sample_UnpackDeltaCoding(void *data, u32 sample_length)
{
    if (!data || sample_length == 0)
        return;
    u16 old = 0;
    s16 *sdata = Sample_GetFirstSample(data);
    for (u32 x = 0; x < sample_length; x++)
    {
        old = (u16)(old + (u16)sdata[x]);
        sdata[x] = (s16)old;
    }
}
