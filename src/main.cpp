#include <Arduino.h>
#include <Wire.h>
#include "dsm_param.h"

// ---------------------------------------------------------------------------
// MAX98390 setup - Pico is the I2C master; CMedia keeps sending I2S.
// If a DSM tuning file is embedded (src/dsm_param.h), it is loaded at boot and
// the DSP path is enabled. Otherwise the DSP path stays off and no parameter
// blob is needed, but there is no excursion/thermal protection. Keep volume low.
// ---------------------------------------------------------------------------

static const uint8_t MAX98390_ADDR = 0x38;  // 7-bit (datasheet 0x70 is 8-bit)

// --- CM108B I2S format (from C-Media datasheet) ---
// MCLK = 256 x Fs, BCLK = 64 x Fs  => 64 BCLK per LRCLK frame (32 per channel).
// Audio is 16-bit standard I2S; CM108B is the clock master.
static const uint16_t SAMPLE_RATE_HZ   = 48000; // CM108B supports 48000 or 44100
static const uint8_t  BITS_PER_SAMPLE  = 16;
static const uint16_t BCLK_PER_FRAME   = 64;    // 64 BCLK / LRCLK frame
static bool i2sLeftJustified = false;           // false = standard I2S

// Speaker gain (0x203D): 0x00 = mute, 0x01 = 3 dB, 0x02 = 6 dB,
// 0x03 = 9 dB, 0x04 = 12 dB, 0x05 = 15 dB, 0x06 = 18 dB.
// Linux uses 0x05. Start lower until the setup is proven.
static const uint8_t  SPEAKER_GAIN      = 0x02; // 6 dB

// PCM_DAC_MAIN_SOURCE selects which PCM_RX channel feeds the mono amp.
// In I2S/left-justified mode only channels 0 and 1 exist, so 0x02 was wrong.
static uint8_t pcmMainSource = 0x00;             // 0 = left, 1 = right
// ---------------------------------------------------------------------------

static bool toneEnabled = false;
static bool dsmLoaded = false;   // tuning registers written successfully
static bool dspEnabled = false;  // DSP_GLOBAL_EN is currently set

// MAX98390 registers (16-bit addresses)
static const uint16_t REG_SOFTWARE_RESET   = 0x2000;
static const uint16_t REG_INT_STATE1       = 0x2005;
static const uint16_t REG_INT_STATE2       = 0x2006;
static const uint16_t REG_INT_STATE3       = 0x2007; // clock/frame errors show here
static const uint16_t REG_CLK_MON          = 0x2012;
static const uint16_t REG_DAT_MON          = 0x2014;
static const uint16_t REG_PCM_RX_EN_A      = 0x201B;
static const uint16_t REG_PCM_RX_EN_B      = 0x201C;
static const uint16_t REG_PCM_CH_SRC_1     = 0x2021;
static const uint16_t REG_PCM_MODE_CFG     = 0x2024;
static const uint16_t REG_PCM_MASTER_MODE  = 0x2025;
static const uint16_t REG_PCM_CLK_SETUP    = 0x2026;
static const uint16_t REG_PCM_SR_SETUP     = 0x2027;
static const uint16_t REG_PWR_GATE_CTL     = 0x2050;
static const uint16_t REG_PWR_GATE_STATUS  = 0x2051;
static const uint16_t REG_ENV_TRACK_HEADROOM = 0x2076;
static const uint16_t REG_BOOST_BYPASS1    = 0x207C;
static const uint16_t REG_FET_SCALING3     = 0x2081;
static const uint16_t REG_BROWNOUT_STATUS  = 0x2054;
static const uint16_t REG_AMP_EN           = 0x203A;
static const uint16_t REG_TONE_GEN_DC_CFG  = 0x203B; // 0x06 = fs/64 = 750 Hz @ 48k
static const uint16_t REG_SPK_SRC_SEL      = 0x203C; // 0x02 = tone generator
static const uint16_t REG_SPK_GAIN         = 0x203D; // 0x00 = mute
static const uint16_t REG_DSM_VOL_CTRL     = 0x23BA;
static const uint16_t REG_DSP_GLOBAL_EN    = 0x23E1; // leave 0 (no DSM blob)
static const uint16_t REG_GLOBAL_EN        = 0x23FF;
static const uint16_t REG_REV_ID           = 0x24FF;

