// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune SoC Hardware Register Definitions (SPEC-002 / SPEC-005)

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
#define REG_GW_VERSION    REG32(SYS_BASE + 0x2Cu)
#define REG_GW_GIT_REV    REG32(SYS_BASE + 0x30u)

#ifndef PT_FW_VERSION
#define PT_FW_VERSION     "0.8.0"
#endif
#ifndef PT_FW_GIT_REV
#define PT_FW_GIT_REV     "00000000"
#endif
#ifndef PT_FW_GIT_DIRTY
#define PT_FW_GIT_DIRTY   0u
#endif

#define CACHE_FLUSH_I           (1u << 0)
#define CACHE_FLUSH_D           (1u << 1)
#define SYS_STAT_CRYPTO_PRESENT (1u << 2)

// GPIO + Debug UART (0x1000_1000)
#define GPIO_BASE         0x10001000u
#define REG_GPIO_OUT      REG32(GPIO_BASE + 0x00u)
#define REG_GPIO_IN       REG32(GPIO_BASE + 0x04u)
#define REG_GPIO_IRQ_EN   REG32(GPIO_BASE + 0x08u)
#define REG_GPIO_IRQ_STAT REG32(GPIO_BASE + 0x0Cu)
#define REG_UART_DATA     REG32(GPIO_BASE + 0x10u)
#define REG_UART_STATUS   REG32(GPIO_BASE + 0x14u)
#define REG_UART_BAUD_DIV REG32(GPIO_BASE + 0x18u)
#define REG_GPIO_LED_PWM  REG32(GPIO_BASE + 0x1Cu)

#define LED_RED_BIT       (1u << 0)
#define LED_GREEN_BIT     (1u << 1)
#define LED_BLUE_BIT      (1u << 2)
#define GPIO_LED_PWM_EN   (1u << 24)
#define GPIO_USB_RST_N    (1u << 4)
#define GPIO_UHUB_RST_N   (1u << 5)
#define GPIO_ETH_RST_N    (1u << 6)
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

// Audio IDT ICS307M + I2C Master (0x1000_3000)
#define IDT_I2C_BASE       0x10003000u
#define REG_IDT_WORD       REG32(IDT_I2C_BASE + 0x00u)
#define REG_IDT_STATUS     REG32(IDT_I2C_BASE + 0x04u)
#define REG_I2C_CTRL       REG32(IDT_I2C_BASE + 0x10u)
#define REG_I2C_CMD        REG32(IDT_I2C_BASE + 0x14u)
#define REG_I2C_STATUS     REG32(IDT_I2C_BASE + 0x18u)

#define IDT_STAT_BUSY      (1u << 0)
#define I2C_OP_START       (1u << 8)
#define I2C_OP_STOP        (2u << 8)
#define I2C_OP_WRITE       (3u << 8)
#define I2C_OP_READ        (4u << 8)
#define I2C_READ_NACK      (1u << 11)
#define I2C_STAT_BUSY      (1u << 8)
#define I2C_STAT_ACK_ERR   (1u << 9)

// Audio I2S TX + LPDDR DMA Engine (0x1000_4000)
#define AUD_BASE           0x10004000u
#define REG_AUD_CTRL       REG32(AUD_BASE + 0x00u)
#define REG_AUD_STATUS     REG32(AUD_BASE + 0x04u)
#define REG_AUD_DMA_BASE   REG32(AUD_BASE + 0x08u)
#define REG_AUD_DMA_LEN    REG32(AUD_BASE + 0x0Cu)
#define REG_AUD_DMA_RD_OFF REG32(AUD_BASE + 0x10u)
#define REG_AUD_IRQ_STAT   REG32(AUD_BASE + 0x14u)
#define REG_AUD_FRAMES     REG32(AUD_BASE + 0x18u)
#define REG_AUD_UNDERRUNS  REG32(AUD_BASE + 0x1Cu)
#define REG_AUD_PEAK_LR      REG32(AUD_BASE + 0x20u)
#define REG_AUD_SLIP_CTRL    REG32(AUD_BASE + 0x24u)
#define REG_AUD_SLIP_COUNT   REG32(AUD_BASE + 0x28u)
#define REG_AUD_PEAK_BASS_LR REG32(AUD_BASE + 0x2Cu)
#define REG_AUD_PEAK_TREB_LR REG32(AUD_BASE + 0x30u)
#define REG_AUD_FIFO_PUSH    REG32(AUD_BASE + 0x34u)
#define REG_AUD_ADC_LR       REG32(AUD_BASE + 0x38u)
#define REG_AUD_ADC_CNT      REG32(AUD_BASE + 0x3Cu)

