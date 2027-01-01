#pragma once

// Bluetooth LE Direct Test Mode (DTM) transmitter and receiver commands over
// NimBLE. DTM transmits unacknowledged 37-byte PRBS9 packets at 1,600 packets/s
// (625 us slots) on a fixed RF channel and counts CRC-valid packets on RX.
namespace radio {

// Initializes the NimBLE stack and blocks until the BLE controller syncs.
void Begin();

// send <channel 0..39> <dBm -24..18 step 3>   Starts continuous DTM TX.
// send off                                    Stops active DTM TX.
int Send(int argc, char** argv);

// receive <channel 0..39> <ms 10..10000>      Counts valid DTM packets over ms.
int Receive(int argc, char** argv);

}  // namespace radio
