#include "drive.h"

#include <esp_attr.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <rom/opi_flash.h>

#include <cstdint>
#include <cstdlib>

#include "answer.h"

namespace {

// Outlasts a restart. It is used once, so a strength that can't work is gone after the crash it
// causes.
struct Wish {
    uint32_t magic;
    int strength;
};
constexpr uint32_t kMagic = 0x57155E5D;
RTC_NOINIT_ATTR Wish wish;
DRAM_ATTR int in_force = -1;

uint32_t Next(uint32_t x) {
    x ^= x << 13;
    x ^= x >> 17;
    return x ^ (x << 5);
}

}  // namespace

// ESP-IDF has no setting for the strength: esp_psram_impl_octal.c always writes 0, the strongest, to
// the lowest two bits of the PSRAM's mode register 0. Every write to that register passes here,
// before ESP-IDF tunes the timing, so the tuning happens at the strength that is wished for.
extern "C" void __real_esp_rom_opiflash_exec_cmd(int, esp_rom_spiflash_read_mode_t, uint32_t, int,
                                                 uint32_t, int, int, const uint8_t*, int, uint8_t*,
                                                 int, uint32_t, bool);
extern "C" IRAM_ATTR void __wrap_esp_rom_opiflash_exec_cmd(
    int spi, esp_rom_spiflash_read_mode_t mode, uint32_t command, int command_bits,
    uint32_t address, int address_bits, int dummy_bits, const uint8_t* out, int out_bits,
    uint8_t* in, int in_bits, uint32_t select, bool erase) {
    constexpr uint32_t kWriteRegister = 0xC0C0;
    uint8_t changed[2];
    if (command == kWriteRegister && address == 0 && out_bits == 16) {
        in_force = wish.magic == kMagic ? wish.strength & 3 : 0;
        wish.magic = 0;
        changed[0] = (out[0] & ~3) | in_force;
        changed[1] = out[1];
        out = changed;
    }
    __real_esp_rom_opiflash_exec_cmd(spi, mode, command, command_bits, address, address_bits,
                                     dummy_bits, out, out_bits, in, in_bits, select, erase);
}

namespace drive {

int Command(int argc, char** argv) {
    if (argc > 1) {
        wish = {.magic = kMagic, .strength = atoi(argv[1]) & 3};
        OK("drive restarts");
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    }
    OK("drive %d", in_force);
    return 0;
}

int Check(int, char**) {
    constexpr size_t kSize = 1 << 20, kWords = kSize / sizeof(uint32_t);
    constexpr int kRounds = 12;
    auto* words = static_cast<uint32_t*>(heap_caps_aligned_alloc(64, kSize, MALLOC_CAP_SPIRAM));
    if (words == nullptr) {
        FAIL("check has no memory");
        return 0;
    }
    int wrong = 0;
    for (int round = 0; round < kRounds; round++) {
        const uint32_t seed = esp_random() | 1;
        uint32_t x = seed;
        for (size_t i = 0; i < kWords; i++) {
            words[i] = x = Next(x);
        }
        // Out of the cache, or it would be the cache that is checked.
        esp_cache_msync(words, kSize,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        x = seed;
        for (size_t i = 0; i < kWords; i++) {
            x = Next(x);
            wrong += words[i] != x;
        }
        vTaskDelay(1);
    }
    heap_caps_free(words);
    OK("check wrong=%d of=%d", wrong, static_cast<int>(kRounds * kWords));
    return 0;
}

}  // namespace drive