// This project uses the Arduino-mbed RP2040 core: Wire defaults are
// GP4 = SDA (physical pin 6), GP5 = SCL (physical pin 7).

uint8_t sampleRateCode(uint16_t rate) {
  switch (rate) {
    case 8000:  return 0x0;
    case 11025: return 0x1;
    case 12000: return 0x2;
    case 16000: return 0x3;
    case 22050: return 0x4;
    case 24000: return 0x5;
    case 32000: return 0x6;
    case 44100: return 0x7;
    case 48000: return 0x8;
    default:    return 0x8; // assume 48 kHz
  }
}

// Linux driver table: 32,48,64,96,128,192,256,320,384,512 -> code = index + 2
uint8_t bclkSelCode(uint16_t ratio) {
  static const uint16_t table[] = {32, 48, 64, 96, 128, 192, 256, 320, 384, 512};
  for (uint8_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
    if (table[i] == ratio) return i + 2;
  }
  return 4; // default to 64 BCLK/LRCLK
}

uint8_t pcmModeCfg() {
  uint8_t chansz;
  switch (BITS_PER_SAMPLE) {
    case 16: chansz = 0x1; break; // bits 7:6 = 01
    case 24: chansz = 0x2; break; // bits 7:6 = 10
    case 32: chansz = 0x3; break; // bits 7:6 = 11
    default: chansz = 0x1; break;
  }
  // Format in bits 5:3: I2S = 000 (0x00), left-justified = 001 (0x08).
  uint8_t format = i2sLeftJustified ? 0x08 : 0x00;
  return static_cast<uint8_t>((chansz << 6) | format);
}

void writeRegister(uint16_t reg, uint8_t value) {
  Wire.beginTransmission(MAX98390_ADDR);
  Wire.write(static_cast<uint8_t>(reg >> 8));
  Wire.write(static_cast<uint8_t>(reg & 0xFF));
  Wire.write(value);
  uint8_t rc = Wire.endTransmission();
  if (rc != 0) {
    Serial.print(F("Write error at 0x"));
    Serial.print(reg, HEX);
    Serial.print(F(" rc="));
    Serial.println(rc);
  }
}

// The MAX98390 auto-increments the 16-bit register address inside a single
// I2C transaction, which is what Linux regmap_bulk_write() relies on. Keep
// each transfer short so the mbed Wire buffer never fills up.
void writeRegisterBlock(uint16_t startReg, const uint8_t *data, uint16_t len) {
  const uint16_t CHUNK = 32;
  uint16_t offset = 0;
  while (offset < len) {
    uint16_t count = len - offset;
    if (count > CHUNK) count = CHUNK;

    Wire.beginTransmission(MAX98390_ADDR);
    Wire.write(static_cast<uint8_t>((startReg + offset) >> 8));
    Wire.write(static_cast<uint8_t>((startReg + offset) & 0xFF));
    for (uint16_t i = 0; i < count; ++i) {
      Wire.write(data[offset + i]);
    }
    uint8_t rc = Wire.endTransmission();
    if (rc != 0) {
      Serial.print(F("Block write error at 0x"));
      Serial.print(startReg + offset, HEX);
      Serial.print(F(" rc="));
      Serial.println(rc);
      return;
    }
    offset += count;
  }
}

uint8_t readRegister(uint16_t reg) {
  Wire.beginTransmission(MAX98390_ADDR);
  Wire.write(static_cast<uint8_t>(reg >> 8));
  Wire.write(static_cast<uint8_t>(reg & 0xFF));
  uint8_t rc = Wire.endTransmission(false); // repeated start
  if (rc != 0) {
    Serial.print(F("Read address error at 0x"));
    Serial.print(reg, HEX);
    Serial.print(F(" rc="));
    Serial.println(rc);
    return 0xFF;
  }
  if (Wire.requestFrom(MAX98390_ADDR, static_cast<uint8_t>(1)) != 1) {
    Serial.print(F("Read data error at 0x"));
    Serial.println(reg, HEX);
    return 0xFF;
  }
  return Wire.read();
}

