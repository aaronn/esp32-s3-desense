#pragma once

// Bluetooth's own transmitter and receiver test ("direct test mode"): one board sends test
// packets on one channel, the other counts those that arrive without an error. No connection, no
// protocol, no retries.
namespace radio {

// Returns once the Bluetooth controller answers.
void Begin();

// send <channel 0..39> <dBm -24..18>   1,600 packets a second until told otherwise
// send off
int Send(int argc, char** argv);

// receive <channel 0..39> <ms>         counts the packets that arrive
int Receive(int argc, char** argv);

}  // namespace radio
