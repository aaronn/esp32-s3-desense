# Results

Raw bench data behind [the main README](../README.md), showing how full-speed 80 MHz octal PSRAM reads degrade BLE receiver sensitivity by 10 to 13 dB at 2402 MHz (and 2 to 7 dB on the other channels tested) on the ESP32-S3R8.

Measured on two identical boards with an ESP32-S3R8 and external flash, PSRAM at 80 MHz, ESP-IDF 6.1.1, January 1, 2027. Every row is a single measurement.

| Files | What they are |
| --- | --- |
| `board-a/`, `board-b/` | The run the main README quotes: all five experiments with the released program, each board once as the receiver |
| `earlier/second-run.csv` | The same experiments a little earlier. Board B ran only `wires` and `direction` |
| `earlier/first-run.csv` | The first run, with a workbench version of the program and some extra rows |

`threshold_dbm` (`needs_*` in the first run) is the TX power at which half the packets arrive. `desense_db` (`worse_*`) is the difference to the mean of the idle rows. `<-24` (`-24.0` in the first run) is below the lowest TX power, so desense counted from there is a lower bound. `klines_per_s` is the PSRAM traffic in thousand 64-byte lines per second.

The first two runs stepped through the TX powers one by one, except for `single` in the second. The released program uses a binary search.

## All three runs compared

Lowest to highest value, in dB:

| | Board A | Board B |
| --- | ---: | ---: |
| Random reads, 2402 MHz | 11.0 to 13.1 | 10.2 to 11.4 |
| GDMA read, 2402 MHz | 10.3 to 10.9 | 9.1 to 9.3 |
| GDMA write, 2402 MHz | 1.7 to 2.2 | 2.6 to 2.7 |
| `DQ0-DQ3` in phase, 2426 MHz | 2.2 to 3.7 | 4.9 to 6.0 |
| `DQ4-DQ7` in phase, 2426 MHz | 6.8 to 7.9 | 4.7 to 7.8 |

## Connection test

A separate test, with the workbench version: board A advertises with its PSRAM busy, and board B tries to connect at -6 dBm. Lost attempts out of 50:

| PSRAM traffic | 80 MHz | 40 MHz |
| --- | ---: | ---: |
| Idle | 5, 6 | 3, 3, 6 |
| Full speed, random or in-order data reads, or reads with write-back | 39, 44, 44, 46, 47, 48 | 1, 2, 5 |
| Full speed, all zeros | 9 | 6 |
| Half speed, random reads | 4 | |

Full speed at 40 MHz moves about as much data as half speed at 80 MHz. So we can't say whether the lower clock helps by itself.

## What we can't explain yet

- **All zeros on board B.** If the strobe alone made the noise at 2402 MHz, it should fall with the PSRAM's drive strength. On board A it does: 10.2, 4.6 and 1.5 dB at full, half and quarter strength. On board B it falls less: 12.9, 10.2 and 7.4 dB.
- **2480 MHz on board B.** In the first two runs, some rows lost 27 to 32 dB, and about 6 dB at other times. In the third run it didn't happen, and it never happened on board A with the same data. The row `every wire flips at every half clock` in the first run is different: that pattern puts a harmonic exactly on 2480 MHz (31 x 80), and it's loud on both boards.

## Wi-Fi

One run with the workbench version, board A listening: 300 frames per rate, never repeated. Percent received on channel 1 with a weak signal (-76 dBm):

| Mbit/s | 1 | 12 | 24 | 36 | 48 | 54 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| PSRAM idle, before | 94 | 90 | 87 | 90 | 76 | 58 |
| Random reads | 97 | 90 | 84 | 8 | 0 | 0 |
| PSRAM idle, after | 95 | 92 | 90 | 87 | 58 | 48 |

With a strong signal, and on channels 6 and 11, there was little or no loss. The weak signal on those channels was stronger than on channel 1, so this doesn't clear them.

## Related work

We found no earlier report of this on the ESP32-S3. For memory buses in general it's well known:

- [Desense prediction and mitigation from DDR noise source](https://mst.elsevierpure.com/en/publications/desense-prediction-and-mitigation-from-ddr-noise-source/), IEEE EMC 2018
- [Intel's Linux driver](https://docs.kernel.org/driver-api/thermal/intel_dptf.html) that moves the memory clock away from Wi-Fi
- [US9054908B2](https://patents.google.com/patent/US9054908B2/en), quiet gaps between memory bursts
- [esp32-camera #869](https://github.com/espressif/esp32-camera/issues/869), a camera clock that disturbs Wi-Fi on the ESP32-S3