// Apply the PCM source/format settings. Used at startup, when returning from
// the tone test, and by the serial 'j'/'l'/'r' keys below.
void applyPcmPath() {
  writeRegister(REG_TONE_GEN_DC_CFG, 0x00);
  writeRegister(REG_SPK_SRC_SEL, 0x00);
  writeRegister(REG_PCM_MODE_CFG, pcmModeCfg());
  writeRegister(REG_PCM_MASTER_MODE, 0x1C); // slave, 12.288 MHz MCLK source
  writeRegister(REG_PCM_CLK_SETUP, 0x40 | bclkSelCode(BCLK_PER_FRAME));
  writeRegister(REG_PCM_SR_SETUP, sampleRateCode(SAMPLE_RATE_HZ));
  writeRegister(REG_PCM_RX_EN_A, 0x03);     // channels 0 and 1 (L/R)
  writeRegister(REG_PCM_RX_EN_B, 0x00);
  writeRegister(REG_PCM_CH_SRC_1, pcmMainSource);
}

// Load the tuning blob: hold the amp, stream the parameter bytes, then turn
// the DSM path on. This mirrors max98390_dsm_init() in the Linux driver.
bool loadDsmParams() {
#if DSM_PARAM_PRESENT
  Serial.print(F("Loading DSM tuning: "));
  Serial.print(DSM_PARAM_COUNT);
  Serial.println(F(" registers..."));

  // Below the usual 0x2101 DSM start, so the tuning file does not set these.
  // Values match max98390_init_regs() in the Linux driver.
  writeRegister(REG_ENV_TRACK_HEADROOM, 0x0E);
  writeRegister(REG_BOOST_BYPASS1, 0x46);
  writeRegister(REG_FET_SCALING3, 0x03);

  writeRegister(REG_AMP_EN, 0x80);

  // dsm_param.bin stores one byte per consecutive register, but the generated
  // table is a list of pairs. Batch runs of consecutive registers.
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
  delay(20);
  dsmLoaded = true;
  dspEnabled = true;
  Serial.println(F("DSM tuning loaded, DSP path ON."));
  return true;
#else
  Serial.println(F("No DSM tuning embedded; DSP path stays OFF."));
  dsmLoaded = false;
  dspEnabled = false;
  return false;
#endif
}

// A/B test the tuning without reflashing. Press 'd' to toggle the DSP path.
void setDspPath(bool enabled) {
#if DSM_PARAM_PRESENT
  if (enabled && !dsmLoaded) {
    writeRegister(REG_GLOBAL_EN, 0x00);
    delay(10);
    if (!loadDsmParams()) return;
  }
  writeRegister(REG_GLOBAL_EN, 0x00);
  delay(10);
  writeRegister(REG_DSP_GLOBAL_EN, enabled ? 0x01 : 0x00);
  writeRegister(REG_AMP_EN, 0x81);
  writeRegister(REG_GLOBAL_EN, 0x01);
  delay(10);
  dspEnabled = enabled;
  Serial.print(F("DSP path "));
  Serial.println(enabled ? F("ON (tuned)") : F("OFF (untuned)"));
#else
  (void)enabled;
  Serial.println(F("No tuning file: DSP path is unavailable."));
#endif
}

// Change PCM settings safely: SPK_EN/routing are static, so drop EN first.
void reapplyPcmNow() {
  writeRegister(REG_GLOBAL_EN, 0x00);
  delay(10);
  applyPcmPath();
  writeRegister(REG_AMP_EN, 0x81);
  writeRegister(REG_GLOBAL_EN, 0x01);
  delay(10);
  toneEnabled = false;
}

