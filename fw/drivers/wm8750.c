// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Wolfson WM8750BL Stereo Codec I2C Driver (0x1A / 0x34)

#include "wm8750.h"
#include "panotune_regs.h"

#define WM8750_I2C_ADDR_WR 0x34u

#define WM_R0_LINVOL       0x00u
#define WM_R1_RINVOL       0x01u
#define WM_R2_LOUT1_VOL    0x02u
#define WM_R3_ROUT1_VOL    0x03u
#define WM_R5_ADC_DAC_CTRL 0x05u
#define WM_R7_IFACE        0x07u
#define WM_R8_SAMPLE_RATE  0x08u
#define WM_R10_LDAC_VOL    0x0Au
#define WM_R11_RDAC_VOL    0x0Bu
#define WM_R12_BASS        0x0Cu
#define WM_R13_TREBLE      0x0Du
#define WM_R15_RESET       0x0Fu
#define WM_R21_LADCVOL     0x15u
#define WM_R22_RADCVOL     0x16u
#define WM_R23_ADD1        0x17u
#define WM_R24_ADD2        0x18u
#define WM_R25_PWR1        0x19u
#define WM_R26_PWR2        0x1Au
#define WM_R31_ADC_IN_MODE 0x1Fu
#define WM_R32_ADCL_PATH   0x20u
#define WM_R33_ADCR_PATH   0x21u
#define WM_R34_LMIX1       0x22u
#define WM_R37_RMIX2       0x25u
#define WM_R40_LOUT2_VOL   0x28u
#define WM_R41_ROUT2_VOL   0x29u

static wm8750_route_t g_route       = WM8750_ROUTE_BOTH;
static uint8_t        g_volume      = 75u;
static int            g_mute        = 0;
static int            g_adc_hpf_off = 0;

static int i2c_wait(void)
{
    uint32_t t0 = REG_TIME_US_LO;
    while (REG_I2C_STATUS & I2C_STAT_BUSY) {
        if ((REG_TIME_US_LO - t0) > 20000u)
            return -1;
    }
    return 0;
}

static int i2c_op(uint32_t cmd)
{
    if (i2c_wait() < 0)
        return -1;
    REG_I2C_CMD = cmd;
    return i2c_wait();
}

int wm8750_write_reg(uint8_t reg, uint16_t val9)
{
    uint8_t b0 = (uint8_t)(((reg & 0x7Fu) << 1) | ((val9 >> 8) & 1u));
    uint8_t b1 = (uint8_t)(val9 & 0xFFu);

    if (i2c_op(I2C_OP_START) < 0)
        return -1;
    if (i2c_op(I2C_OP_WRITE | WM8750_I2C_ADDR_WR) < 0 || (REG_I2C_STATUS & I2C_STAT_ACK_ERR)) {
        (void)i2c_op(I2C_OP_STOP);
        return -2;
    }
    if (i2c_op(I2C_OP_WRITE | b0) < 0 || (REG_I2C_STATUS & I2C_STAT_ACK_ERR)) {
        (void)i2c_op(I2C_OP_STOP);
        return -3;
    }
    if (i2c_op(I2C_OP_WRITE | b1) < 0 || (REG_I2C_STATUS & I2C_STAT_ACK_ERR)) {
        (void)i2c_op(I2C_OP_STOP);
        return -4;
    }
    if (i2c_op(I2C_OP_STOP) < 0)
        return -5;
    return 0;
}

static uint16_t sr_for_hz(uint32_t sample_rate_hz)
{
    switch (sample_rate_hz) {
        case 44100u: return (0x10u << 1); // 256fs from 11.2896 MHz
        case 88200u: return (0x1Eu << 1); // 128fs from 11.2896 MHz
        case 96000u: return (0x0Eu << 1); // 128fs from 12.288 MHz
        case 48000u:
        default:     return (0x00u << 1); // 256fs from 12.288 MHz
    }
}

static uint8_t eq_db_to_code(int8_t db)
{
    if (db == 0)
        return 0x0Fu; // Bypass / flat
    // Map +9..-6 dB in 1.5 dB steps to datasheet linear codes 0..10
    int code = 6 - ((int)(db * 2) / 3);
    if (code < 0) code = 0;
    if (code > 10) code = 10;
    return (uint8_t)code;
}

