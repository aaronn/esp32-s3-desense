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

#include <cassert>
#include <cstring>
#include <utility>

#include "util.h"

namespace radio {
namespace {

constexpr int kMinChannel = 0;
constexpr int kMaxChannel = 39;
constexpr int kMinPowerDbm = -24;
constexpr int kMaxPowerDbm = 18;
constexpr int kPowerStepDbm = 3;
constexpr int kMinListenMs = 10;
constexpr int kMaxListenMs = 10000;
constexpr int kDtmTimeout = -2;  // Distinct from NimBLE / HCI status codes.

struct DtmResult {
    int status;
    int packets;
};

QueueHandle_t dtm_results = nullptr;

// NimBLE delivers DTM completion status asynchronously via GAP event listeners.
int OnGapEvent(ble_gap_event* event, void*) {
    if (event->type == BLE_GAP_EVENT_TEST_UPDATE) {
        const DtmResult result = {event->dtm_state.status, event->dtm_state.num_pkt};
        xQueueSend(dtm_results, &result, 0);
    }
    return 0;
}

template <typename Fn>
DtmResult CallDtm(Fn fn) {
    DtmResult result = {kDtmTimeout, 0};
    xQueueReset(dtm_results);
    if (const int status = fn(); status != 0) {
        result.status = status;
    } else {
        xQueueReceive(dtm_results, &result, pdMS_TO_TICKS(1000));
    }
    return result;
}

int SetTxPower(int dbm) {
    const auto level = static_cast<esp_power_level_t>((dbm - kMinPowerDbm) / kPowerStepDbm);
    // DTM packets use the controller's default TX power type.
    return esp_ble_tx_power_set_enhanced(ESP_BLE_ENHANCED_PWR_TYPE_DEFAULT, 0, level);
}

}  // namespace

void Begin() {
    static SemaphoreHandle_t synced = xSemaphoreCreateBinary();
    static ble_gap_event_listener listener;
    dtm_results = xQueueCreate(4, sizeof(DtmResult));
    assert(synced != nullptr && dtm_results != nullptr);

    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = [] { xSemaphoreGive(synced); };
    ble_gap_event_listener_register(&listener, OnGapEvent, nullptr);
    nimble_port_freertos_init([](void*) {
        nimble_port_run();
        nimble_port_freertos_deinit();
    });
    xSemaphoreTake(synced, portMAX_DELAY);
}

int Send(int argc, char** argv) {
    static bool transmitting = false;
    if (std::exchange(transmitting, false)) {
        CallDtm(ble_gap_dtm_stop);
    }
    if (argc == 2 && strcmp(argv[1], "off") == 0) {
        OK("send off");
        return 0;
    }

    int channel = 0;
    int dbm = 0;
    if (argc != 3 || !ParseInt(argv[1], kMinChannel, kMaxChannel, &channel) ||
        !ParseInt(argv[2], kMinPowerDbm, kMaxPowerDbm, &dbm) ||
        (dbm - kMinPowerDbm) % kPowerStepDbm != 0) {
        FAIL("send <channel 0..39> <dBm -24..18 step 3>, or send off");
        return 0;
    }

    constexpr uint8_t kPayloadBytes = 37;
    constexpr uint8_t kPayloadPrbs9 = 0;
    int status = SetTxPower(dbm);
    if (status == 0) {
        status =
            CallDtm([&] { return ble_gap_dtm_tx_start(channel, kPayloadBytes, kPayloadPrbs9); })
                .status;
    }
    if (status != 0) {
        FAIL("send: error %d", status);
        return 0;
    }

    transmitting = true;
    OK("send channel=%d dbm=%d", channel, dbm);
    return 0;
}

int Receive(int argc, char** argv) {
    int channel = 0;
    int ms = 0;
    if (argc != 3 || !ParseInt(argv[1], kMinChannel, kMaxChannel, &channel) ||
        !ParseInt(argv[2], kMinListenMs, kMaxListenMs, &ms)) {
        FAIL("receive <channel 0..39> <ms 10..10000>");
        return 0;
    }

    if (const DtmResult started = CallDtm([&] { return ble_gap_dtm_rx_start(channel); });
        started.status != 0) {
        FAIL("receive: error %d", started.status);
        return 0;
    }

    const int64_t start_us = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(ms));
    const int elapsed_us = static_cast<int>(esp_timer_get_time() - start_us);

    const DtmResult stopped = CallDtm(ble_gap_dtm_stop);
    if (stopped.status != 0) {
        FAIL("receive: stop error %d", stopped.status);
        return 0;
    }
    OK("receive packets=%d us=%d", stopped.packets, elapsed_us);
    return 0;
}

}  // namespace radio
