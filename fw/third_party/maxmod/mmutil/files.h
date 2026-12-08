// SPDX-License-Identifier: ISC
//
// Copyright (c) 2008 Mukunda Johnson (mukunda@maxmod.org)

#ifndef FILES_H__
#define FILES_H__

#include "deftypes.h"

#ifndef SEEK_SET
#define SEEK_SET 0
#endif

static u8   mmutil_read8(void);
static u16  mmutil_read16(void);
static u32  mmutil_read24(void);
static u32  mmutil_read32(void);
static void mmutil_write8(u8 v);
static void mmutil_write16(u16 v);
static void mmutil_write24(u32 v);
static void mmutil_write32(u32 v);
static void mmutil_align16(void);
static void mmutil_align32(void);
static void mmutil_skip8(u32 count);
static int  mmutil_seek_read(int offset, int mode);
static int  mmutil_seek_write(int offset, int mode);
static int  mmutil_tell_read(void);
static int  mmutil_tell_write(void);
static int  mmutil_get_byte_count(void);

static void *mm_alloc(size_t sz);
static void *mm_calloc(size_t n, size_t sz);
static void *mm_realloc(void *ptr, size_t new_sz);
static void  mm_free(void *ptr);
static void *mm_memset(void *dst, int c, size_t n);
static void *mm_memcpy(void *dst, const void *src, size_t n);

#define read8           mmutil_read8
#define read16          mmutil_read16
#define read24          mmutil_read24
#define read32          mmutil_read32
#define write8          mmutil_write8
#define write16         mmutil_write16
#define write24         mmutil_write24
#define write32         mmutil_write32
#define align16         mmutil_align16
#define align32         mmutil_align32
#define skip8           mmutil_skip8
#define file_seek_read  mmutil_seek_read
#define file_seek_write mmutil_seek_write
#define file_tell_read  mmutil_tell_read
#define file_tell_write mmutil_tell_write
#define file_get_byte_count mmutil_get_byte_count

#endif // FILES_H__
