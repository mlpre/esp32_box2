#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

enum
{
    KEY_Q = 1,
    KEY_L = 2,
    KEY_M = 4,
    KEY_R = 8
};
typedef struct
{
    uint16_t raw;
    uint8_t keys;
    int mv, percent;
    bool charging;
} board_state_t;

esp_err_t box2_board_init(void);
esp_err_t board_poll(board_state_t *state);
esp_err_t board_speaker_enable(bool enable);
void board_power_off(void);
void board_check_wake(void);
