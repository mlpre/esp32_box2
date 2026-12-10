idf_build_get_property(hardware_test BOX2_HARDWARE_TEST)

if(hardware_test)
    idf_component_register(
        SRCS "main.c" "hardware_test_screen.c" "hardware_test_utils.c"
        INCLUDE_DIRS "."
        PRIV_REQUIRES driver esp_event esp_netif esp_wifi nvs_flash spi_flash
    )
else()
    idf_component_register(
        SRCS "aquarium_app.c" "aquarium.c" "aquarium_motion.c" "aquarium_behavior.c"
        INCLUDE_DIRS "."
        PRIV_REQUIRES driver esp_timer nvs_flash
    )
endif()
