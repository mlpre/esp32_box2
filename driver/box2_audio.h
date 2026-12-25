#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define BOX2_AUDIO_SAMPLE_RATE 48000

// After box2_board_init(), use one task per stream. The two streams may run
// concurrently. Start/stop use I2C and must run outside USB callbacks.
esp_err_t box2_audio_start(void);
// ESP_OK means all sample_count signed 16-bit mono samples have been read.
esp_err_t box2_audio_read(int16_t *samples, size_t sample_count);
void box2_audio_stop(void);

esp_err_t box2_audio_play_start(void);
// Write sample_count signed 16-bit mono samples to the onboard speaker.
esp_err_t box2_audio_write(const int16_t *mono, size_t sample_count);
void box2_audio_play_stop(void);