void initMax98390() {
  Serial.println(F("Initializing MAX98390 (DSP off / amp path only)..."));

  writeRegister(REG_SOFTWARE_RESET, 0x01);
  delay(20);

  // Hold amp off while configuring (matches Maxim's driver sequence).
  writeRegister(REG_AMP_EN, 0x80);

  // Keep clock/data monitors from muting on a format mismatch.
  writeRegister(REG_CLK_MON, 0x6F);
  writeRegister(REG_DAT_MON, 0x00);
  writeRegister(REG_PWR_GATE_CTL, 0x00);

  // PCM interface: I2S slave, stereo input, selected word length / rate / BCLK.
  applyPcmPath();

  // Load the embedded tuning file (or leave the DSP path off when there is
  // none). loadingDsm sets DSP_GLOBAL_EN = 1 on success.
  loadDsmParams();

  // Start quiet. 0xA0 = 0 dB, 0x80 = -16 dB.
  writeRegister(REG_DSM_VOL_CTRL, 0x80);

  // Critical: 0x203D defaults to mute. The Linux driver writes 0x05 here.
  // Start at 0x02 (6 dB) until the path is proven.
  writeRegister(REG_SPK_GAIN, SPEAKER_GAIN);

  // Enable amp first, then global power, like the Linux driver does on playback.
  writeRegister(REG_AMP_EN, 0x81);
  writeRegister(REG_GLOBAL_EN, 0x01);
  delay(10);
}

// Built-in tone generator test. This bypasses the CM108B I2S data and drives
// the speaker directly from the MAX98390. 't' toggles it from Serial Monitor.
void setTone(bool enabled) {
  Serial.print(F("Switching tone generator "));
  Serial.println(enabled ? F("ON") : F("OFF"));

  // SPK_EN and routing are static settings: change them only while EN = 0.
  writeRegister(REG_GLOBAL_EN, 0x00);
  delay(10);

  if (enabled) {
    // 0x06 = fs/64 = 750 Hz at 48 kHz. Datasheet requires all PCM RX
    // channel enables to be zero when SPK_SOURCE = 10b.
    writeRegister(REG_TONE_GEN_DC_CFG, 0x06);
    writeRegister(REG_SPK_SRC_SEL, 0x02);
    writeRegister(REG_PCM_RX_EN_A, 0x00);
    writeRegister(REG_PCM_RX_EN_B, 0x00);
  } else {
    applyPcmPath();
  }

  writeRegister(REG_AMP_EN, 0x81);
  writeRegister(REG_GLOBAL_EN, 0x01);
  delay(10);

  toneEnabled = enabled;
  Serial.println(enabled
    ? F("Tone ON: 750 Hz at 48 kHz (PCM input disabled).")
    : F("Tone OFF: PCM input restored."));
}

