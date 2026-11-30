#include "dsm_param.h"
#include "max98390_config.h"
#include <Arduino.h>
#include <Wire.h>

// ---------------------------------------------------------------------------
// MAX98390 init for the CM108B I2S stream. Pico is the I2C master.
// No debug output: just the register-write procedure.
// ---------------------------------------------------------------------------

static void writeRegister(uint16_t reg, uint8_t value) {
  Wire.beginTransmission(MAX98390_ADDR);
  Wire.write(static_cast<uint8_t>(reg >> 8));
  Wire.write(static_cast<uint8_t>(reg & 0xFF));
  Wire.write(value);
  Wire.endTransmission();
}

static bool writeRegisterBlock(uint16_t startReg, const uint8_t *data,
                               uint16_t len) {
  const uint16_t CHUNK = 32;
  uint16_t offset = 0;
  while (offset < len) {
    uint16_t count = (len - offset > CHUNK) ? CHUNK : (len - offset);
    Wire.beginTransmission(MAX98390_ADDR);
    Wire.write(static_cast<uint8_t>((startReg + offset) >> 8));
    Wire.write(static_cast<uint8_t>((startReg + offset) & 0xFF));
    for (uint16_t i = 0; i < count; ++i)
      Wire.write(data[offset + i]);
    if (Wire.endTransmission() != 0)
      return false;
    offset += count;
  }
  return true;
}

static void applyPcmPath() {
  writeRegister(REG_TONE_GEN_DC_CFG, 0x00);
  writeRegister(REG_SPK_SRC_SEL, 0x00);
  writeRegister(REG_PCM_MODE_CFG, 0x40);    // 16-bit standard I2S
  writeRegister(REG_PCM_MASTER_MODE, 0x1C); // slave, 12.288 MHz MCLK
  writeRegister(REG_PCM_CLK_SETUP, 0x44);   // 64 BCLK/LRCLK
  writeRegister(REG_PCM_SR_SETUP, 0x08);    // 48 kHz
  writeRegister(REG_PCM_RX_EN_A, 0x03);     // channels 0 and 1
  writeRegister(REG_PCM_RX_EN_B, 0x00);
  writeRegister(REG_PCM_CH_SRC_1, 0x10); // main left, bass right
}

static void loadDsmParams() {
#if DSM_PARAM_PRESENT
  // ENV_TRACK_HEADROOM / BOOST_BYPASS1 / FET_SCALING3 are part of the tuning
  // blob (dsm_param.txt covers 0x200B..0x23FF), so the blob writes them.
  writeRegister(REG_AMP_EN, 0x80);

  uint8_t block[32];
  uint16_t i = 0;
  while (i < DSM_PARAM_COUNT) {
    uint16_t start = dsmParams[i].reg;
    uint16_t n = 0;
    while (i + n < DSM_PARAM_COUNT &&
           dsmParams[i + n].reg == static_cast<uint16_t>(start + n) &&
           n < sizeof(block)) {
      block[n] = dsmParams[i + n].val;
      ++n;
    }
    writeRegisterBlock(start, block, n);
    i += n;
  }
  writeRegister(REG_DSP_GLOBAL_EN, 0x01);
#endif
}

static void initMax98390() {
  writeRegister(REG_SOFTWARE_RESET, 0x01);
  delay(20);
  writeRegister(REG_AMP_EN, 0x80);
  writeRegister(REG_CLK_MON, 0x6F);
  writeRegister(REG_DAT_MON, 0x00);
  writeRegister(REG_PWR_GATE_CTL, 0x00);
  loadDsmParams();
  applyPcmPath();
  writeRegister(REG_DSM_VOL_CTRL, 0xA0); // 0 dB
  writeRegister(REG_SPK_GAIN, SPEAKER_GAIN);
  writeRegister(REG_AMP_EN, 0x81);
  writeRegister(REG_GLOBAL_EN, 0x01);
  delay(10);
}

void setup() {
  Wire.begin();
  Wire.setClock(100000);
  delay(100);
  initMax98390();
}

void loop() { delay(1000); }