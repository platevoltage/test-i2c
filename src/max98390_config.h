#pragma once
#include <stdint.h>

// ---------------------------------------------------------------------------
// MAX98390 hardware / register configuration for the CM108B I2S stream.
// Pico is the I2C master; CMedia keeps sending I2S.
// ---------------------------------------------------------------------------

static const uint8_t MAX98390_ADDR = 0x38;  // 7-bit (datasheet 0x70 is 8-bit)

// --- CM108B I2S format ---
static const uint16_t SAMPLE_RATE_HZ  = 48000;
static const uint16_t BCLK_PER_FRAME  = 64;

// Speaker gain (0x203D): 0x00 = mute, 0x01 = 3 dB, ... 0x05 = 15 dB.
static const uint8_t SPEAKER_GAIN = 0x05; // 15 dB

// DSM digital volume (0x23BA): 0.5 dB per step, 0xA0 = 0 dB.
static const uint8_t DSM_VOLUME = 0xA0; // 0 dB

// MAX98390 registers (16-bit addresses)
static const uint16_t REG_SOFTWARE_RESET     = 0x2000;
static const uint16_t REG_CLK_MON            = 0x2012;
static const uint16_t REG_DAT_MON            = 0x2014;
static const uint16_t REG_PCM_RX_EN_A        = 0x201B;
static const uint16_t REG_PCM_RX_EN_B        = 0x201C;
static const uint16_t REG_PCM_CH_SRC_1       = 0x2021;
static const uint16_t REG_PCM_MODE_CFG       = 0x2024;
static const uint16_t REG_PCM_MASTER_MODE    = 0x2025;
static const uint16_t REG_PCM_CLK_SETUP      = 0x2026;
static const uint16_t REG_PCM_SR_SETUP       = 0x2027;
static const uint16_t REG_PWR_GATE_CTL       = 0x2050;
static const uint16_t REG_AMP_EN             = 0x203A;
static const uint16_t REG_TONE_GEN_DC_CFG    = 0x203B;
static const uint16_t REG_SPK_SRC_SEL        = 0x203C;
static const uint16_t REG_SPK_GAIN           = 0x203D;
static const uint16_t REG_DSM_VOL_CTRL       = 0x23BA;
static const uint16_t REG_DSP_GLOBAL_EN      = 0x23E1;
static const uint16_t REG_GLOBAL_EN          = 0x23FF;