#pragma once

#include <stdbool.h>
#include <stdint.h>

enum
{
    AQUARIUM_FRAME_MS = 25,
    AQUARIUM_FISH_COUNT = 6,
    AQUARIUM_FOOD_CAPACITY = 18,
    AQUARIUM_BUBBLE_COUNT = 33,
};

enum
{
    AQUARIUM_KEY_Q = 1 << 0,
    AQUARIUM_KEY_L = 1 << 1,
    AQUARIUM_KEY_M = 1 << 2,
    AQUARIUM_KEY_R = 1 << 3,
};

typedef enum
{
    AQUARIUM_DAY,
    AQUARIUM_DUSK,
    AQUARIUM_NIGHT,
    AQUARIUM_LIGHTING_COUNT,
} aquarium_lighting_t;

typedef struct
{
    float x;
    float y;
    float vx;
    float vy;
    float heading;
    float tail_phase;
    int direction;
} aquarium_fish_t;

typedef struct
{
    float x;
    float y;
    float vx;
    float life;
} aquarium_food_t;

typedef struct
{
    float x;
    float y;
} aquarium_bubble_t;

typedef struct
{
    float x;
    float y;
    float vx;
    float vy;
} aquarium_drifter_t;

typedef struct
{
    float x;
    float step;
    float nibble;
    int direction;
} aquarium_crab_t;

typedef struct
{
    aquarium_fish_t fish[AQUARIUM_FISH_COUNT];
    aquarium_food_t food[AQUARIUM_FOOD_CAPACITY];
    aquarium_bubble_t bubbles[AQUARIUM_BUBBLE_COUNT];
    aquarium_drifter_t jellyfish;
    aquarium_drifter_t seahorse;
    aquarium_crab_t crab;
    float gravity[3];
    float current_x;
    float current_y;
    float agitation;
    float phase;
    uint32_t random_seed;
    aquarium_lighting_t lighting;
    uint8_t held_keys;
    uint8_t last_key_sample;
    bool key_sample_valid;
    bool help_open;
    bool pump_on;
    bool has_gravity;
} aquarium_t;

void aquarium_init(aquarium_t *tank, uint16_t *background);
bool aquarium_feed(aquarium_t *tank);
uint8_t aquarium_handle_keys(aquarium_t *tank, uint8_t down, bool valid);
void aquarium_update(aquarium_t *tank, const int acceleration_mg[3]);
void aquarium_draw(const aquarium_t *tank, const uint16_t *background, uint16_t *frame);
