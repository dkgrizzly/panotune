// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)

#include "defs.h"
#include "mas.h"
#include "simple.h"
#include "files.h"
#include "samples.h"

static u32 readbits(u8 *buffer, unsigned int pos, unsigned int size)
{
    u32 result = 0;

    for (u32 i = 0; i < size; i++)
    {
        u32 byte_pos = (pos + i) >> 3;
        u32 bit_pos = (pos + i) & 7u;
        result |= (u32)((buffer[byte_pos] >> bit_pos) & 1u) << i;
    }

    return result;
}

static int clamp_u8(int value)
{
    if (value < 0)
        value = 0;
    else if (value > 255)
        value = 255;
    return value;
}
