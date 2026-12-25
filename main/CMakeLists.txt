idf_component_register(
    SRCS "main.c" "screen.c" "control.c" "usb.c" "usb_audio.c" "wireless.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver esp_event esp_netif esp_wifi nvs_flash lwip
                  esp_timer esp_hw_support esp_system esp_driver_usb_serial_jtag
)

# esp_tinyusb has no audio Kconfig switch. Use the same class settings in
# TinyUSB, esp_tinyusb (including its default PID) and the application.
idf_component_get_property(tinyusb_lib espressif__tinyusb COMPONENT_LIB)
target_compile_definitions(${tinyusb_lib} PUBLIC
    CFG_TUD_AUDIO=1
    CFG_TUD_AUDIO_ENABLE_EP_IN=1
    CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX=98
    CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ=960
    CFG_TUD_AUDIO_ENABLE_EP_OUT=1
    CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX=196
    CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ=3072
)
