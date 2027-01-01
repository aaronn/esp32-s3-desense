# Results

Measurements from two identical boards using an ESP32-S3R8 (in-package 8 MB octal DDR PSRAM at 80 MHz) with external QSPI flash, built with ESP-IDF 6.1.1 on January 1, 2027.

## Data format

`2027-01-01-first.csv` was captured with the earlier workbench version of the script, which swept TX power linearly across the same four channels (`2402`, `2426`, `2440`, `2480` MHz) instead of binary-searching:

- `needs_<mhz>`: TX power (dBm) at which 50% of DTM packets arrived. `-24.0` is the TX power floor, so any desense computed against a `-24.0` idle baseline is a lower bound ("at least").
- `worse_<mhz>`: desense in dB relative to the idle baseline (`needs` minus idle `needs`).
- `thousand_lines_per_s`: achieved PSRAM throughput in thousand 64-byte cache lines per second (where recorded).

Current runs of `desense.py` write one row per `(case, mhz)` in long format with columns `experiment,case,klines_per_s,mhz,threshold_dbm,desense_db`.

## Measurement notes

- `strength` ran on Board A only; all rows are single measurements.
- Board B showed 27–32 dB at 2480 MHz on several rows in `wires`, marked `2480 did not repeat`: re-running the same cases in `wires again` gave 5.9 dB.
- `every wire flips at every half clock` (alternating `0x00`/`0xFF` at 80 MHz DDR) intentionally places a strong tone directly on 2480 MHz (31 × 80 MHz), producing the 36.7–37.9 dB spike on both boards.
- One `2440` MHz row on Board A (`all 8, half against half`) spiked to 21.6 dB and is marked as likely external 2.4 GHz interference.

## Additional findings

- **2402 MHz is loud even on all-zeros reads** (8.7–11.7 dB). No `DQ` line toggles on all zeros, leaving the 80 MHz `DQS` strobe as the only switching signal on the bus—its 30th harmonic lands at 2400 MHz. Because `DQS` cannot be disabled independently, [README.md](../README.md) compares individual wire groups at 2426 MHz.
- **Random data at 2426 MHz:** `DQ4–DQ7` (in-package only) cost 0.7–4.5 dB across runs, and `DQ0–DQ3` (shared with external flash) cost 2.7–6.4 dB.
- **Throttling bandwidth barely helps:** Running at half speed (~688 klines/s) still caused 8.2 dB desense on Board A and 10.7 dB on Board B at 2402 MHz.
- **Changing PSRAM clock divider does not escape 2400 MHz:** ESP32-S3 PSRAM clock options divide 480 MHz, and 5 × 480 MHz = 2400 MHz, so every divider puts a harmonic on 2400 MHz (though lower frequencies like 40 MHz reduce harmonic amplitude).

## Related work

We found no prior report of this effect for the ESP32-S3, though memory-bus radio desense is well documented on other platforms:

- [Desense prediction and mitigation from DDR noise source (IEEE EMC 2018)](https://mst.elsevierpure.com/en/publications/desense-prediction-and-mitigation-from-ddr-noise-source/)
- [Intel DPTF / RFIM Linux driver](https://docs.kernel.org/driver-api/thermal/intel_dptf.html) (shifts memory clock away from Wi-Fi bands)
- [US9054908B2](https://patents.google.com/patent/US9054908B2/en) (inserting quiet gaps between memory bursts)
- [espressif/esp32-camera#869](https://github.com/espressif/esp32-camera/issues/869) (a similar clock-harmonic desense issue affecting Wi-Fi on ESP32-S3)
