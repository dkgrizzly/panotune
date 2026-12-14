// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune M25P80 SPI Flash Driver & Sector-Locked PTCF Config Writer (0x0F0000)

#ifndef SPI_FLASH_H
#define SPI_FLASH_H

#include <stdint.h>
#include "panotune_regs.h"

#define GATEWARE_FLASH_OFFSET 0x000000u
#define GATEWARE_MAX_SLOT     0x0C0000u
#define SPIFS_FLASH_OFFSET     0x100000u
#define SPIFS_FLASH_SIZE       0x300000u
#define SPIFS_SECTOR_SIZE      4096u
#define G2_SPIFS_FLASH_OFFSET  0x980000u
#define G2_SPIFS_FLASH_SIZE    0x640000u
#define G2C_SPIFS_FLASH_OFFSET 0x6D0000u
#define G2C_SPIFS_FLASH_SIZE   0x120000u

typedef void (*spi_flash_yield_fn_t)(void);

void        spi_flash_set_yield_fn(spi_flash_yield_fn_t fn);
void        spi_flash_read(uint32_t addr, uint8_t *dst, uint32_t len);
uint8_t     spi_flash_wakeup(void);
uint32_t    spi_flash_rdid(void);
uint8_t     spi_flash_rdsr(void);
uint32_t    spi_flash_detect_bytes(uint32_t rdid);
const char *spi_flash_chip_name(uint32_t rdid);
int         spi_flash_region_read(uint32_t off, void *dst, uint32_t len);
int         spi_flash_region_prog(uint32_t off, const void *src, uint32_t len);
int         spi_flash_region_erase_4k(uint32_t off);
int         spi_flash_region_sync(void);
void        spi_flash_region_reset_cache(void);
uint32_t    spi_flash_crc32(const uint8_t *data, uint32_t len);
int      spi_flash_write_image(uint32_t flash_off, const uint8_t *data, uint32_t len);
int      ptcf_validate_mac(const uint8_t mac[6]);
int      ptcf_load(panotune_cfg_t *cfg);
int      ptcf_save(const panotune_cfg_t *cfg_in, int dry_run);
int      ptcf_save_async_start(const panotune_cfg_t *cfg_in);
int      ptcf_save_async_poll(void);
int      ptcf_save_async_busy(void);
int      ptcf_save_async_flush(void);

#endif
