#pragma once

// Generates controlled octal PSRAM bus traffic with selectable transfer
// direction, throughput, and active data lines (DQ0-DQ7).
namespace traffic {

// traffic <mode> <pattern> [klines_per_s]
//   mode:
//     read       Both cores issue random 64-byte cache-line reads from PSRAM.
//     dma-read   GDMA copies PSRAM -> internal SRAM while both cores sleep.
//     dma-write  GDMA copies internal SRAM -> PSRAM while both cores sleep.
//   pattern:     Selects which DQ0-DQ7 lines toggle (see kPatterns in traffic.cc).
//   klines_per_s Total thousand 64-byte lines/s across cores (0 = unthrottled).
//
// traffic off    Stops active traffic and reports achieved klines_s.
int Command(int argc, char** argv);

}  // namespace traffic