int wm8750_init(uint32_t sample_rate_hz, int is_24bit)
{
    REG_I2C_CTRL = BOARD_IS_G2() ? 124u : 62u; // ~100 kHz I2C @ 50 MHz G2 / 25 MHz G1
    int rc = wm8750_write_reg(WM_R15_RESET, 0x000u);
    if (rc < 0)
        return rc;

    // Power VMID (50k) + VREF, then enable DACs & output route
    rc |= wm8750_write_reg(WM_R25_PWR1, 0x0C0u);
    rc |= wm8750_write_reg(WM_R23_ADD1, 0x1C1u); // VSEL=3 (3.3V), TOEN=1
    rc |= wm8750_set_route(WM8750_ROUTE_BOTH);
    rc |= wm8750_set_rate(sample_rate_hz, is_24bit);

    // Route Left/Right DACs to Left/Right Output Mixers
    rc |= wm8750_write_reg(WM_R34_LMIX1, 0x100u);
    rc |= wm8750_write_reg(WM_R37_RMIX2, 0x100u);

    // 0 dB DAC digital volume, flat EQ, 75% analog volume, unmuted
    rc |= wm8750_write_reg(WM_R10_LDAC_VOL, 0x1FFu);
    rc |= wm8750_write_reg(WM_R11_RDAC_VOL, 0x1FFu);
    rc |= wm8750_set_eq(0, 0);
    rc |= wm8750_set_volume(75u);
    rc |= wm8750_set_mute(0);
    return (rc == 0) ? 0 : -1;
}

int wm8750_set_rate(uint32_t sample_rate_hz, int is_24bit)
{
    uint16_t wl = is_24bit ? (2u << 2) : (0u << 2);
    int rc = wm8750_write_reg(WM_R7_IFACE, 0x002u | wl); // Slave Philips I2S
    rc |= wm8750_write_reg(WM_R8_SAMPLE_RATE, sr_for_hz(sample_rate_hz));
    return (rc == 0) ? 0 : -1;
}

static const uint8_t k_vol_lut[101] = {
    0x00u, 0x37u, 0x41u, 0x46u, 0x4Bu, 0x4Eu, 0x50u, 0x53u, 0x55u, 0x56u,
    0x58u, 0x59u, 0x5Au, 0x5Cu, 0x5Du, 0x5Eu, 0x5Fu, 0x5Fu, 0x60u, 0x61u,
    0x62u, 0x62u, 0x63u, 0x64u, 0x64u, 0x65u, 0x66u, 0x66u, 0x67u, 0x67u,
    0x68u, 0x68u, 0x69u, 0x69u, 0x69u, 0x6Au, 0x6Au, 0x6Bu, 0x6Bu, 0x6Bu,
    0x6Cu, 0x6Cu, 0x6Cu, 0x6Du, 0x6Du, 0x6Du, 0x6Eu, 0x6Eu, 0x6Eu, 0x6Fu,
    0x6Fu, 0x6Fu, 0x70u, 0x70u, 0x70u, 0x70u, 0x71u, 0x71u, 0x71u, 0x71u,
    0x72u, 0x72u, 0x72u, 0x72u, 0x73u, 0x73u, 0x73u, 0x73u, 0x73u, 0x74u,
    0x74u, 0x74u, 0x74u, 0x74u, 0x75u, 0x75u, 0x75u, 0x75u, 0x75u, 0x76u,
    0x76u, 0x76u, 0x76u, 0x76u, 0x76u, 0x77u, 0x77u, 0x77u, 0x77u, 0x77u,
    0x77u, 0x78u, 0x78u, 0x78u, 0x78u, 0x78u, 0x78u, 0x79u, 0x79u, 0x79u,
    0x79u
};

static int apply_output_volumes(void)
{
    // Map 0..100% -> 0 (mute) or reverse-log perceptual taper in 0x37..0x79 (-66..0 dB)
    uint16_t code        = (g_volume <= 100u) ? (uint16_t)k_vol_lut[g_volume] : 0x79u;
    uint16_t active_regv = 0x100u | code;
    uint16_t mute_regv   = 0x100u; // Bits 6:0 = 0 (analogue mute), bit 8 = immediate volume update
    uint16_t out1_regv   = (g_route == WM8750_ROUTE_SPEAKER)   ? mute_regv : active_regv;
    uint16_t out2_regv   = (g_route == WM8750_ROUTE_HEADPHONE) ? mute_regv : active_regv;

    int rc = wm8750_write_reg(WM_R2_LOUT1_VOL, out1_regv);
    rc |= wm8750_write_reg(WM_R3_ROUT1_VOL, out1_regv);
    rc |= wm8750_write_reg(WM_R40_LOUT2_VOL, out2_regv);
    rc |= wm8750_write_reg(WM_R41_ROUT2_VOL, out2_regv);
    return (rc == 0) ? 0 : -1;
}

int wm8750_set_volume(uint8_t vol_pct)
{
    if (vol_pct > 100u)
        vol_pct = 100u;
    g_volume = vol_pct;
    return apply_output_volumes();
}

int wm8750_set_mute(int mute)
{
    g_mute = (mute != 0);
    return wm8750_write_reg(WM_R5_ADC_DAC_CTRL,
                            (uint16_t)((g_mute ? 0x008u : 0x000u) | (g_adc_hpf_off ? 0x001u : 0x000u)));
}

uint8_t wm8750_get_volume(void)
{
    return g_volume;
}

int wm8750_get_mute(void)
{
    return g_mute;
}