#define AUD_CTRL_TX_EN     (1u << 0)
#define AUD_CTRL_DMA_EN    (1u << 1)
#define AUD_CTRL_FMT_24B   (1u << 2)
#define AUD_CTRL_RATE_2X   (1u << 3)
#define AUD_CTRL_MUTE      (1u << 4)
#define AUD_CTRL_FIFO_CLR  (1u << 5)
#define AUD_CTRL_IRQ_HALF  (1u << 6)
#define AUD_CTRL_IRQ_WRAP  (1u << 7)
#define AUD_CTRL_IRQ_UND   (1u << 8)
#define AUD_CTRL_MONO_EN   (1u << 9)
#define AUD_CTRL_ADC_EN    (1u << 10)
#define AUD_SLIP_REQ_DROP  (1u << 0)
#define AUD_SLIP_REQ_DUP   ((1u << 0) | (1u << 1))

// Ethernet 10/100 MII MAC + MDIO (0x1000_5000)
#define ETH_BASE          0x10005000u
#define REG_ETH_CTRL      REG32(ETH_BASE + 0x000u)
#define REG_ETH_STATUS    REG32(ETH_BASE + 0x004u)
#define REG_ETH_RX_LEN    REG32(ETH_BASE + 0x008u)
#define REG_ETH_RX_POP    REG32(ETH_BASE + 0x00Cu)
#define REG_ETH_TX_PUSH   REG32(ETH_BASE + 0x010u)
#define REG_ETH_MDIO_CMD  REG32(ETH_BASE + 0x014u)
#define REG_ETH_MDIO_DATA REG32(ETH_BASE + 0x018u)
#define REG_ETH_RX_DROPS  REG32(ETH_BASE + 0x01Cu)
#define REG_ETH_TX_COUNT  REG32(ETH_BASE + 0x020u)
#define REG_ETH_RX_COUNT  REG32(ETH_BASE + 0x024u)
#define ETH_BUF_PTR       ((volatile uint32_t *)(ETH_BASE + 0x800u))

#define ETH_CTRL_RX_EN    (1u << 0)
#define ETH_CTRL_TX_EN    (1u << 1)
#define ETH_CTRL_IRQ_RX   (1u << 2)
#define ETH_CTRL_IRQ_TX   (1u << 3)
#define ETH_CTRL_GMII     (1u << 4)
#define ETH_CTRL_SOFT_RST (1u << 31)

#define ETH_STAT_RX_AVAIL (1u << 0)
#define ETH_STAT_TX_READY (1u << 1)
#define ETH_STAT_MDIO_BSY (1u << 2)
#define ETH_STAT_PHY_LINK (1u << 3)
#define ETH_STAT_PHY_INT  (1u << 4)
#define ETH_STAT_RX_FULL  (1u << 5)
#define ETH_STAT_TX_BUSY  (1u << 6)

#define ETH_MDIO_READ     (1u << 10)

// USB Host Bridge (0x2000_0000 ISP1761 Window + 0x2004_0000 Bridge/I2C)
#define USB_BASE              0x20000000u
#define USB_BRIDGE_BASE       0x20040000u
#define REG_USB_BRIDGE_CTRL   REG32(USB_BRIDGE_BASE + 0x00u)
#define REG_USB_BRIDGE_STATUS REG32(USB_BRIDGE_BASE + 0x04u)
#define REG_UHUB_I2C_OUT      REG32(USB_BRIDGE_BASE + 0x08u)

