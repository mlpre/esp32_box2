#pragma once
#include <stdbool.h>
#include "esp_err.h"

// Call after box2_board_init(). Reinitialization resets the motion baseline.
esp_err_t box2_motion_init(void);

// Poll from the main task about every 40 ms. The first sample establishes gravity.
esp_err_t box2_motion_poll(bool *moving);
