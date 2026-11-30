## Human preface (AI slop below)

This is a program for a Pi Pico that writes the necessary registers to the MAX98390 to make it work with the CMedia USB audio chip's i2s format, as well as write the data generated my the speaker tuning GUI. My testing setup required removing the series resistors on the i2c lines and soldering jumpers to the pads going to the level shifter so that the Pi Pico could take over the duties.

The GUI exports a file called `mySpeakerTune_48kHz_reg_uC.txt`, this file goes in the root of the project. Once you hit build, a python script runs and creates a file called `dsm_param.h` with the register data. This all gets written to the DSP chip over i2c. I recommend deleting the `dsm_param.h` to make sure it generates properly. If the file generated is only about 15 lines long, the config file wasn't picked up.

This process will need to be ported over to the STM32 that i'm being told is part of the fingerprint sensor. This chip has access to the i2c bus, so it will be responsible for setting up the DSP chip. Whomever is doing this work should be able to gather which registers get written based on this code.

If everything worked properly, you should hear sound output from the host computer when the audio device "Keyboard Audio" is selected. There should be no sound output before the DSP chip is configured over i2c. MAKE SURE VOLUME IS TURNED UP ON HOST COMPUTER.



# MAX98390 + Raspberry Pi Pico (CM108B I²S)

Firmware that uses a Raspberry Pi Pico as the sole I²C master to configure a
MAX98390 amplifier, which plays a CM108B I²S audio stream. Tuning is done in
DSM Sound Studio on the EV kit, then exported and imported into this firmware.

## Hardware

- Raspberry Pi Pico, I²C master:
  - SDA = GP4 (physical pin 6)
  - SCL = GP5 (physical pin 7)
  - GND = pin 8
- MAX98390 at I²C address `0x38` (7-bit).
- Audio source: CM108B, 48 kHz, 16-bit, standard I²S, 64 BCLK/LRCLK, MAX98390 in slave mode.

## Build

PlatformIO environment (`platformio.ini`):

```
platform = raspberrypi
board = pico
framework = arduino
framework-arduino-mbed @ 4.5.0
extra_scripts = pre:tools/gen_dsm_param.py
```

```
pio run
```

The pre-build hook `tools/gen_dsm_param.py` converts a tuning file into
`src/dsm_param.h`. If no tuning file is present the DSP path stays disabled.

## Tuning workflow

1. In DSM Sound Studio, load the kit's stock 48 kHz hardware config
   (48 kHz, 10 V boost). Do **not** modify the hardware config for tuning — word
   length does not affect DSM coefficients.
2. Tune the speaker, then export/save the result.
3. The exported file is named `mySpeakerTune_48kHz_reg_uC.txt`; leave it as-is.
   The build hook auto-discovers any renamed export, so no rename is needed.
   The build refuses to guess if more than one tuning file is present.
4. Rebuild with `pio run`; `src/dsm_param.h` regenerates automatically.

The generator drops firmware-managed registers (PCM format, gain, volume, enable
ordering, etc.) so a full device dump cannot override the proven I²S setup.

## Register load order (firmware)

1. Software reset (`0x2000 = 0x01`)
2. Hold amp off (`0x203A = 0x80`)
3. Clock/data monitors (`0x2012 = 0x6F`, `0x2014 = 0x00`, `0x2050 = 0x00`)
4. Stream the tuning blob, then `0x23E1 = 0x01` (DSP global enable)
5. Apply PCM path (16-bit standard I²S, 48 kHz, 64 BCLK, slave, left channel)
6. Volume `0x23BA = 0xA0` (0 dB), speaker gain `0x203D`
7. Enable amp + global power (`0x203A = 0x81`, `0x23FF = 0x01`)

## Important notes

- `0x2012 = 0x6F` (clock monitor) is kept by firmware only; do not put it in a
  GUI-loaded config — it self-disables the amp before PCM clocks run.
- Protection bits (`0x23E0`) require calibrated RDC/ambient-temperature values.
  Only use an export that includes them (e.g. `mySpeakerTune_48kHz_reg_uC.txt`),
  otherwise protection mutes the amp.
- Speaker gain is firmware-managed; change `SPEAKER_GAIN` in
  `src/max98390_config.h` (0x02 = 6 dB, 0x05 = 15 dB).

## Files

- `src/main.cpp` — minimal register-write procedure.
- `src/max98390_config.h` — register addresses and board constants.
- `src/dsm_param.h` — generated tuning blob (build artifact).
- `tools/gen_dsm_param.py` — tuning converter (pre-build hook).
- `mySpeakerTune_48kHz_reg_uC.txt` — calibrated tuning export (the active input).