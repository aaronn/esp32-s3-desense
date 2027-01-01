idf_component_register(
    SRCS "main.cc" "drive.cc" "radio.cc" "traffic.cc"
    PRIV_REQUIRES bt console esp_driver_dma esp_driver_usb_serial_jtag esp_mm esp_psram esp_rom esp_timer)

# Intercept PSRAM MR0 writes before timing calibration (see drive.cc).
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_rom_opiflash_exec_cmd")
