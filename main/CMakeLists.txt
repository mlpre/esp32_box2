if(CONFIG_BOX2_HARDWARE_TEST)
    set(box2_app_sources "main.c" "hardware_test_screen.c" "hardware_test_utils.c")
else()
    set(box2_app_sources
        "monitor_main.c"
        "monitor_wifi.c"
        "monitor_feed.c"
        "monitor_parse.c"
        "monitor_screen.c"
    )
    set(box2_embedded_files EMBED_TXTFILES "monitor_setup.html")
endif()

idf_component_register(
    SRCS ${box2_app_sources}
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver esp_event esp_netif esp_wifi esp_http_client esp_http_server
                  esp_timer mbedtls nvs_flash lwip esp_hw_support spi_flash
    ${box2_embedded_files}
)
