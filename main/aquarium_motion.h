#pragma once

#include <stdbool.h>

typedef enum
{
    AQUARIUM_ZERO_IDLE,
    AQUARIUM_ZERO_WAITING,
    AQUARIUM_ZERO_SET,
    AQUARIUM_ZERO_TIMEOUT,
} aquarium_zero_state_t;

typedef struct
{
    float gravity[3];
    float neutral[3];
    float previous[3];
    float impulse[3];
    float tilt_x;
    float tilt_y;
    float shake;
    float still_seconds;
    unsigned tick;
    unsigned acceleration_tap;
    unsigned audio_tap;
    unsigned first_tap;
    unsigned zero_frames;
    unsigned zero_stable_frames;
    aquarium_zero_state_t zero_state;
    bool ready;
} aquarium_motion_t;

void aquarium_motion_request_zero(aquarium_motion_t *motion);
bool aquarium_motion_update(aquarium_motion_t *motion, const int acceleration_mg[3], bool audio_peak);
