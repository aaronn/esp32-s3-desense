// One board sends Bluetooth test packets, the other counts them while its PSRAM is busy.
// desense.py drives both over USB. Everything can be typed by hand as well: try `help`.
#include <esp_console.h>
#include <esp_psram.h>

#include "answer.h"
#include "drive.h"
#include "radio.h"
#include "traffic.h"

namespace {

int Hello(int, char**) {
    OK("hello psram=%d", static_cast<int>(esp_psram_get_size()));
    return 0;
}

void Add(const char* name, const char* help, esp_console_cmd_func_t run) {
    esp_console_cmd_t command = {};
    command.command = name;
    command.help = help;
    command.func = run;
    ESP_ERROR_CHECK(esp_console_cmd_register(&command));
}

}  // namespace

extern "C" void app_main() {
    radio::Begin();

    esp_console_repl_t* repl = nullptr;
    esp_console_repl_config_t config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    config.prompt = "desense>";
    config.task_stack_size = 8 * 1024;
    const esp_console_dev_usb_serial_jtag_config_t port =
        ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&port, &config, &repl));
    Add("hello", "Is it up, and how large is its PSRAM?", Hello);
    Add("send", "<channel 0..39> <dBm -24..18>, or off: Bluetooth test packets", radio::Send);
    Add("receive", "<channel 0..39> <ms>: count them", radio::Receive);
    Add("traffic", "<read|dma-read|dma-write> <content> [thousand lines a second], or off",
        traffic::Command);
    Add("drive", "[0..3]: the PSRAM's output strength, 0 is full; restarts", drive::Command);
    Add("check", "Is the PSRAM still right at this strength?", drive::Check);
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
