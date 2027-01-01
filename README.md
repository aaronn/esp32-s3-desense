# esp32-s3-desense

**An ESP32-S3R8 loses up to 12 dB of Bluetooth LE receiver sensitivity while reading its in-package octal PSRAM at 80 MHz.**

In practice this looks like BLE links that work on the bench but fail across the room, and only while the device is busy. In our weak-signal connection test, 39–48 of 50 connection attempts failed while reading PSRAM at full speed, compared to 3–4 with PSRAM idle.

This repository reproduces and isolates the effect using two ESP32-S3R8 boards and two USB cables.

## Why it happens

The ESP32-S3R8 integrates an 8 MB octal DDR PSRAM die inside the same QFN package as the SoC. During reads, the PSRAM die drives eight data lines (`DQ0–DQ7`) and the `DQS` strobe; ESP-IDF leaves the PSRAM's output drive strength (`MR0[1:0]`) at its maximum setting (`0`). That switching noise couples directly into the 2.4 GHz radio inside the package via two components:

- **Clock/strobe harmonic at 2402 MHz:** Even when reading all zeros (no `DQ` transitions), the 80 MHz `DQS` strobe's 30th harmonic lands on 2400 MHz, costing 8.7–11.7 dB on BLE advertising channel 37 (2402 MHz).
- **Broadband data switching:** Across other channels such as 2426 MHz (advertising channel 38), all-zeros reads are quiet, while switching `DQ0–DQ7` degrades sensitivity by up to ~7 dB.

## Evidence

Each table shows desense in dB: how much stronger the transmitter had to be for 50% packet reception compared to an idle PSRAM. Run-to-run variation is roughly 1–2 dB, so treat differences under 3 dB as noise.

**Reads are loud; writes are not.** Using GDMA with both CPU cores idle isolates bus direction. On reads the PSRAM die drives the bus; on writes the SoC does.

| GDMA traffic at 2402 MHz | Board A | Board B |
| --- | ---: | ---: |
| PSRAM read (CPUs idle) | 10.3 dB | 9.3 dB |
| PSRAM write (CPUs idle) | 2.0 dB | 2.6 dB |

**Lowering PSRAM output drive strength cuts the noise.** Overriding `MR0[1:0]` before timing calibration scales down both broadband and `DQS`-only desense.

| MR0 drive strength at 2402 MHz (Board A) | Random data | All zeros (`DQS` only) |
| --- | ---: | ---: |
| Full (`0`, ESP-IDF default) | 12.0 dB | 9.2 dB |
| Half (`1`) | 7.2 dB | 3.4 dB |
| Quarter (`2`) | 3.7 dB | 0.9 dB |

**In-package traces alone are enough.** On a module with external QSPI flash, `DQ0–DQ3` exit the package to the flash chip while `DQ4–DQ7` stay entirely inside the SiP package. Measuring at 2426 MHz removes the 2400 MHz `DQS` harmonic and isolates data-line switching (four lines switching in phase).

| Lines switching in phase at 2426 MHz | Board A | Board B |
| --- | ---: | ---: |
| None (all zeros) | -2.7 dB | 1.1 dB |
| `DQ0–DQ3` (shared with external flash) | 3.7 dB | 5.9 dB |
| `DQ4–DQ7` (in-package only) | 6.8 dB | 6.7 dB |

**Scope caveat:** Both boards measured so far are the same PCB model. Because `DQ4–DQ7` coupling happens inside the ESP32-S3R8 package, we expect other S3R8 boards to behave similarly, but have not verified other layouts yet. If you run this on a different board, open an issue with your CSV files.

## What helps

- **Gate PSRAM reads around critical RX windows**, such as the milliseconds after an advertisement when `CONNECT_IND` arrives. Merely halving PSRAM bandwidth barely helps (8.2–10.7 dB loss remains at 2402 MHz).
- **Lower PSRAM MR0 drive strength**, as implemented in [drive.cc](firmware/main/drive.cc). Validate stability on your hardware: both of our boards passed 12 MB read/write verification at half and quarter strength, but failed to boot at eighth strength (`3`).
- **Run PSRAM at 40 MHz** if half the memory bandwidth is sufficient. In our weak-signal connection test, dropped connection attempts fell from 39–48/50 to 1–5/50.

## Reproduce it

Requirements: two ESP32-S3 boards with octal PSRAM (connected via the chip's native USB-Serial/JTAG port), [ESP-IDF 6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/), Python 3.10+, and `pyserial`. Flashing overwrites whatever is currently on both boards.

```sh
cd firmware
idf.py build
idf.py -p PORT_A flash
idf.py -p PORT_B flash
cd ..

pip install pyserial
python3 desense.py --receiver PORT_A --transmitter PORT_B --out out-a
```

A full run takes about 5 minutes and writes per-experiment CSVs and serial logs to `out-a/`. Swap `--receiver` and `--transmitter` to measure the other board, or pass `--only wires,strength` to run a subset.

**How it works:** Both boards run the same firmware. The transmitter sends BLE Direct Test Mode (DTM) packets (1,600 packets/s, no connections or retries) while the receiver counts CRC-valid packets under each PSRAM workload. For each channel (`2402`, `2426`, `2440`, `2480` MHz), `desense.py` binary-searches TX power from `+18` to `-24` dBm to locate the 50% packet-reception threshold. If the idle baseline already reaches `-24` dBm (the TX floor), move the boards further apart.

## Repository layout

| Path | Responsibility |
| --- | --- |
| [firmware/](firmware/) | ESP-IDF 6.1.1 bench firmware: BLE DTM (`radio.*`), PSRAM bus load (`traffic.*`), MR0 drive override (`drive.*`), USB console (`main.cc`) |
| [desense.py](desense.py) | Host runner: drives both boards, binary-searches 50% RX thresholds, prints tables, writes CSVs |
| [tests/test_desense.py](tests/test_desense.py) | Host-side unit tests (`python3 -m unittest discover -v tests`) |
| [results/](results/) | Raw bench measurements ([2027-01-01-first.csv](results/2027-01-01-first.csv)) and analysis notes |

## License

[MIT](LICENSE)