int wm8750_set_eq(int8_t bass_db, int8_t treble_db)
{
    uint16_t r12 = eq_db_to_code(bass_db);
    uint16_t r13 = eq_db_to_code(treble_db);
    int rc = wm8750_write_reg(WM_R12_BASS, r12);
    rc |= wm8750_write_reg(WM_R13_TREBLE, r13);
    return (rc == 0) ? 0 : -1;
}

int wm8750_set_route(wm8750_route_t route)
{
    g_route = route;
    int rc = 0;
    if (g_route == WM8750_ROUTE_SPEAKER) {
        rc |= wm8750_write_reg(WM_R2_LOUT1_VOL, 0x100u);
        rc |= wm8750_write_reg(WM_R3_ROUT1_VOL, 0x100u);
    } else if (g_route == WM8750_ROUTE_HEADPHONE) {
        rc |= wm8750_write_reg(WM_R40_LOUT2_VOL, 0x100u);
        rc |= wm8750_write_reg(WM_R41_ROUT2_VOL, 0x100u);
    }

    uint16_t pwr2 = 0x180u; // DACL + DACR
    uint16_t add2 = 0x010u; // ROUT2INV=1 (required for BTL mono internal speaker across LOUT2/ROUT2)
    switch (g_route) {
        case WM8750_ROUTE_AUTO_HP:
            pwr2 |= 0x078u; // LOUT1 + ROUT1 + LOUT2 + ROUT2
            add2 |= 0x040u; // HPSWEN=1 | ROUT2INV=1
            break;
        case WM8750_ROUTE_HEADPHONE:
            pwr2 |= 0x060u; // LOUT1 + ROUT1
            break;
        case WM8750_ROUTE_SPEAKER:
            pwr2 |= 0x018u; // LOUT2 + ROUT2
            break;
        case WM8750_ROUTE_BOTH:
        default:
            pwr2 |= 0x078u; // Both outputs active
            break;
    }
    rc |= wm8750_write_reg(WM_R24_ADD2, add2);
    rc |= wm8750_write_reg(WM_R26_PWR2, pwr2);
    rc |= apply_output_volumes();
    return (rc == 0) ? 0 : -1;
}

int wm8750_adc_select(uint8_t lsel, uint8_t rsel, int dc_meas_in1, int enable)
{
    int rc = 0;
    if (enable) {
        g_adc_hpf_off = 1;
        rc |= wm8750_write_reg(WM_R25_PWR1, 0x0FCu);
        rc |= wm8750_write_reg(WM_R5_ADC_DAC_CTRL, (uint16_t)((g_mute ? 0x008u : 0x000u) | 0x001u));
        rc |= wm8750_write_reg(WM_R0_LINVOL, 0x117u);
        rc |= wm8750_write_reg(WM_R1_RINVOL, 0x117u);
        rc |= wm8750_write_reg(WM_R21_LADCVOL, 0x1C3u);
        rc |= wm8750_write_reg(WM_R22_RADCVOL, 0x1C3u);
        rc |= wm8750_write_reg(WM_R31_ADC_IN_MODE, dc_meas_in1 ? 0x030u : 0x000u);
        rc |= wm8750_write_reg(WM_R32_ADCL_PATH, (uint16_t)((lsel & 3u) << 6));
        rc |= wm8750_write_reg(WM_R33_ADCR_PATH, (uint16_t)((rsel & 3u) << 6));
    } else {
        g_adc_hpf_off = 0;
        rc |= wm8750_write_reg(WM_R5_ADC_DAC_CTRL, g_mute ? 0x008u : 0x000u);
        rc |= wm8750_write_reg(WM_R25_PWR1, 0x0C0u);
    }
    return (rc == 0) ? 0 : -1;
}

int wm8750_hp_sense_enable(int enable)
{
    int rc = 0;
    if (enable) {
        g_adc_hpf_off = 1;
        // Power Right ADC + Right PGA only (VMID50k | VREF | AINR | ADCR); keep Left ADC & MICB off
        rc |= wm8750_write_reg(WM_R25_PWR1, 0x0D4u);
        rc |= wm8750_write_reg(WM_R5_ADC_DAC_CTRL, (uint16_t)((g_mute ? 0x008u : 0x000u) | 0x001u));
        rc |= wm8750_write_reg(WM_R1_RINVOL, 0x117u);
        rc |= wm8750_write_reg(WM_R22_RADCVOL, 0x1C3u);
        rc |= wm8750_write_reg(WM_R31_ADC_IN_MODE, 0x000u);
        rc |= wm8750_write_reg(WM_R33_ADCR_PATH, (uint16_t)(2u << 6)); // RINPUT3, 0 dB micboost
    } else {
        g_adc_hpf_off = 0;
        rc |= wm8750_write_reg(WM_R5_ADC_DAC_CTRL, g_mute ? 0x008u : 0x000u);
        rc |= wm8750_write_reg(WM_R25_PWR1, 0x0C0u);
    }
    return (rc == 0) ? 0 : -1;
}

wm8750_route_t wm8750_get_route(void)
{
    return g_route;
}
