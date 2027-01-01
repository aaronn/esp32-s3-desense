#include "traffic.h"

#include <esp_async_memcpy.h>
#include <esp_attr.h>
#include <esp_cache.h>
#include <esp_cpu.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "util.h"

namespace traffic {
namespace {

// 1 MB per worker is >> the 32 KB data cache, so random line reads almost
// always miss and trigger a real 64-byte PSRAM burst.
constexpr size_t kBufferBytes = 1 << 20;
constexpr size_t kCacheLineBytes = 64;
constexpr size_t kCacheLines = kBufferBytes / kCacheLineBytes;
constexpr int kCpuFreqKhz = 240000;

// On an octal DDR bus, each byte transfers across DQ0-DQ7 simultaneously on a
// clock edge. Keeping a bit position at 0 holds that wire static, so buffer
// content directly controls which DQ lines switch and whether they switch in
// phase (common-mode) or opposed (differential).
struct Pattern {
    const char* name;
    uint32_t mask;      // Active DQ bits per byte (replicated across 4 bytes).
    bool in_phase;      // True: all active bits follow one random bit per byte.
    uint32_t invert;    // Bits inverted relative to the shared bit when in_phase.
};

constexpr Pattern kPatterns[] = {
    {"random", 0xFFFFFFFF, false, 0},
    {"zeros", 0x00000000, false, 0},
    {"dq0-3", 0x0F0F0F0F, false, 0},
    {"dq4-7", 0xF0F0F0F0, false, 0},
    {"together", 0xFFFFFFFF, true, 0},
    {"balanced", 0xFFFFFFFF, true, 0x55555555},
    {"dq0-3-together", 0x0F0F0F0F, true, 0},
    {"dq0-3-balanced", 0x0F0F0F0F, true, 0x05050505},
    {"dq4-7-together", 0xF0F0F0F0, true, 0},
    {"dq4-7-balanced", 0xF0F0F0F0, true, 0x50505050},
    {"dq0", 0x01010101, false, 0},
    {"dq1", 0x02020202, false, 0},
    {"dq2", 0x04040404, false, 0},
    {"dq3", 0x08080808, false, 0},
    {"dq4", 0x10101010, false, 0},
    {"dq5", 0x20202020, false, 0},
    {"dq6", 0x40404040, false, 0},
    {"dq7", 0x80808080, false, 0},
};

enum class Mode { kCpuRead, kDmaRead, kDmaWrite };
constexpr const char* kModes[] = {"read", "dma-read", "dma-write"};

Mode active_mode = Mode::kCpuRead;
const Pattern* active_pattern = nullptr;
int rate_per_core = 0;  // Target thousand lines/s per core (0 = unthrottled).
int64_t start_us = 0;

std::atomic<bool> running = false;
std::atomic<bool> release_workers = false;
std::atomic<int> active_tasks = 0;
std::atomic<int> ready_tasks = 0;
std::atomic<int> failed_tasks = 0;
std::atomic<uint64_t> lines_transferred = 0;

void FillBuffer(uint8_t* buffer, size_t bytes, const Pattern& pattern) {
    auto* words = reinterpret_cast<uint32_t*>(buffer);
    uint32_t x = esp_random() | 1U;
    for (size_t i = 0; i < bytes / sizeof(uint32_t); i++) {
        x = Xorshift32(x);
        const uint32_t bits =
            pattern.in_phase ? ((x & 0x01010101U) * 0xFFU) ^ pattern.invert : x;
        words[i] = bits & pattern.mask;
    }
}

// Computes each target address in registers so only the single volatile load
// touches the data cache and triggers a PSRAM fetch.
IRAM_ATTR uint32_t ReadCacheLines(const uint8_t* psram_buf, uint32_t x, int count,
                                  uint32_t cycles_per_line) {
    uint32_t deadline = esp_cpu_get_cycle_count();
    for (int i = 0; i < count; i++) {
        x = Xorshift32(x);
        const uint8_t* addr = psram_buf + (x % kCacheLines) * kCacheLineBytes;
        *reinterpret_cast<const volatile uint32_t*>(addr);
        if (cycles_per_line != 0) {
            deadline += cycles_per_line;
            while (static_cast<int32_t>(deadline - esp_cpu_get_cycle_count()) > 0) {
            }
        }
    }
    return x;
}

// Yields briefly every 50 ms so FreeRTOS idle tasks feed the task watchdog.
void YieldForWatchdog(int64_t* last_yield_us) {
    if (esp_timer_get_time() - *last_yield_us > 50 * 1000) {
        vTaskDelay(1);
        *last_yield_us = esp_timer_get_time();
    }
}

void RunCpuReads(const uint8_t* psram_buf) {
    constexpr int kBatch = 64;
    // 240,000 kcycles/s divided by klines/s yields cycles per cache line.
    const uint32_t cycles_per_line =
        rate_per_core > 0 ? static_cast<uint32_t>(kCpuFreqKhz / rate_per_core) : 0;
    uint32_t x = esp_random() | 1U;
    int64_t last_yield_us = esp_timer_get_time();

    while (running.load(std::memory_order_relaxed)) {
        x = ReadCacheLines(psram_buf, x, kBatch, cycles_per_line);
        lines_transferred.fetch_add(kBatch, std::memory_order_relaxed);
        YieldForWatchdog(&last_yield_us);
    }
}

IRAM_ATTR bool OnDmaDone(async_memcpy_handle_t, async_memcpy_event_t*, void* sem) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(sem), &woken);
    return woken == pdTRUE;
}

