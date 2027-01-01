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

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "answer.h"

namespace traffic {
namespace {

constexpr size_t kSize = 1 << 20, kLine = 64, kLines = kSize / kLine;
constexpr int kCoreKhz = 240000;

// Each byte goes over the eight wires at once, one byte every half clock. So a wire whose bit is
// always 0 stays still, and the content alone decides which wires change.
struct Content {
    const char* name;
    uint32_t wires;     // These change, the others stay at 0.
    bool together;      // All of them follow one random bit,
    uint32_t opposite;  // except these, which do the opposite. Else each has its own random bits.
};
constexpr Content kContents[] = {
    {"random", 0xFFFFFFFF, false, 0},
    {"zeros", 0, false, 0},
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

enum class How { kRead, kDmaRead, kDmaWrite };
constexpr const char* kHows[] = {"read", "dma-read", "dma-write"};

How how;
const Content* content;
int rate_per_core;
int64_t began;
std::atomic<bool> go_on = false;
std::atomic<int> working = 0, ready = 0, broken = 0;
std::atomic<uint64_t> lines = 0;

IRAM_ATTR uint32_t Next(uint32_t x) {
    x ^= x << 13;
    x ^= x >> 17;
    return x ^ (x << 5);
}

void Fill(uint8_t* memory, size_t bytes) {
    auto* words = reinterpret_cast<uint32_t*>(memory);
    uint32_t x = esp_random() | 1;
    for (size_t i = 0; i < bytes / sizeof(uint32_t); i++) {
        x = Next(x);
        const uint32_t bits =
            content->together ? ((x & 0x01010101) * 0xFF) ^ content->opposite : x;
        words[i] = bits & content->wires;
    }
}

// The next line is worked out in the core's registers, so that only the one word that is read uses
// the cache, and the line it needs is the only traffic.
IRAM_ATTR uint32_t ReadLines(const uint8_t* outside, uint32_t x, int count, uint32_t cycles) {
    uint32_t due = esp_cpu_get_cycle_count();
    for (int i = 0; i < count; i++) {
        x = Next(x);
        *reinterpret_cast<const volatile uint32_t*>(outside + x % kLines * kLine);
        if (cycles != 0) {
            due += cycles;
            while (static_cast<int32_t>(due - esp_cpu_get_cycle_count()) > 0) {
            }
        }
    }
    return x;
}

// The idle task must run now and then, or the watchdog ends the measurement.
void RestNowAndThen(int64_t* rested) {
    if (esp_timer_get_time() - *rested > 50 * 1000) {
        vTaskDelay(1);
        *rested = esp_timer_get_time();
    }
}

void Cores(const uint8_t* outside) {
    constexpr int kAtOnce = 64;
    const uint32_t cycles = rate_per_core > 0 ? kCoreKhz / rate_per_core : 0;
    uint32_t x = esp_random() | 1;
    int64_t rested = esp_timer_get_time();
    while (go_on) {
        x = ReadLines(outside, x, kAtOnce, cycles);
        lines += kAtOnce;
        RestNowAndThen(&rested);
    }
}

IRAM_ATTR bool OnCopied(async_memcpy_handle_t, async_memcpy_event_t*, void* done) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(done), &woken);
    return woken == pdTRUE;
}

// Two copies are always under way, so the engine never waits for a core.
bool Engine(uint8_t* outside) {
    constexpr size_t kPiece = 4096;
    auto* inside = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(kLine, 2 * kPiece, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    SemaphoreHandle_t done = xSemaphoreCreateCounting(2, 0);
    async_memcpy_config_t config = ASYNC_MEMCPY_DEFAULT_CONFIG();
    config.dma_burst_size = kLine;
    async_memcpy_handle_t engine = nullptr;
    bool good = inside != nullptr && done != nullptr &&
                esp_async_memcpy_install_gdma_ahb(&config, &engine) == ESP_OK;
    if (good) {
        Fill(inside, 2 * kPiece);
        int under_way = 0, side = 0;
        size_t at = 0;
        int64_t rested = esp_timer_get_time();
        while (go_on && good) {
            uint8_t* here = inside + side * kPiece;
            uint8_t* there = outside + at;
            side ^= 1;
            at = (at + kPiece) % kSize;
            const bool in = how == How::kDmaRead;
            good = esp_async_memcpy(engine, in ? here : there, in ? there : here, kPiece, OnCopied,
                                    done) == ESP_OK;
            under_way += good;
            if (under_way == 2) {
                xSemaphoreTake(done, portMAX_DELAY);
                under_way--;
            }
            lines += kPiece / kLine;
            RestNowAndThen(&rested);
        }
        while (under_way-- > 0) {
            xSemaphoreTake(done, portMAX_DELAY);
        }
        esp_async_memcpy_uninstall(engine);
    }
    if (done != nullptr) {
        vSemaphoreDelete(done);
    }
    heap_caps_free(inside);
    return good;
}

void Work(void*) {
    auto* outside =
        static_cast<uint8_t*>(heap_caps_aligned_alloc(kLine, kSize, MALLOC_CAP_SPIRAM));
    if (outside != nullptr) {
        Fill(outside, kSize);
        esp_cache_msync(outside, kSize,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
    ready++;
    while (outside != nullptr && ready < working && go_on) {
        vTaskDelay(1);
    }
    if (outside == nullptr) {
        broken++;
    } else if (how == How::kRead) {
        Cores(outside);
    } else if (!Engine(outside)) {
        broken++;
    }
    heap_caps_free(outside);
    working--;
    vTaskDelete(nullptr);
}

int End() {
    go_on = false;
    while (working > 0) {
        vTaskDelay(1);
    }
    const double ms = (esp_timer_get_time() - began) / 1e3;
    return began == 0 ? 0 : static_cast<int>(lines / ms);
}

}  // namespace

int Command(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "off") == 0) {
        const int rate = End();
        if (broken > 0) {
            FAIL("traffic broke down");
        } else {
            OK("traffic off, thousand lines a second=%d", rate);
        }
        began = 0;
        return 0;
    }
    int chosen = -1;
    content = nullptr;
    for (int i = 0; argc > 2 && i < 3; i++) {
        chosen = strcmp(argv[1], kHows[i]) == 0 ? i : chosen;
    }
    for (const Content& each : kContents) {
        content = argc > 2 && strcmp(argv[2], each.name) == 0 ? &each : content;
    }
    if (chosen < 0 || content == nullptr || working > 0) {
        FAIL("traffic <read|dma-read|dma-write> <content> [thousand lines a second], or traffic off");
        return 0;
    }
    how = static_cast<How>(chosen);
    const int cores = how == How::kRead ? 2 : 1;
    rate_per_core = argc > 3 ? atoi(argv[3]) / cores : 0;
    broken = ready = 0;
    lines = 0;
    go_on = true;
    working = cores;
    for (int core = 0; core < cores; core++) {
        xTaskCreatePinnedToCore(Work, "traffic", 4096, nullptr, 1, nullptr, core);
    }
    while (ready < cores) {
        vTaskDelay(1);
    }
    began = esp_timer_get_time();
    OK("traffic %s %s", kHows[chosen], content->name);
    return 0;
}

}  // namespace traffic