void printStatus() {
#if DSM_PARAM_PRESENT
  Serial.print(F("DSM tuning    = "));
  Serial.print(DSM_PARAM_COUNT);
  Serial.print(F(" regs from 0x"));
  Serial.print(DSM_PARAM_START, HEX);
  Serial.println(dsmLoaded ? F(" (loaded)") : F(" (NOT loaded)"));
#else
  Serial.println(F("DSM tuning    = not embedded"));
#endif
  Serial.print(F("DSP path      = ")); Serial.println(dspEnabled ? F("ON") : F("OFF"));
  Serial.print(F("REV_ID        = 0x")); Serial.println(readRegister(REG_REV_ID), HEX);
  Serial.print(F("GLOBAL_EN     = 0x")); Serial.println(readRegister(REG_GLOBAL_EN), HEX);
  Serial.print(F("AMP_EN        = 0x")); Serial.println(readRegister(REG_AMP_EN), HEX);
  Serial.print(F("DSP_GLOBAL_EN = 0x")); Serial.println(readRegister(REG_DSP_GLOBAL_EN), HEX);
  Serial.print(F("PCM format    = ")); Serial.println(i2sLeftJustified ? F("left-justified") : F("I2S"));
  Serial.print(F("PCM source    = ch")); Serial.println(pcmMainSource);
  Serial.print(F("PCM_MODE_CFG  = 0x")); Serial.println(readRegister(REG_PCM_MODE_CFG), HEX);
  Serial.print(F("PCM_CLK_SETUP = 0x")); Serial.println(readRegister(REG_PCM_CLK_SETUP), HEX);
  Serial.print(F("PCM_SR_SETUP  = 0x")); Serial.println(readRegister(REG_PCM_SR_SETUP), HEX);
  Serial.print(F("PCM_RX_EN_A   = 0x")); Serial.println(readRegister(REG_PCM_RX_EN_A), HEX);
  Serial.print(F("PCM_CH_SRC_1  = 0x")); Serial.println(readRegister(REG_PCM_CH_SRC_1), HEX);
  Serial.print(F("TONE_GEN      = 0x")); Serial.println(readRegister(REG_TONE_GEN_DC_CFG), HEX);
  Serial.print(F("SPK_SOURCE    = 0x")); Serial.println(readRegister(REG_SPK_SRC_SEL), HEX);
  Serial.print(F("SPK_GAIN      = 0x")); Serial.println(readRegister(REG_SPK_GAIN), HEX);
  Serial.print(F("INT_STATE1    = 0x")); Serial.println(readRegister(REG_INT_STATE1), HEX);
  Serial.print(F("INT_STATE2    = 0x")); Serial.println(readRegister(REG_INT_STATE2), HEX);
  Serial.print(F("INT_STATE3    = 0x")); Serial.println(readRegister(REG_INT_STATE3), HEX);
  Serial.print(F("PWR_GATE_STAT = 0x")); Serial.println(readRegister(REG_PWR_GATE_STATUS), HEX);
  Serial.print(F("BROWNOUT_STAT = 0x")); Serial.println(readRegister(REG_BROWNOUT_STATUS), HEX);
}

void setup() {
  Serial.begin(115200);

  // Give the USB serial monitor up to 3 seconds to connect before printing.
  unsigned long serialStart = millis();
  while (!Serial && (millis() - serialStart) < 3000) {
    delay(10);
  }

  Serial.print(F("I2C pins: SDA = GP"));
  Serial.print(PIN_WIRE_SDA);
  Serial.print(F(", SCL = GP"));
  Serial.println(PIN_WIRE_SCL);

  Wire.begin();
  Wire.setClock(100000);
  delay(100);

  initMax98390();
  printStatus();

  Serial.println(F("Done. CMedia should now be feeding I2S into the amp."));
  Serial.println(F("Keys: t = tone test, d = tuning on/off, j = I2S/LJ,"));
  Serial.println(F("      l = left ch, r = right ch."));
  Serial.println(F("If PCM is silent but tone works, try 'j' and then 'r'."));
  Serial.println(F("If tuning made it worse, press 'd' to compare untuned."));
}

void loop() {
  static unsigned long lastPrint = 0;

  if (Serial.available() > 0) {
    char c = static_cast<char>(Serial.read());
    if (c == 't' || c == 'T') {
      setTone(!toneEnabled);
      printStatus();
    } else if (c == 'd' || c == 'D') {
      setDspPath(!dspEnabled);
      printStatus();
    } else if (c == 'j' || c == 'J') {
      i2sLeftJustified = !i2sLeftJustified;
      reapplyPcmNow();
      Serial.print(F("PCM format switched to "));
      Serial.println(i2sLeftJustified ? F("left-justified") : F("standard I2S"));
      printStatus();
    } else if (c == 'l' || c == 'L') {
      pcmMainSource = 0;
      reapplyPcmNow();
      Serial.println(F("PCM source = left channel (ch0)"));
      printStatus();
    } else if (c == 'r' || c == 'R') {
      pcmMainSource = 1;
      reapplyPcmNow();
      Serial.println(F("PCM source = right channel (ch1)"));
      printStatus();
    }
  }

  if (millis() - lastPrint >= 5000) {
    lastPrint = millis();
    printStatus();
    Serial.println();
  }

  delay(100);
}
