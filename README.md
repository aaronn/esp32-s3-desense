# esp32-s3-desense

Reading the ESP32-S3R8's in-package octal (OPI) PSRAM at 80 MHz causes 2.4 GHz RF interference that degrades Bluetooth LE receiver sensitivity. The S3R8 chip (used on N8R8 and N16R8 modules) places 8 MB of PSRAM in the same package as the SoC and radio, and ESP-IDF leaves the PSRAM's output drive strength at its maximum setting. When firmware drives continuous PSRAM reads at full speed (for example during display redraws or framebuffer transfers), switching noise from the PSRAM couples directly into the receiver.

On our two boards, full-speed 80 MHz PSRAM reads caused 10 to 13 dB of BLE receiver desense, which corresponds to roughly 10 to 20 times the required signal power. In a separate weak-signal connection test ([results](results/#connection-test)), 39 to 48 of 50 BLE connection attempts failed while reading PSRAM, compared to 5 or 6 with PSRAM idle.

We ran into this while debugging poor Bluetooth range and dropped connections that worked on the bench but failed across the room under load. Troubleshooting for ESP32-S3 Bluetooth or Wi-Fi packet loss usually focuses on firmware, antennas, or power supplies, while 80 MHz OPI PSRAM (`CONFIG_SPIRAM_SPEED_80M`, the speed used by Arduino builds and many display projects) is rarely suspected. This repository reproduces and isolates the problem using two boards and two USB cables.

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

- **Pause PSRAM reads during sensitive RX windows**, such as the milliseconds after an advertisement when BLE connection requests arrive. Merely throttling traffic helps little: half-speed reads at 80 MHz still left 8 to 10 dB of desense at 2402 MHz.
- **Lower PSRAM `MR0` drive strength**, as implemented in [drive.cc](firmware/main/drive.cc). Validate stability on your hardware: both boards passed 12 MB read-back checks with zero errors at half and quarter strength, while eighth strength failed to boot on board A.
- **Run PSRAM at 40 MHz** (`CONFIG_SPIRAM_SPEED_40M`, ESP-IDF's `menuconfig` default) if half the memory bandwidth is enough. In our connection test, failed attempts dropped to 1 to 5 of 50, though we have not run the dB sweep at 40 MHz, and half-speed reads at 80 MHz gave a similar drop (4 of 50) at that fixed signal level.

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
