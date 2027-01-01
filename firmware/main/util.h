#pragma once

#include <esp_attr.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

// Every console command prints a single OK or FAIL line that desense.py parses.
#define OK(format, ...) printf("OK " format "\n", ##__VA_ARGS__)
#define FAIL(format, ...) printf("FAIL " format "\n", ##__VA_ARGS__)

// Fast 32-bit xorshift PRNG (requires a non-zero state). Lives in IRAM so the
// cache-line reader loop never fetches instructions from flash.
IRAM_ATTR inline uint32_t Xorshift32(uint32_t x) {
    x ^= x << 13;
    x ^= x >> 17;
    return x ^ (x << 5);
}

// Parses a base-10 integer within [min_val, max_val], rejecting trailing junk.
inline bool ParseInt(const char* text, int min_val, int max_val, int* out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    char* end = nullptr;
    errno = 0;
    const long value = strtol(text, &end, 10);
    if (errno != 0 || *end != '\0' || value < min_val || value > max_val) {
        return false;
    }
    *out = static_cast<int>(value);
    return true;
}
