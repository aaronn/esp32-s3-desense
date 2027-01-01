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

#include "util.h"

namespace {

// Persists a requested drive strength across a single software reset. Cleared
// immediately when applied so an unstable setting (such as 1/8 strength) drops
// back to ESP-IDF's default after the resulting boot failure.
struct PendingDrive {
    uint32_t magic;
    int strength;
};

constexpr uint32_t kPendingMagic = 0x57155E5D;
RTC_NOINIT_ATTR PendingDrive pending_drive;
DRAM_ATTR int active_drive = -1;

}  // namespace

// ESP-IDF exposes no Kconfig option for octal PSRAM drive strength:
// esp_psram_impl_octal.c hardcodes MR0[1:0] = 0 (full strength) right before
// mspi_timing_psram_tuning(). Wrapping esp_rom_opiflash_exec_cmd via
// -Wl,--wrap lets us substitute MR0[1:0] before timing calibration runs.
extern "C" void __real_esp_rom_opiflash_exec_cmd(int, esp_rom_spiflash_read_mode_t, uint32_t, int,
                                                 uint32_t, int, int, const uint8_t*, int, uint8_t*,
                                                 int, uint32_t, bool);

extern "C" IRAM_ATTR void __wrap_esp_rom_opiflash_exec_cmd(
    int spi, esp_rom_spiflash_read_mode_t mode, uint32_t command, int command_bits,
    uint32_t address, int address_bits, int dummy_bits, const uint8_t* out, int out_bits,
    uint8_t* in, int in_bits, uint32_t select, bool erase) {
    constexpr uint32_t kOpiRegWrite = 0xC0C0;
    uint8_t patched[2];
    if (command == kOpiRegWrite && address == 0 && out_bits == 16 && out != nullptr) {
        active_drive = pending_drive.magic == kPendingMagic ? (pending_drive.strength & 3) : 0;
        pending_drive.magic = 0;
        patched[0] = (out[0] & ~0x03U) | static_cast<uint8_t>(active_drive);
        patched[1] = out[1];
        out = patched;
    }
    __real_esp_rom_opiflash_exec_cmd(spi, mode, command, command_bits, address, address_bits,
                                     dummy_bits, out, out_bits, in, in_bits, select, erase);
}

namespace drive {

int Command(int argc, char** argv) {
    if (argc == 1) {
        OK("drive %d", active_drive);
        return 0;
    }
    int strength = 0;
    if (argc != 2 || !ParseInt(argv[1], 0, 3, &strength)) {
        FAIL("drive [0..3]");
        return 0;
    }
    pending_drive = {.magic = kPendingMagic, .strength = strength};
    OK("drive rebooting");
    // Give USB-Serial/JTAG time to flush the OK line before resetting.
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

int Check(int, char**) {
    constexpr size_t kBufferBytes = 1 << 20;
    constexpr size_t kWords = kBufferBytes / sizeof(uint32_t);
    constexpr int kRounds = 12;

    auto* words =
        static_cast<uint32_t*>(heap_caps_aligned_alloc(64, kBufferBytes, MALLOC_CAP_SPIRAM));
    if (words == nullptr) {
        FAIL("check: out of PSRAM");
        return 0;
    }

    int wrong = 0;
    for (int round = 0; round < kRounds; round++) {
        const uint32_t seed = esp_random() | 1U;
        uint32_t x = seed;
        for (size_t i = 0; i < kWords; i++) {
            x = Xorshift32(x);
            words[i] = x;
        }
        // Write back and invalidate so reads actually cross the PSRAM bus.
        esp_cache_msync(words, kBufferBytes,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        x = seed;
        for (size_t i = 0; i < kWords; i++) {
            x = Xorshift32(x);
            wrong += (words[i] != x);
        }
        vTaskDelay(1);
    }

    heap_caps_free(words);
    OK("check wrong=%d total=%d", wrong, static_cast<int>(kRounds * kWords));
    return 0;
}

}  // namespace drive
