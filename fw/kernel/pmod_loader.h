// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime RV32IMC ELF32 Relocatable Module (*.pmod) Loader (REQ-MOD-001)

#ifndef PMOD_LOADER_H
#define PMOD_LOADER_H

#include <stdint.h>

#define PMOD_MAGIC      0x444F4D50u // "PMOD"
#define PMOD_ABI_VER    1u
#define PMOD_ARENA_BASE 0x40100000u
#define PMOD_ARENA_SIZE (2u * 1024u * 1024u)
#define PMOD_MAX_SLOTS  8u

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t abi_ver;
    uint16_t flags;
    uint32_t elf_size;
    uint32_t crc32;
} pmod_header_t;

typedef struct {
    const char *name;
    int (*probe)(const uint8_t *hdr, uint32_t len);
} pmod_codec_ops_t;

typedef struct {
    const char *name;
    int (*start)(const char *arg);
} pmod_proto_ops_t;

typedef struct {
    uint32_t abi_ver;
    void     (*log_puts)(const char *s);
    uint32_t (*time_us)(void);
    uint32_t (*crc32)(const void *data, uint32_t len);
    int      (*register_codec)(const pmod_codec_ops_t *ops);
    int      (*register_proto)(const pmod_proto_ops_t *ops);
} pmod_kernel_api_t;

typedef struct {
    uint8_t  active;
    char     name[24];
    uint32_t base_addr;
    uint32_t mem_size;
    int      (*init_fn)(const pmod_kernel_api_t *api);
    void     (*exit_fn)(void);
} pmod_slot_t;

typedef struct {
    pmod_kernel_api_t api;
    uint32_t          arena_next;
    pmod_slot_t       slots[PMOD_MAX_SLOTS];
    char              codec_name[24];
    uint32_t          codec_overrides;
    char              proto_name[24];
    uint32_t          proto_overrides;
} pmod_mgr_t;

void pmod_mgr_init(pmod_mgr_t *mgr, void (*log_puts_fn)(const char *s));
int  pmod_load(pmod_mgr_t *mgr, const char *name, const uint8_t *img, uint32_t img_len);
int  pmod_unload(pmod_mgr_t *mgr, const char *name);

#endif
