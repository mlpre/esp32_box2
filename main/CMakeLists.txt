idf_component_register(
    SRCS "main.c" "screen.c" "control.c" "usb.c" "wireless.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver esp_event esp_netif esp_wifi nvs_flash lwip
                  esp_timer esp_hw_support esp_system esp_driver_usb_serial_jtag
)
