// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune SoC Hardware Register Definitions (SPEC-002)

#ifndef PANOTUNE_REGS_H
#define PANOTUNE_REGS_H

#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

// System / Timer / IRQ (0x1000_0000)
#define SYS_BASE          0x10000000u
#define REG_SYS_ID        REG32(SYS_BASE + 0x00u)
#define REG_SYS_STATUS    REG32(SYS_BASE + 0x04u)
#define REG_CACHE_CTRL    REG32(SYS_BASE + 0x08u)
#define REG_SOFT_RESET    REG32(SYS_BASE + 0x0Cu)
#define REG_TIME_US_LO    REG32(SYS_BASE + 0x10u)
#define REG_TIME_US_HI    REG32(SYS_BASE + 0x14u)
#define REG_MTIMECMP_LO   REG32(SYS_BASE + 0x18u)
#define REG_MTIMECMP_HI   REG32(SYS_BASE + 0x1Cu)
#define REG_IRQ_PENDING   REG32(SYS_BASE + 0x20u)
#define REG_IRQ_ENABLE    REG32(SYS_BASE + 0x24u)
#define REG_LPDDR_CAL     REG32(SYS_BASE + 0x28u)

#define CACHE_FLUSH_I     (1u << 0)
#define CACHE_FLUSH_D     (1u << 1)

// GPIO + Debug UART (0x1000_1000)
#define GPIO_BASE         0x10001000u
#define REG_GPIO_OUT      REG32(GPIO_BASE + 0x00u)
#define REG_GPIO_IN       REG32(GPIO_BASE + 0x04u)
#define REG_GPIO_IRQ_EN   REG32(GPIO_BASE + 0x08u)
#define REG_GPIO_IRQ_STAT REG32(GPIO_BASE + 0x0Cu)
#define REG_UART_DATA     REG32(GPIO_BASE + 0x10u)
#define REG_UART_STATUS   REG32(GPIO_BASE + 0x14u)
#define REG_UART_BAUD_DIV REG32(GPIO_BASE + 0x18u)

#define LED_RED_BIT       (1u << 0)
#define LED_GREEN_BIT     (1u << 1)
#define LED_BLUE_BIT      (1u << 2)
#define UART_TX_FULL      (1u << 0)
#define UART_TX_EMPTY     (1u << 1)
#define UART_RX_EMPTY     (1u << 2)

// SPI Flash Master (0x1000_2000)
#define SPI_BASE          0x10002000u
#define REG_SPI_CTRL      REG32(SPI_BASE + 0x00u)
#define REG_SPI_STATUS    REG32(SPI_BASE + 0x04u)
#define REG_SPI_TXRX      REG32(SPI_BASE + 0x08u)
#define REG_SPI_TXRX32    REG32(SPI_BASE + 0x0Cu)

#define SPI_CS_ASSERT     (1u << 0)
#define SPI_BUSY          (1u << 0)

// LPDDR Regions
#define LPDDR_CACHED_BASE   0x40000000u
#define LPDDR_UNCACHED_BASE 0x60000000u

// PTFW Boot Header (SPEC-003)
#define PTFW_MAGIC        0x57465450u
#define PTFW_VERSION      1u
#define PTFW_FLAG_LZ4     (1u << 0)
#define PTFW_FLASH_OFFSET 0x000C0000u
#define PTFW_MAX_SLOT     (192u * 1024u)

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t load_addr;
    uint32_t entry_addr;
    uint32_t payload_crc32;
    uint32_t header_crc32;
} ptfw_header_t;

#endif