#define USB_BRIDGE_DCM_LOCKED (1u << 0)
#define USB_BRIDGE_IRQ_RAW    (1u << 1)
#define USB_BRIDGE_UHUB_HS    (1u << 2)
#define USB_BRIDGE_SCL_IN     (1u << 3)
#define USB_BRIDGE_SDA_IN     (1u << 4)
#define UHUB_I2C_SCL_OE_N     (1u << 0)
#define UHUB_I2C_SDA_OE_N     (1u << 1)

// Panologic G2 ULPI USB Host Registers (0x2000_0000 when SYS_ID == SYS_ID_G2)
#define REG_ULPI_ID           REG32(USB_BASE + 0x00u)
#define REG_ULPI_CTRL         REG32(USB_BASE + 0x04u)
#define REG_ULPI_STAT         REG32(USB_BASE + 0x08u)
#define REG_ULPI_PHY_REG      REG32(USB_BASE + 0x0Cu)
#define REG_ULPI_XFER         REG32(USB_BASE + 0x10u)
#define ULPI_TX_BUF(i)        REG32(USB_BASE + 0x40u + ((uint32_t)(i) * 4u))
#define ULPI_RX_BUF(i)        REG32(USB_BASE + 0x80u + ((uint32_t)(i) * 4u))
#define ULPI_DBG_BUF(i)       REG32(USB_BASE + 0xC0u + ((uint32_t)(i) * 4u))

#define ULPI_ID_MAGIC         0x554C5049u /* "ULPI" */
#define ULPI_CTRL_PHY_RST_N   (1u << 0)
#define ULPI_CTRL_SOF_EN      (1u << 2)
#define ULPI_CTRL_LS_PRE      (1u << 3)

#define ULPI_STAT_BUSY        (1u << 0)
#define ULPI_STAT_LINE_SHIFT  1u
#define ULPI_STAT_LINE_MASK   (0x3u << 1)
#define ULPI_STAT_VBUS_VALID  (1u << 3)
#define ULPI_STAT_RX_OK       (1u << 4)
#define ULPI_STAT_RX_TMO      (1u << 5)
#define ULPI_STAT_RX_CRC_ERR  (1u << 6)
#define ULPI_STAT_RX_PID_SHIFT 8u
#define ULPI_STAT_RX_LEN_SHIFT 12u
#define ULPI_STAT_SOF_SHIFT   19u

#define ULPI_PHY_RD           (1u << 14)
#define ULPI_PHY_ADDR_SHIFT   8u

#define ULPI_XFER_LEN_MASK    0x7Fu
#define ULPI_XFER_EP_SHIFT    7u
#define ULPI_XFER_ADDR_SHIFT  11u
#define ULPI_XFER_PID_SHIFT   18u
#define ULPI_XFER_DATA1       (1u << 22)
#define ULPI_XFER_HAS_DATA    (1u << 23)
#define ULPI_XFER_SEND_ACK    (1u << 24)

// Optional Text-Only 640x480 4096/256xRGB888-Color VGA Controller (0x1000_6000)
#define VGA_BASE              0x10006000u
#define REG_VGA_CTRL          REG32(VGA_BASE + 0x00u)
#define REG_VGA_STATUS        REG32(VGA_BASE + 0x04u)
#define REG_VGA_FB_BASE       REG32(VGA_BASE + 0x08u)
#define REG_VGA_CURSOR        REG32(VGA_BASE + 0x0Cu)
#define REG_VGA_DDC           REG32(VGA_BASE + 0x10u)
#define REG_VGA_HV_CNT        REG32(VGA_BASE + 0x14u)
#define REG_VGA_SPR_CTRL      REG32(VGA_BASE + 0x18u)
#define REG_VGA_SPR_POS       REG32(VGA_BASE + 0x1Cu)
#define REG_VGA_SPR_BASE      REG32(VGA_BASE + 0x20u)
#define REG_VGA_VU_STYLE      REG32(VGA_BASE + 0x24u)
#define VGA_PAL_BASE          0x10006400u
#define VGA_FONT_BASE         0x10007000u

