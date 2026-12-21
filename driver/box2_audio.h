#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define BOX2_AUDIO_SAMPLE_RATE 48000

// Call from a single capture task after box2_board_init(). Start and stop use I2C.
esp_err_t box2_audio_start(void);
// ESP_OK means all sample_count signed 16-bit mono samples have been read.
esp_err_t box2_audio_read(int16_t *samples, size_t sample_count);
void box2_audio_stop(void);
