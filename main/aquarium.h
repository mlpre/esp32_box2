#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "aquarium_motion.h"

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

typedef enum
{
    AQUARIUM_EXPLORE,
    AQUARIUM_FORAGE,
    AQUARIUM_HIDE,
    AQUARIUM_FOLLOW,
    AQUARIUM_GUARD,
    AQUARIUM_REST,
    AQUARIUM_INVESTIGATE,
    AQUARIUM_INSPECT_LIGHT,
    AQUARIUM_ACTION_COUNT,
} aquarium_action_t;

enum
{
    AQUARIUM_FOUND_SCRAP = 1 << 0,
    AQUARIUM_FOUND_REUNION = 1 << 1,
    AQUARIUM_FOUND_CLING = 1 << 2,
    AQUARIUM_FOUND_OCTOPUS = 1 << 3,
    AQUARIUM_FOUND_PEARL = 1 << 4,
    AQUARIUM_FOUND_KNOCK = 1 << 5,
    AQUARIUM_FOUND_JELLY = 1 << 6,
    AQUARIUM_FOUND_SHELL = 1 << 7,
};

typedef struct
{
    float hunger;
    float fatigue;
    float fear;
    float decision_in;
    float food_x;
    float food_y;
    float food_memory;
    float danger_x;
    float danger_y;
    float danger_memory;
    unsigned meals;
    aquarium_action_t action;
} aquarium_mind_t;

typedef struct
{
    float boldness;
    float curiosity;
    float social;
    float territory;
    int buddy;
} aquarium_personality_t;

typedef struct
{
    int8_t food_x[AQUARIUM_FISH_COUNT];
    uint8_t food_y[AQUARIUM_FISH_COUNT];
    uint8_t preference_mask;
    uint8_t findings;
    uint8_t favorite;
    uint8_t reef_style;
    uint8_t reef_x;
} aquarium_save_t;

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
    aquarium_mind_t minds[AQUARIUM_FISH_COUNT];
    aquarium_drifter_t jellyfish;
    aquarium_drifter_t seahorse;
    aquarium_crab_t crab;
    aquarium_motion_t motion;
    aquarium_save_t save;
    float current_x;
    float current_y;
    float agitation;
    float phase;
    float knock_ripple;
    float lure_seconds;
    float octopus;
    float ink;
    float pearl_x;
    float pearl_y;
    float pearl_glow;
    float pearl_delay;
    uint32_t random_seed;
    aquarium_lighting_t lighting;
    uint8_t held_keys;
    uint8_t last_key_sample;
    uint8_t q_frames;
    uint8_t q_click_wait;
    uint8_t page;
    bool key_sample_valid;
    bool observing;
    bool pump_on;
    bool clinging;
    bool pair_separated;
    bool pearl_active;
} aquarium_t;

void aquarium_init(aquarium_t *tank, uint16_t *background);
void aquarium_restore(aquarium_t *tank, const aquarium_save_t *save);
bool aquarium_feed(aquarium_t *tank);
uint8_t aquarium_handle_keys(aquarium_t *tank, uint8_t down, bool valid);
void aquarium_update(aquarium_t *tank, const int acceleration_mg[3], bool audio_peak);
void aquarium_draw(const aquarium_t *tank, const uint16_t *background, uint16_t *frame);

extern const aquarium_personality_t aquarium_personalities[AQUARIUM_FISH_COUNT];
void aquarium_mind_update(aquarium_t *tank, unsigned fish, bool food_visible, bool light_visible,
                          bool neighbor_feeding, bool neighbor_near, bool startled);
void aquarium_mind_eat(aquarium_t *tank, unsigned fish, float x, float y);