#define VGA_CTRL_EN           (1u << 0)
#define VGA_CTRL_BLANK        (1u << 1)
#define VGA_CTRL_TEST_PAT     (1u << 2)
#define VGA_CTRL_VSYNC_IRQ_EN (1u << 3)
#define VGA_CTRL_PAL_EN       (1u << 4)

#define VGA_SPR_EN            (1u << 0)
#define VGA_SPR_2X            (1u << 1)

#define VGA_STAT_VBLANK_IRQ   (1u << 0)
#define VGA_STAT_IN_VBLANK    (1u << 1)
#define VGA_STAT_DMA_BUSY     (1u << 2)
#define VGA_STAT_DMA_OVERRUN  (1u << 3)

#define VGA_DDC_SCL_OE_N      (1u << 0)
#define VGA_DDC_SDA_OE_N      (1u << 1)
#define VGA_DDC_ENC_SCL_OE_N  (1u << 2)
#define VGA_DDC_ENC_SDA_OE_N  (1u << 3)
#define VGA_DDC_SCL_IN        (1u << 8)
#define VGA_DDC_SDA_IN        (1u << 9)
#define VGA_DDC_ENC_SCL_IN    (1u << 10)
#define VGA_DDC_ENC_SDA_IN    (1u << 11)

#define VGA_FB_PHYS           0x00F80000u
#define VGA_FB_PAGE0_UNCACHED ((volatile uint32_t *)0x60F80000u)
#define VGA_FB_PAGE1_UNCACHED ((volatile uint32_t *)0x60F84000u)
#define VGA_SPR_PHYS          0x00FA0000u
#define VGA_SPR_UNCACHED      ((volatile uint32_t *)0x60FA0000u)

// Hardware Crypto Accelerator (0x1000_8000, M18)
#define CRYPTO_BASE           0x10008000u
#define REG_CRYPTO_ID         REG32(CRYPTO_BASE + 0x000u)
#define REG_CRYPTO_CAP        REG32(CRYPTO_BASE + 0x004u)
#define REG_CRYPTO_AES_CTRL   REG32(CRYPTO_BASE + 0x010u)
#define REG_CRYPTO_AES_STAT   REG32(CRYPTO_BASE + 0x014u)
#define REG_CRYPTO_AES_KEY(i) REG32(CRYPTO_BASE + 0x020u + ((uint32_t)(i) * 4u))
#define REG_CRYPTO_AES_BLK(i) REG32(CRYPTO_BASE + 0x040u + ((uint32_t)(i) * 4u))
#define REG_CRYPTO_AES_RES(i) REG32(CRYPTO_BASE + 0x050u + ((uint32_t)(i) * 4u))
#define REG_CRYPTO_GHASH_CTRL REG32(CRYPTO_BASE + 0x080u)
#define REG_CRYPTO_GHASH_STAT REG32(CRYPTO_BASE + 0x084u)
#define REG_CRYPTO_GHASH_H(i) REG32(CRYPTO_BASE + 0x090u + ((uint32_t)(i) * 4u))
#define REG_CRYPTO_GHASH_X(i) REG32(CRYPTO_BASE + 0x0A0u + ((uint32_t)(i) * 4u))
#define REG_CRYPTO_GHASH_Y(i) REG32(CRYPTO_BASE + 0x0B0u + ((uint32_t)(i) * 4u))
#define REG_CRYPTO_CC_CTRL    REG32(CRYPTO_BASE + 0x100u)
#define REG_CRYPTO_CC_STAT    REG32(CRYPTO_BASE + 0x104u)
#define REG_CRYPTO_CC_KEY(i)  REG32(CRYPTO_BASE + 0x110u + ((uint32_t)(i) * 4u))
#define REG_CRYPTO_CC_IV(i)   REG32(CRYPTO_BASE + 0x130u + ((uint32_t)(i) * 4u))
#define REG_CRYPTO_CC_CTR     REG32(CRYPTO_BASE + 0x13Cu)
#define REG_CRYPTO_CC_OUT(i)  REG32(CRYPTO_BASE + 0x140u + ((uint32_t)(i) * 4u))

