// Bench firmware for measuring ESP32-S3R8 BLE receiver desense caused by octal
// PSRAM reads. Driven over USB-Serial/JTAG by desense.py, or interactively via
// the console (`help` lists commands).
#include <esp_console.h>
#include <esp_psram.h>

#include "drive.h"
#include "radio.h"
#include "traffic.h"
#include "util.h"

namespace {

int Hello(int, char**) {
    OK("hello psram=%d", static_cast<int>(esp_psram_get_size()));
    return 0;
}

void RegisterCommand(const char* name, const char* help, esp_console_cmd_func_t func) {
    esp_console_cmd_t cmd = {};
    cmd.command = name;
    cmd.help = help;
    cmd.func = func;
    ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
}

}  // namespace

extern "C" void app_main() {
    radio::Begin();

    esp_console_repl_t* repl = nullptr;
    esp_console_repl_config_t config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    config.prompt = "desense>";
    config.task_stack_size = 8 * 1024;
    const esp_console_dev_usb_serial_jtag_config_t usb =
        ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&usb, &config, &repl));

    RegisterCommand("hello", "Report readiness and detected PSRAM size in bytes", Hello);
    RegisterCommand("send", "<channel 0..39> <dBm -24..18 step 3>, or off: BLE DTM TX",
                    radio::Send);
    RegisterCommand("receive", "<channel 0..39> <ms 10..10000>: BLE DTM RX packet count",
                    radio::Receive);
    RegisterCommand("traffic",
                    "<read|dma-read|dma-write> <pattern> [klines_per_s], or off: PSRAM bus load",
                    traffic::Command);
    RegisterCommand("drive", "[0..3]: get or set PSRAM MR0 drive strength (0=full; reboots)",
                    drive::Command);
    RegisterCommand("check", "Verify 12 MB of PSRAM read/write integrity at active drive strength",
                    drive::Check);

    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
