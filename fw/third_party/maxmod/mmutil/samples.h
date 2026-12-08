// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)

#ifndef SAMPLES_H__
#define SAMPLES_H__

#include "defs.h"

#define MM_SAMPLE_SRC_ORDER 4u

static inline u32 Sample_GetPaddedLength(u32 sample_length)
{
    return sample_length + MM_SAMPLE_SRC_ORDER - 1u + (MM_SAMPLE_SRC_ORDER / 2u);
}

static inline s16 *Sample_GetFirstSample(void *data)
{
    s16 *sdata = (s16 *)data;
    return sdata + (MM_SAMPLE_SRC_ORDER - 1u) / 2u;
}

static void *Sample_AllocateData(u32 sample_length);
static void  Sample_ReadData_MOD(void *data, u32 sample_length, u8 format, u16 it_compression);
static void  Sample_UnpackDeltaCoding(void *data, u32 sample_length);
static void  Sample_Process(Sample *samp, InputTypes input_file_format);

#endif // SAMPLES_H__