#define CRYPTO_ID_MAGIC       0x50544352u
#define CRYPTO_CAP_AES        (1u << 0)
#define CRYPTO_CAP_GHASH      (1u << 1)
#define CRYPTO_CAP_CHACHA     (1u << 2)
#define CRYPTO_CAP_AES_DEC    (1u << 3)
#define CRYPTO_AES_INIT       (1u << 0)
#define CRYPTO_AES_NEXT       (1u << 1)
#define CRYPTO_AES_ENC        (1u << 2)
#define CRYPTO_AES_KEY256     (1u << 3)
#define CRYPTO_STAT_READY     (1u << 0)
#define CRYPTO_STAT_VALID     (1u << 1)
#define CRYPTO_GHASH_CLR      (1u << 0)
#define CRYPTO_GHASH_NEXT     (1u << 1)
#define CRYPTO_GHASH_LOAD     (1u << 2)
#define CRYPTO_CC_INIT        (1u << 0)
#define CRYPTO_CC_NEXT        (1u << 1)
#define CRYPTO_CC_ROUNDS(r)   (((uint32_t)(r) & 0x1Fu) << 3)

// LPDDR Regions (Uncached top 16 KB reserved for netboot scratch & handoff)
#define LPDDR_CACHED_BASE        0x40000000u
#define LPDDR_UNCACHED_BASE      0x60000000u
#define SPIFS_SECTOR_CACHE_ADDR  0x41F00000u
#define NETBOOT_SCRATCH_RX       0x61FFC000u
#define NETBOOT_SCRATCH_TX       0x61FFC800u
#define BOOT_INFO_ADDR           0x41FFF000u
#define BOOT_INFO_UNCACHED       0x61FFF000u

// PTFW Boot Header (SPEC-003) & PTCF SPI Flash Config Sector (SPEC-005)
#define PTFW_MAGIC        0x57465450u
#define PTFW_VERSION      1u
#define PTFW_FLAG_LZ4     (1u << 0)
#define PTFW_FLASH_OFFSET 0x000C0000u
#define PTFW_MAX_SLOT     (192u * 1024u)

#define SYS_ID_G1               0x50540001u
#define SYS_ID_G2               0x50540002u
#define SYS_ID_G2C              0x50540003u

#ifdef __riscv
#define BOARD_IS_G2()           (REG_SYS_ID == SYS_ID_G2 || REG_SYS_ID == SYS_ID_G2C)
#define BOARD_IS_G2C()          (REG_SYS_ID == SYS_ID_G2C)
#elif defined(PANOTUNE_HOST_BOARD_HOOK)
extern int panotune_host_is_g2(void);
#define BOARD_IS_G2()           (panotune_host_is_g2() != 0)
#define BOARD_IS_G2C()          (panotune_host_is_g2() == 2)
#else
#define BOARD_IS_G2()           (0)
#define BOARD_IS_G2C()          (0)
#endif

#define G2_GATEWARE_FLASH_OFFSET  0x00480000u
#define G2_GATEWARE_MAX_SLOT      0x00440000u
#define G2_FACTORY_MAC_OFFSET     0x008C000Du
#define G2_PTFW_FLASH_OFFSET      0x00900000u
#define G2_PTFW_MAX_SLOT          0x00040000u
#define G2_PTCF_FLASH_OFFSET      0x00940000u
#define G2_LDR_SETTINGS_OFFSET    0x00FC0000u

