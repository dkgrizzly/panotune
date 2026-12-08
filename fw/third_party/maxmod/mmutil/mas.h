// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)
// Copyright (c) 2026 Antonio Niño Díaz

#ifndef MAS_H__
#define MAS_H__

#include <mm_mas.h>
#include "defs.h"

#define SAMPF_16BIT         0x001
#define SAMPF_SIGNED        0x002
#define SAMPF_COMP          0x004

#define SAMP_FORMAT_U8      (0)
#define SAMP_FORMAT_U16     (SAMPF_16BIT)
#define SAMP_FORMAT_S8      (SAMPF_SIGNED)
#define SAMP_FORMAT_S16     (SAMPF_16BIT | SAMPF_SIGNED)
#define SAMP_FORMAT_ADPCM   (SAMPF_COMP)

#define MM_SFORMAT_ERROR    3

typedef struct tInstrument_Envelope
{
    u8      loop_start;
    u8      loop_end;
    u8      sus_start;
    u8      sus_end;
    u8      node_count;
    u16     node_x[25];
    u8      node_y[25];
    bool    env_filter;
    bool    env_valid;
    bool    env_enabled;
} Instrument_Envelope;

typedef struct tInstrument
{
    u32     parapointer;
    bool    is_valid;
    u8      global_volume;
    u8      setpan;
    u16     fadeout;
    u8      random_volume;
    u8      nna;
    u8      dct;
    u8      dca;
    u8      env_flags;
    u16     notemap[120];
    char    name[32];
    Instrument_Envelope envelope_volume;
    Instrument_Envelope envelope_pan;
    Instrument_Envelope envelope_pitch;
} Instrument;

typedef struct tSample
{
    u32     parapointer;
    u8      global_volume;
    u8      default_volume;
    u8      default_panning;
    u32     sample_length;
    u32     loop_start;
    u32     loop_end;
    u8      loop_type;
    u32     frequency;
    void   *data;

    u32     original_sample_length;
    u32     original_loop_start;
    u32     original_loop_end;

    u8      vibtype;
    u8      vibdepth;
    u8      vibspeed;
    u16     vibrate;

    u16     msl_index;
    u8      rsamp_index;
    u8      format;

    u32     datapointer;
    u16     it_compression;
    char    name[32];
    char    filename[12];
} Sample;

typedef struct tPatternEntry
{
    u8      note;
    u8      inst;
    u8      vol;
    u8      fx;
    u8      param;
} PatternEntry;

typedef struct tPattern
{
    u32           parapointer;
    u16           nrows;
    int           clength;
    PatternEntry *data;
    bool         *cmarks;
} Pattern;

typedef struct tMAS_Module
{
    char    title[32];
    u16     order_count;
    u16     inst_count;
    u16     samp_count;
    u16     patt_count;
    u16     restart_pos;
    bool    stereo;
    bool    inst_mode;
    u8      freq_mode;
    bool    old_effects;
    bool    link_gxx;
    bool    xm_mode;
    bool    old_mode;
    u8      global_volume;
    u16     initial_speed;
    u16     initial_tempo;
    u8      channel_volume[MAS_MAX_CHANNELS];
    u8      channel_panning[MAS_MAX_CHANNELS];
    u8      orders[MAS_MAX_PATTERN_ORDERS];
    Instrument *instruments;
    Sample     *samples;
    Pattern    *patterns;
} MAS_Module;

typedef mm_mas_pattern_effect MAS_PatternEffect;
typedef mm_mas_pattern_effect_extended MAS_PatternEffectExtended;
typedef mm_mas_waveform_type MAS_WaveformType;

static int  Pattern_Alloc(Pattern *patt, u16 nrows);
static int  Write_MAS(MAS_Module *mod, bool msl_dep);
static void Delete_Module(MAS_Module *mod);
static bool Pattern_Is_Used(MAS_Module *mod, unsigned int index);
static void Sanitize_Module(MAS_Module *mod);

#endif // MAS_H__
