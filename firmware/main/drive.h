#pragma once

// Controls the octal PSRAM's output drive strength (MR0[1:0]), which governs
// how hard the PSRAM die drives DQ0-DQ7 and DQS during reads.
namespace drive {

// drive         Reports the active MR0 drive strength (0..3).
// drive <0..3>  Stores a one-shot strength in RTC noinit RAM and reboots:
//               0 = full (ESP-IDF default), 1 = half, 2 = quarter, 3 = eighth.
int Command(int argc, char** argv);

// check         Writes, flushes, and verifies 12 x 1 MB of pseudorandom PSRAM
//               data, reporting the count of mismatched 32-bit words.
int Check(int argc, char** argv);

}  // namespace drive
