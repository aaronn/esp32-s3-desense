#pragma once

// Traffic between the processor and the PSRAM, with control over its direction, its amount and which
// of the eight data wires (DQ0 to DQ7) change.
namespace traffic {

// traffic <how> <content> [thousand lines a second, both cores together; 0: as fast as it goes]
//   how      read       both cores read one word of a line of 64 bytes picked at random, so the cache
//                       fetches that line and nothing else happens
//            dma-read   the copy engine reads, both cores sleep
//            dma-write  the copy engine writes, both cores sleep
//   content  see kContents in traffic.cc
// traffic off           ends it and says how many lines a second went over the wires
int Command(int argc, char** argv);

}  // namespace traffic
