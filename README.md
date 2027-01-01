# esp32-s3-desense

Reading the ESP32-S3R8's in-package octal (OPI) PSRAM at 80 MHz causes 2.4 GHz RF interference that degrades Bluetooth LE receiver sensitivity. The S3R8 chip (used on N8R8 and N16R8 modules) places 8 MB of PSRAM in the same package as the SoC and radio, and ESP-IDF leaves the PSRAM's output drive strength at its maximum setting. When firmware reads PSRAM heavily (for example during LVGL or RGB/SPI display redraws and framebuffer transfers), switching noise from the PSRAM couples directly into the receiver.

On our two boards, full-speed 80 MHz PSRAM reads caused 10 to 13 dB of BLE receiver desense at 2402 MHz (BLE advertising channel 37), roughly 10 to 20 times the required signal power, and 2 to 7 dB on the other three channels tested. In a separate weak-signal connection test ([results](results/#connection-test)), 39 to 48 of 50 BLE connection attempts failed during full-speed data reads, compared to 4 at half speed and 5 or 6 with PSRAM idle.

We ran into this while debugging a device that missed Bluetooth connection requests when the signal was weak and the firmware was under load (the few existing connections we tested held). Troubleshooting for ESP32-S3 Bluetooth or Wi-Fi packet loss usually focuses on firmware, antennas, or power supplies, while 80 MHz OPI PSRAM (`CONFIG_SPIRAM_SPEED_80M`, the speed used by Arduino builds and many display projects) is rarely suspected. This repository reproduces and isolates the problem using two boards and two USB cables.

## Method

Both boards run the same ESP-IDF firmware over the air. One board transmits BLE Direct Test Mode (DTM) packets (unacknowledged 37-byte packets with no connections or retries) while the other counts intact packets under controlled PSRAM workloads. For each case, `desense.py` binary-searches TX power from +18 to -24 dBm on four channels (`2402`, `2426`, `2440`, and `2480` MHz, covering BLE advertising channels 37, 38, and 39 plus mid-band) to find the 50% packet-reception threshold.

Desense is the increase in required TX power relative to interleaved idle-PSRAM baselines in the same run. Differences under 3 dB are within measurement noise, and the script warns if idle rows drift by more than 3 dB due to external 2.4 GHz interference. All tables below use 80 MHz PSRAM.

## Evidence

**Reads cause the desense; writes mostly do not.** Using GDMA with both CPU cores idle isolates bus direction: the PSRAM die drives the bus during reads, while the SoC drives it during writes.

| At 2402 MHz | Board A | Board B |
| --- | ---: | ---: |
| PSRAM read | 10.6 dB | 9.3 dB |
| PSRAM write | 1.7 dB | 2.6 dB |

**Lowering PSRAM output drive strength reduces the noise.** ESP-IDF hardcodes mode register `MR0[1:0] = 0` (full strength) during boot.

| `MR0` drive strength, 2402 MHz | Board A | Board B |
| --- | ---: | ---: |
| Full (`0`) | 13.0 dB | 11.0 dB |
| Half (`1`) | 8.6 dB | 8.0 dB |
| Quarter (`2`) | 4.7 dB | 5.1 dB |

**Unconnected in-package lines are enough to couple noise.** On boards with external QSPI flash, `DQ0-DQ3` route across the PCB to flash while `DQ4-DQ7` have package pins with nothing connected outside the chip. Testing at 2426 MHz (where all-zeros reads are quiet) isolates data-line switching, using buffer contents to choose which lines toggle.

| Lines switching in phase, 2426 MHz | Board A | Board B |
| --- | ---: | ---: |
| None (all zeros) | 0.2 dB | 0.8 dB |
| `DQ0-DQ3` | 2.2 dB | 4.9 dB |
| `DQ4-DQ7` | 7.2 dB | 4.7 dB |

At 2402 MHz (BLE advertising channel 37), reading all zeros still causes strong desense. The most likely source is the 80 MHz `DQS` strobe, whose 30th harmonic lands at 2400 MHz, though `DQS` cannot be disabled independently to test directly.

## What helps

### Pause PSRAM reads during sensitive RX windows

Reducing traffic helps only partly: half-speed reads at 80 MHz still left 8 to 10 dB of desense at 2402 MHz (and 4 to 8 dB remained even at ~80 klines/s). Creating short quiet windows works better because an idle bus restores full receiver sensitivity.

In practice, pause or defer PSRAM-heavy work (such as LVGL display flushes or PSRAM DMA reads) while BLE is advertising and waiting for a connection request. For small, frequently read buffers, allocate explicitly in internal SRAM (`heap_caps_malloc(size, MALLOC_CAP_INTERNAL)`) so `CONFIG_SPIRAM_USE_MALLOC` does not place them in PSRAM.

### Lower PSRAM `MR0` drive strength

ESP-IDF does not expose a Kconfig option for octal PSRAM drive strength, so `esp_psram_impl_octal.c` always writes `MR0[1:0] = 0` (full strength). Linking a wrapper around `esp_rom_opiflash_exec_cmd` lets you lower `MR0[1:0]` before ESP-IDF runs `mspi_timing_psram_tuning()`, keeping 80 MHz bandwidth while cutting 2402 MHz desense from 11–13 dB down to roughly 5 dB at quarter strength.

```cmake
# main/CMakeLists.txt
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_rom_opiflash_exec_cmd")
```

```cpp
#include <esp_attr.h>
#include <rom/opi_flash.h>
#include <cstdint>

extern "C" void __real_esp_rom_opiflash_exec_cmd(
    int, esp_rom_spiflash_read_mode_t, uint32_t, int, uint32_t, int, int,
    const uint8_t*, int, uint8_t*, int, uint32_t, bool);

// Override PSRAM MR0[1:0] before timing calibration:
// 0 = full (default), 1 = half, 2 = quarter, 3 = eighth.
extern "C" IRAM_ATTR void __wrap_esp_rom_opiflash_exec_cmd(
    int spi, esp_rom_spiflash_read_mode_t mode, uint32_t cmd, int cmd_bits,
    uint32_t addr, int addr_bits, int dummy_bits, const uint8_t* out, int out_bits,
    uint8_t* in, int in_bits, uint32_t select, bool erase) {
    uint8_t patched[2];
    if (cmd == 0xC0C0 && addr == 0 && out_bits == 16 && out != nullptr) {
        patched[0] = (out[0] & ~0x03U) | 2;  // quarter strength
        patched[1] = out[1];
        out = patched;
    }
    __real_esp_rom_opiflash_exec_cmd(spi, mode, cmd, cmd_bits, addr, addr_bits,
                                     dummy_bits, out, out_bits, in, in_bits, select, erase);
}
```

This snippet applies on every boot. If your board cannot run at the chosen drive strength, it will keep failing to start until you reflash it. See [drive.cc](firmware/main/drive.cc) for the full version with one-shot RTC recovery and a 12 MB read-back verifier. Validate on your own hardware across temperature and voltage: both of our boards passed 12 MB checks with zero errors at half (`1`) and quarter (`2`) strength, while eighth (`3`) failed to boot on board A.

### Run PSRAM at 40 MHz

If half the PSRAM bandwidth is enough for your display or memory workload, switch back to ESP-IDF's `menuconfig` default:

```ini
# sdkconfig.defaults
CONFIG_SPIRAM_SPEED_40M=y
```

In our weak-signal connection test, failed attempts dropped from 39–48 to 1–5 of 50 at 40 MHz. We have not yet run the dB sweep at 40 MHz, and half-speed reads at 80 MHz gave a similar drop (4 of 50) at that fixed signal level.

## What we have not verified

- **Other board layouts.** Both tested boards are the same hardware model. Because the coupling occurs inside the S3R8 package, other ESP32-S3R8 / N8R8 / N16R8 boards should behave similarly, though we have not measured them. If you test another board, open an issue with your CSVs.
- **Wi-Fi.** In a single unrepeated test on Wi-Fi channel 1 with a weak signal, reception collapsed at 36 Mbit/s and above during PSRAM reads, with little or no loss seen on stronger channels.

## Run the test

Requirements: two ESP32-S3 boards with octal PSRAM connected over native USB-Serial/JTAG, [ESP-IDF 6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/), and Python 3.10+. Flashing overwrites whatever is on both boards.

```sh
cd firmware
idf.py build
idf.py -p PORT_A flash
idf.py -p PORT_B flash
cd ..
pip install pyserial
python3 desense.py --receiver PORT_A --transmitter PORT_B --out out-a
```

A full run takes about 3 minutes. Swap `--receiver` and `--transmitter` to measure the other board, or pass `--only wires,strength` for a subset. If the idle baseline already reaches -24 dBm (the lowest TX power), move the boards further apart.

Full CSV datasets, earlier runs, and open questions are in [results](results/).

## License

[MIT](LICENSE)
