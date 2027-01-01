#pragma once

// How strongly the PSRAM drives its own outputs: its data wires and its strobe, while it is read.
namespace drive {

// drive            what is in force
// drive <0..3>     restarts with that strength, for this one start: 0 full, which is what ESP-IDF
//                  sets, 1 half, 2 a quarter, 3 an eighth
int Command(int argc, char** argv);

// check            writes 1 MB of random content, reads it back and counts the wrong words
int Check(int argc, char** argv);

}  // namespace drive
