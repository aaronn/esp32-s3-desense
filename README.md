# esp32-s3-desense

**An ESP32-S3R8 hears Bluetooth about 12 dB worse while it reads its own PSRAM.** The noise comes from the PSRAM's output drivers,
inside the chip's package.

You may know it as connections that work on the bench but fail across the room, and only while the device is busy. In our test with
a weak signal, 39 to 48 of 50 connection requests got lost while the PSRAM was read at full speed. With the PSRAM idle, it was 3
or 4.

This repository measures the effect with two boards and two USB cables.

## Evidence

Each number is how many dB stronger the sender had to be than with an idle PSRAM. Differences under 3 dB mean little.

**Reading is loud, writing isn't.** On a read the PSRAM drives the data wires, on a write the processor does.

| At 2402 MHz | Board A | Board B |
|---|---|---|
| PSRAM is read | 10.9 | 9.1 |
| PSRAM is written | 2.2 | 2.7 |

**Weaker PSRAM outputs make less noise.**

| Output strength, at 2402 MHz | Board A |
|---|---|
| full (ESP-IDF's setting) | 12.3 |
| half | 7.8 |
| quarter | 4.4 |

**The wires inside the package are enough.** Four of the eight data wires also run across the board to the flash chip. The other four
only join the processor and the PSRAM. We read data that switches only some of them.

| Wires that switch together, at 2426 MHz | Board A | Board B |
|---|---|---|
| none (all zeros) | -0.6 | 1.4 |
| the four that also cross the board | 3.0 | 6.0 |
| the four inside the package | 7.9 | 7.8 |

**Not shown yet:** that other boards do it too. We expect so, because the package is the same, but both of ours are the same model. If
you measure another one, please open an issue with your CSV files.

## What helps

- **Pause PSRAM work in the moments that matter**, such as the few milliseconds after an advertisement. Less traffic alone isn't
  enough: about a twentieth of it still cost 4.6 dB.
- **Lower the PSRAM's output strength**, as in [drive.cc](firmware/main/drive.cc). Test it well: our boards read without errors at
  half and quarter strength, but didn't start at an eighth.
- **Run the PSRAM at 40 MHz** if half the bandwidth is enough. Lost requests fell to 1 to 5 of 50.

## Run it

You need two ESP32-S3 boards with octal PSRAM, connected through the chip's own USB port, and
[ESP-IDF 6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/). Flashing replaces what's on them.

```sh
cd firmware
idf.py build
idf.py -p PORT_A flash
idf.py -p PORT_B flash
cd ..
pip install pyserial
python3 desense.py --hearer PORT_A --sender PORT_B --out out-a
```

It takes about 3 minutes. Swap the ports to measure the other board.

One board sends the packets of Bluetooth's built-in receiver test, the other counts them. The script finds how weak the sender can get
before half are lost, with the PSRAM idle and busy. If idle already reaches -24 dBm, the end of the scale, move the boards further
apart.

All numbers, and how far to trust them, are in [results](results/).

## License

MIT