#define G2C_GATEWARE_FLASH_OFFSET 0x00280000u
#define G2C_GATEWARE_MAX_SLOT     0x00330000u
#define G2C_PTFW_FLASH_OFFSET     0x005B0000u
#define G2C_PTFW_MAX_SLOT         0x00040000u
#define G2C_PTCF_FLASH_OFFSET     0x005F0000u
#define G2C_FACTORY_MAC_OFFSET_A  0x006C000Du
#define G2C_FACTORY_MAC_OFFSET_B  0x006B000Du
#define G2C_LDR_SETTINGS_OFFSET   0x007F0000u

#define G1_FLASH_SECTOR_SIZE      0x00010000u
#define G2_FLASH_SECTOR_SIZE      0x00040000u
#define G2C_FLASH_SECTOR_SIZE     0x00010000u

static inline uint32_t gateware_flash_offset(void) { return BOARD_IS_G2C() ? G2C_GATEWARE_FLASH_OFFSET : (BOARD_IS_G2() ? G2_GATEWARE_FLASH_OFFSET : 0x00000000u); }
static inline uint32_t gateware_max_slot(void)     { return BOARD_IS_G2C() ? G2C_GATEWARE_MAX_SLOT     : (BOARD_IS_G2() ? G2_GATEWARE_MAX_SLOT     : 0x000C0000u); }
static inline uint32_t ptfw_flash_offset(void)     { return BOARD_IS_G2C() ? G2C_PTFW_FLASH_OFFSET     : (BOARD_IS_G2() ? G2_PTFW_FLASH_OFFSET     : PTFW_FLASH_OFFSET); }
static inline uint32_t ptfw_max_slot(void)         { return BOARD_IS_G2()  ? G2_PTFW_MAX_SLOT          : PTFW_MAX_SLOT; }
static inline uint32_t ptcf_flash_offset(void)     { return BOARD_IS_G2C() ? G2C_PTCF_FLASH_OFFSET     : (BOARD_IS_G2() ? G2_PTCF_FLASH_OFFSET     : 0x000F0000u); }
static inline uint32_t flash_sector_size(void)     { return BOARD_IS_G2C() ? G2C_FLASH_SECTOR_SIZE     : (BOARD_IS_G2() ? G2_FLASH_SECTOR_SIZE     : G1_FLASH_SECTOR_SIZE); }

#define PTCF_MAGIC        0x46435450u
#define PTCF_VERSION      1u
#define PTCF_FLASH_OFFSET 0x000F0000u
#define PTCF_V1_SIZE      32u
#define PTCF_V2_SIZE      92u
#define PTCF_V3_SIZE      180u
#define PTCF_V4_SIZE      192u
#define PTCF_V5_SIZE      208u
#define PTCF_V6_SIZE      220u
#define PTCF_V7_SIZE      300u
#define PTCF_V8_SIZE      480u
#define PTCF_EXT_MAGIC    0x32585450u
#define PTCF_EXT3_MAGIC   0x33585450u
#define PTCF_EXT4_MAGIC   0x34585450u
#define PTCF_EXT5_MAGIC   0x35585450u
#define PTCF_EXT6_MAGIC   0x36585450u
#define PTCF_EXT7_MAGIC   0x37585450u
#define PTCF_EXT8_MAGIC   0x38585450u
#define PTCF_EXT_F_LED    (1u << 0)
#define LED_STATE_COUNT   6u
#define PTCF_DEV_NAME_MAX 48u
#define PTCF_HOST_NAME_MAX 32u
#define PTCF_NTP_SRV_MAX  64u
#define PTCF_OTA_URL_MAX  160u

#define BOOT_INFO_MAGIC   0x49425450u
#define BOOT_INFO_VERSION 1u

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

typedef struct __attribute__((packed)) {
    uint8_t preset;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t scale;
    uint8_t bright;
    uint8_t speed; /* 1..255 speed override (0 treated as 128 = 1.0x) */
    uint8_t rsv;
} led_state_cfg_t;

