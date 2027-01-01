# esp32-s3-desense

**When an ESP32-S3R8 reads its own PSRAM, its Bluetooth receiver goes deaf to weak signals.**

The R8 is 8 MB of PSRAM in the same package as the radio. Reading it makes electrical noise right next to the receiver. On our boards, Bluetooth then needed 10 to 13 dB more signal to get through. That's 10 to 20 times the power.

We found it because our own device missed connection requests, but only while it was busy and the signal was weak. A bare board that does nothing but read PSRAM fails the same way: 39 to 48 of 50 connection attempts failed at full speed, compared to 5 or 6 with PSRAM idle.

If your ESP32-S3 drops out under load, this may be your problem too. Such reports often end without a cause. [This S3R8 board](https://github.com/esphome/issues/issues/6456), for example, had Wi-Fi that got worse at about 5 meters. We found none that considers the PSRAM. With a second board and two USB cables, you can check yours.

## Evidence

Each table shows desense: how many dB more TX power it takes for half the packets to arrive, compared to idle PSRAM. Treat differences under 3 dB as noise. PSRAM runs at 80 MHz, as in Arduino's builds for this chip.

**Reads are loud, writes are not.** The PSRAM drives the bus on reads, the SoC on writes. GDMA does the transfers while both cores are idle.

| At 2402 MHz | Board A | Board B |
| --- | ---: | ---: |
| PSRAM read | 10.6 dB | 9.3 dB |
| PSRAM write | 1.7 dB | 2.6 dB |

**Lower PSRAM drive strength cuts the noise.** ESP-IDF always sets the maximum.

| `MR0` drive strength, 2402 MHz | Board A | Board B |
| --- | ---: | ---: |
| Full (`0`) | 13.0 dB | 11.0 dB |
| Half (`1`) | 8.6 dB | 8.0 dB |
| Quarter (`2`) | 4.7 dB | 5.1 dB |

**The lines inside the package are enough.** `DQ0-DQ3` also run across the board to the external flash. `DQ4-DQ7` have pins too, but nothing is connected to them on our boards. The data decides which lines switch.

| Lines switching in phase, 2426 MHz | Board A | Board B |
| --- | ---: | ---: |
| None (all zeros) | 0.2 dB | 0.8 dB |
| `DQ0-DQ3` | 2.2 dB | 4.9 dB |
| `DQ4-DQ7` | 7.2 dB | 4.7 dB |

At 2402 MHz even zeros are loud. Our best explanation is the 80 MHz strobe (`DQS`), whose 30th harmonic is 2400 MHz. It can't be turned off by itself, so we couldn't test that directly.

## What we don't know

- **Other boards.** Both of ours are the same model. We expect the same from other S3R8 boards, because the package is the same. If you measure one, please open an issue with your CSV files.
- **Wi-Fi.** We have a single run. On channel 1 with a weak signal, almost nothing got through at 36 Mbit/s and above while PSRAM was read. Elsewhere we saw little or no loss.

## What helps

- **Don't read PSRAM while you wait for something important**, such as a connection request in the moment after an advertisement. Less traffic helps only partly: at half speed, 8 and 10 dB were left.
- **Lower the PSRAM drive strength**, as in [drive.cc](firmware/main/drive.cc). Test it on your hardware: both boards read back 12 MB without errors at half and quarter strength. An eighth didn't work on board A.
- **Run PSRAM at 40 MHz** if half the bandwidth is enough. It's the default in ESP-IDF's own menu. Only 1 to 5 of 50 connection attempts failed then, possibly just because less data moves.

## Check your board

You need two ESP32-S3 boards with octal PSRAM, connected through the chip's native USB port, [ESP-IDF 6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/) and Python 3.10 or newer. Flashing overwrites what's on them.

```sh
cd firmware
idf.py build
idf.py -p PORT_A flash
idf.py -p PORT_B flash
cd ..
pip install pyserial
python3 desense.py --receiver PORT_A --transmitter PORT_B --out out-a
```

This takes about 3 minutes. Swap the ports to measure the other board.

The transmitter sends Bluetooth LE Direct Test Mode packets, which are never retried, and the receiver counts those that arrive intact. For each workload and channel, `desense.py` searches for the TX power at which half arrive. If that's already -24 dBm with PSRAM idle, the lowest setting, move the boards further apart.

All measurements and their limits are in [results](results/).

## License

[MIT](LICENSE)