// Keeps two 4 KB GDMA transfers queued back-to-back so the bus stays saturated
// while both CPU cores remain mostly idle.
bool RunDmaLoop(uint8_t* psram_buf) {
    constexpr size_t kChunkBytes = 4096;
    auto* sram_buf = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(kCacheLineBytes, 2 * kChunkBytes,
                                MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    SemaphoreHandle_t done = xSemaphoreCreateCounting(2, 0);
    async_memcpy_config_t config = ASYNC_MEMCPY_DEFAULT_CONFIG();
    config.dma_burst_size = kCacheLineBytes;
    async_memcpy_handle_t dma = nullptr;

    bool ok = sram_buf != nullptr && done != nullptr &&
              esp_async_memcpy_install_gdma_ahb(&config, &dma) == ESP_OK;
    if (ok) {
        FillBuffer(sram_buf, 2 * kChunkBytes, *active_pattern);
        int in_flight = 0;
        int slot = 0;
        size_t offset = 0;
        int64_t last_yield_us = esp_timer_get_time();
        const bool is_read = active_mode == Mode::kDmaRead;

        while (running.load(std::memory_order_relaxed) && ok) {
            uint8_t* local = sram_buf + slot * kChunkBytes;
            uint8_t* remote = psram_buf + offset;
            slot ^= 1;
            offset = (offset + kChunkBytes) % kBufferBytes;

            ok = esp_async_memcpy(dma, is_read ? local : remote, is_read ? remote : local,
                                  kChunkBytes, OnDmaDone, done) == ESP_OK;
            if (ok) {
                in_flight++;
                lines_transferred.fetch_add(kChunkBytes / kCacheLineBytes,
                                            std::memory_order_relaxed);
                if (in_flight == 2) {
                    xSemaphoreTake(done, portMAX_DELAY);
                    in_flight--;
                }
            }
            YieldForWatchdog(&last_yield_us);
        }

        while (in_flight-- > 0) {
            xSemaphoreTake(done, portMAX_DELAY);
        }
        esp_async_memcpy_uninstall(dma);
    }

    if (done != nullptr) {
        vSemaphoreDelete(done);
    }
    heap_caps_free(sram_buf);
    return ok;
}

void WorkerTask(void*) {
    auto* psram_buf =
        static_cast<uint8_t*>(heap_caps_aligned_alloc(kCacheLineBytes, kBufferBytes,
                                                      MALLOC_CAP_SPIRAM));
    if (psram_buf != nullptr) {
        FillBuffer(psram_buf, kBufferBytes, *active_pattern);
        esp_cache_msync(psram_buf, kBufferBytes,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }

    ready_tasks++;
    while (!release_workers.load(std::memory_order_acquire) &&
           running.load(std::memory_order_relaxed)) {
        vTaskDelay(1);
    }

    if (psram_buf == nullptr) {
        failed_tasks++;
    } else if (active_mode == Mode::kCpuRead) {
        RunCpuReads(psram_buf);
    } else if (!RunDmaLoop(psram_buf)) {
        failed_tasks++;
    }

    heap_caps_free(psram_buf);
    active_tasks--;
    vTaskDelete(nullptr);
}

int StopWorkers() {
    running = false;
    while (active_tasks > 0) {
        vTaskDelay(1);
    }
    if (start_us == 0) {
        return 0;
    }
    const double elapsed_ms = (esp_timer_get_time() - start_us) / 1e3;
    return elapsed_ms > 0.0 ? static_cast<int>(lines_transferred.load() / elapsed_ms) : 0;
}

const Pattern* FindPattern(const char* name) {
    for (const Pattern& pattern : kPatterns) {
        if (strcmp(name, pattern.name) == 0) {
            return &pattern;
        }
    }
    return nullptr;
}

int FindMode(const char* name) {
    for (int i = 0; i < 3; i++) {
        if (strcmp(name, kModes[i]) == 0) {
            return i;
        }
    }
    return -1;
}

}  // namespace

int Command(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "off") == 0) {
        const int rate = StopWorkers();
        start_us = 0;
        if (failed_tasks > 0) {
            FAIL("traffic: worker failed");
        } else {
            OK("traffic off klines_s=%d", rate);
        }
        return 0;
    }

    if (active_tasks > 0) {
        FAIL("traffic: already running");
        return 0;
    }

    const int mode_index = argc >= 3 ? FindMode(argv[1]) : -1;
    const Pattern* pattern = argc >= 3 ? FindPattern(argv[2]) : nullptr;
    int total_rate = 0;
    const bool rate_ok = argc == 3 || (argc == 4 && ParseInt(argv[3], 0, kCpuFreqKhz, &total_rate));
    if (mode_index < 0 || pattern == nullptr || !rate_ok) {
        FAIL("traffic <read|dma-read|dma-write> <pattern> [klines_per_s], or traffic off");
        return 0;
    }

    active_mode = static_cast<Mode>(mode_index);
    active_pattern = pattern;
    const int num_cores = active_mode == Mode::kCpuRead ? 2 : 1;
    rate_per_core = total_rate > 0 ? std::max(1, total_rate / num_cores) : 0;

    failed_tasks = 0;
    ready_tasks = 0;
    lines_transferred = 0;
    release_workers = false;
    running = true;
    active_tasks = 0;

    int spawned = 0;
    for (int core = 0; core < num_cores; core++) {
        active_tasks++;
        if (xTaskCreatePinnedToCore(WorkerTask, "traffic", 4096, nullptr, 1, nullptr, core) ==
            pdPASS) {
            spawned++;
        } else {
            active_tasks--;
            failed_tasks++;
        }
    }

    if (spawned < num_cores) {
        StopWorkers();
        FAIL("traffic: failed to spawn worker tasks");
        return 0;
    }

    while (ready_tasks < num_cores) {
        vTaskDelay(1);
    }
    start_us = esp_timer_get_time();
    release_workers.store(true, std::memory_order_release);

    OK("traffic %s %s", kModes[mode_index], pattern->name);
    return 0;
}

}  // namespace traffic