typedef struct __attribute__((packed)) {
    uint32_t        magic;
    uint16_t        version;
    uint16_t        flags;
    uint8_t         mac[6];
    uint16_t        reserved0;
    uint32_t        static_ip;
    uint32_t        static_mask;
    uint32_t        static_gw;
    uint32_t        crc32;
    uint32_t        ext_magic;
    uint16_t        ext_size;
    uint16_t        ext_flags;
    led_state_cfg_t led_states[LED_STATE_COUNT];
    uint32_t        ext_crc32;
    uint32_t        ext3_magic;
    char            device_name[PTCF_DEV_NAME_MAX];
    char            hostname[PTCF_HOST_NAME_MAX];
    uint32_t        ext3_crc32;
    uint32_t        ext4_magic;
    uint8_t         vga_vu_mode;   /* 0 = full-range stereo, 1 = bass/treble stereo, 2 = disabled (hidden) */
    uint8_t         vga_led_theme; /* 0 = fixed palette, 1 = rotate VGA theme hue to LED */
    uint8_t         ext4_rsv[2];
    uint32_t        ext4_crc32;
    uint32_t        ext5_magic;
    uint8_t         vga_vu_style;     /* 0..3: hardware VU glyph render mode */
    uint8_t         vga_vu_theme;     /* 0..9: VU meter RGB888 theme */
    uint8_t         vga_vu_hue;       /* 0..255: VU gradient hue slider */
    uint8_t         vga_vu_led_theme; /* 0 = fixed VU theme, 1 = VU palette follows LED hue */
    uint8_t         ext5_rsv[4];
    uint32_t        ext5_crc32;
    uint32_t        ext6_magic;
    uint8_t         vga_ui_theme; /* 0 = PanoTune Default, 1 = Cable Music, 2 = Green Phosphor, 3 = Gas Plasma */
    uint8_t         ext6_rsv[3];
    uint32_t        ext6_crc32;
    uint32_t        ext7_magic;                   /* "PTX7" */
    uint8_t         ntp_enabled;                  /* 0 = disabled (default), 1 = daily auto-sync */
    uint8_t         ntp_hour;                     /* 0..23 UTC */
    uint8_t         ntp_minute;                   /* 0..59 UTC */
    uint8_t         vga_clock_en;                 /* 0 = off, 1 = show clock on VGA when USB & Net hidden */
    uint8_t         vga_clock_24h;                /* 0 = 12h AM/PM, 1 = 24h */
    uint8_t         ext7_rsv0;                    /* 0 */
    int16_t         tz_offset_min;                /* -720..+840 minutes from UTC */
    char            ntp_server[PTCF_NTP_SRV_MAX]; /* default "pool.ntp.org" */
    uint32_t        ext7_crc32;
    uint32_t        ext8_magic;                   /* "PTX8" */
    uint8_t         ota_mode;                     /* 0=disabled, 1=check, 2=download, 3=apply */
    uint8_t         ota_hour;                     /* 0..23 UTC (default 4) */
    uint8_t         ota_minute;                   /* 0..59 UTC (default 0) */
    uint8_t         vga_show_dev_name;            /* 0="PanoTune", 1=device_name on VGA banner */
    uint8_t         ota_gw_reboot_pending;        /* 1 if gateware flashed and awaiting power cycle */
    uint8_t         ext8_rsv[3];
    uint32_t        ota_gw_prev_rev;              /* REG_GW_GIT_REV prior to OTA gateware flash */
    char            ota_url[PTCF_OTA_URL_MAX];    /* "" -> default GitHub Releases manifest URL */
    uint32_t        ext8_crc32;
} panotune_cfg_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint8_t  lpddr_rd_tap;
    uint8_t  reserved0;
    uint8_t  mac[6];
    uint16_t console_port;
    uint32_t ip_addr;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t console_ip;
} boot_info_t;

#endif
