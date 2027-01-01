# Results

Two identical boards with an ESP32-S3R8 and a flash chip outside the package, ESP-IDF 6.1.1, January 1, 2027.

- `board-a/` and `board-b/` hold the run that the main README quotes, as `desense.py` saved it. `needs_dbm` is the sender's strength
  at which half of the packets arrive, `worse_db` the difference to an idle PSRAM. `<-24` is beyond the scale, so a loss counted from
  there is "at least".
- `first-run.csv` was measured earlier the same day with the workbench version of the program, and has more rows. The two runs
  agree within about 2 dB on what the main README says.
- The counts of lost connection requests and the 40 MHz result come from that workbench version too. `desense.py` doesn't measure them.

These runs stepped through the sender's strengths one by one. `desense.py` now halves the scale, which is faster. Only
`board-a/single.csv` was measured that way.

## What else they show

- **2402 MHz is loud even with zeros**, 9 to 13 dB. No data wire switches then, but the strobe (DQS) does: it runs at 80 MHz, and 30
  times 80 is 2400. That it's the strobe is concluded, because nothing else is left. It can't be switched off by itself. This is why
  the main README compares the wires at 2426 MHz.
- **With random data** at 2426 MHz, the four wires inside the package cost 0.7 to 4.5 dB and the four that cross the board 2.7 to 6.4.
- **Another PSRAM frequency** probably won't save 2402 MHz: they all divide 480 MHz, and five times 480 is 2400.

## What we can't explain

On board B, 2480 MHz sometimes got 27 to 32 dB worse, in both runs and only while the PSRAM was read. The same rows gave about 6 dB at
other times. It never happened on board A with the same data. Don't rely on a single number at 2480 MHz.

(The row "every wire flips at every half clock" in `first-run.csv` is something else: that pattern puts a tone exactly on 2480 MHz, on
both boards.)

## Who else has seen this

We found no report of it for the ESP32-S3. For memory buses in general it's well known:
[IEEE EMC 2018](https://mst.elsevierpure.com/en/publications/desense-prediction-and-mitigation-from-ddr-noise-source/),
[Intel's Linux driver](https://docs.kernel.org/driver-api/thermal/intel_dptf.html) that moves the memory's rate away from Wi-Fi, and
[a patent](https://patents.google.com/patent/US9054908B2/en) on gaps between memory bursts. A camera's clock pin does something similar
to Wi-Fi on this chip: [esp32-camera #869](https://github.com/espressif/esp32-camera/issues/869).
