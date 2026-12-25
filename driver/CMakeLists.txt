idf_component_register(
    SRCS "box2_motion.c" "box2_board.c" "box2_lcd.c" "box2_audio.c"
    INCLUDE_DIRS "."
    REQUIRES esp_adc esp_driver_gpio esp_driver_i2c esp_driver_ledc esp_lcd esp_timer
    PRIV_REQUIRES esp_codec_dev esp_driver_i2s
)
