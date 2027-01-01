#include "radio.h"

#include <esp_bt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <host/ble_hs.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>

#include <cstdlib>
#include <cstring>
#include <utility>

#include "answer.h"

namespace radio {
namespace {

struct Result {
    int error;
    int packets;
};
QueueHandle_t results;

// NimBLE hands the test's results to a listener, not to the caller.
int OnEvent(ble_gap_event* event, void*) {
    if (event->type == BLE_GAP_EVENT_TEST_UPDATE) {
        const Result result = {event->dtm_state.status, event->dtm_state.num_pkt};
        xQueueSend(results, &result, 0);
    }
    return 0;
}

constexpr int kNoAnswer = -2;  // No error of NimBLE's or the controller's own has this number.

template <typename Call>
Result Ask(Call call) {
    Result result = {kNoAnswer, 0};
    xQueueReset(results);
    if (const int error = call(); error != 0) {
        result.error = error;
    } else {
        xQueueReceive(results, &result, pdMS_TO_TICKS(1000));
    }
    return result;
}

int SetPower(int dbm) {
    const auto level = static_cast<esp_power_level_t>((dbm + 24) / 3);
    // Test packets have no kind of their own in this list, so they follow the default.
    return esp_ble_tx_power_set_enhanced(ESP_BLE_ENHANCED_PWR_TYPE_DEFAULT, 0, level);
}

}  // namespace

void Begin() {
    static SemaphoreHandle_t ready = xSemaphoreCreateBinary();
    static ble_gap_event_listener listener;
    results = xQueueCreate(4, sizeof(Result));
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = [] { xSemaphoreGive(ready); };
    ble_gap_event_listener_register(&listener, OnEvent, nullptr);
    nimble_port_freertos_init([](void*) {
        nimble_port_run();
        nimble_port_freertos_deinit();
    });
    xSemaphoreTake(ready, portMAX_DELAY);
}

int Send(int argc, char** argv) {
    static bool sending = false;
    if (std::exchange(sending, false)) {
        Ask(ble_gap_dtm_stop);
    }
    if (argc == 2 && strcmp(argv[1], "off") == 0) {
        OK("send off");
        return 0;
    }
    const int channel = argc > 2 ? atoi(argv[1]) : -1, dbm = argc > 2 ? atoi(argv[2]) : 99;
    if (channel < 0 || channel > 39 || dbm < -24 || dbm > 18) {
        FAIL("send <channel 0..39> <dBm -24..18>, or send off");
        return 0;
    }
    constexpr int kBytes = 37, kRandomContent = 0;
    int error = SetPower(dbm);
    if (error == 0) {
        error = Ask([&] { return ble_gap_dtm_tx_start(channel, kBytes, kRandomContent); }).error;
    }
    if (error != 0) {
        FAIL("send: error %d", error);
        return 0;
    }
    sending = true;
    OK("send channel=%d dbm=%d", channel, dbm);
    return 0;
}

int Receive(int argc, char** argv) {
    const int channel = argc > 2 ? atoi(argv[1]) : -1, ms = argc > 2 ? atoi(argv[2]) : 0;
    if (channel < 0 || channel > 39 || ms < 10 || ms > 10000) {
        FAIL("receive <channel 0..39> <ms 10..10000>");
        return 0;
    }
    if (const Result started = Ask([&] { return ble_gap_dtm_rx_start(channel); });
        started.error != 0) {
        FAIL("receive: error %d", started.error);
        return 0;
    }
    const int64_t began = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(ms));
    const int us = esp_timer_get_time() - began;
    const Result stopped = Ask(ble_gap_dtm_stop);
    if (stopped.error != 0) {
        FAIL("receive: error %d at the end", stopped.error);
        return 0;
    }
    OK("receive packets=%d us=%d", stopped.packets, us);
    return 0;
}

}  // namespace radio
