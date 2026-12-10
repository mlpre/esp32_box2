#include "aquarium.h"
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "box2_config.h"
#include "box2_font5x7.h"

#define WIDTH BOX2_LCD_WIDTH
#define HEIGHT BOX2_LCD_HEIGHT

// The LCD writes the high byte of each RGB565 pixel first.
#define WATER_COLOR(r, g, b) \
    ((uint16_t)(((r) & 0xF8) | (((g) & 0xE0) >> 5) | \
                (((g) & 0x1C) << 11) | (((b) & 0xF8) << 5)))

static const float tau = 6.2831853f;
static const float frame_seconds = AQUARIUM_FRAME_MS / 1000.0f;
static const float food_lifetime = 11.0f;

enum
{
    AMBIENT_BUBBLES = 15,
    PUMP_X = 119,
    PUMP_Y = 284,
    REEF_Y = 231,
    SPARE_SHELL_X = 151,
    LURE_X = 119,
    LURE_Y = 115,
    JOURNAL_PAGE = AQUARIUM_FISH_COUNT,
    LAYOUT_PAGE,
    OBSERVATION_PAGES,
    Q_LONG_PRESS_FRAMES = 22,
    Q_DOUBLE_CLICK_FRAMES = 11,
};

typedef enum
{
    WANDER,
    CRUISE,
    SCHOOL,
    SHELTER,
} fish_route_t;

typedef enum
{
    STRIPED,
    CLOWNFISH,
    BLUE_TANG,
} fish_pattern_t;

typedef struct
{
    int x;
    int y;
} point_t;

typedef struct
{
    int home_x;
    int home_y;
    int radius;
    int direction;
    fish_route_t route;
    fish_pattern_t pattern;
    uint16_t body;
    uint16_t shadow;
    uint16_t highlight;
    uint16_t fin;
    uint16_t stripe;
} fish_style_t;

static const fish_style_t styles[AQUARIUM_FISH_COUNT] = {
    {66, 83, 23, 1, WANDER, CLOWNFISH, WATER_COLOR(251, 127, 38), WATER_COLOR(72, 44, 57),
     WATER_COLOR(255, 175, 75), WATER_COLOR(225, 94, 36), WATER_COLOR(255, 243, 218)},
    {151, 116, 26, -1, CRUISE, STRIPED, WATER_COLOR(244, 119, 114), WATER_COLOR(161, 56, 89),
     WATER_COLOR(255, 181, 145), WATER_COLOR(223, 83, 112), WATER_COLOR(255, 212, 170)},
    {88, 155, 17, -1, WANDER, BLUE_TANG, WATER_COLOR(76, 150, 255), WATER_COLOR(27, 57, 136),
     WATER_COLOR(153, 211, 255), WATER_COLOR(253, 213, 71), WATER_COLOR(19, 48, 105)},
    {149, 183, 14, 1, SCHOOL, STRIPED, WATER_COLOR(255, 210, 92), WATER_COLOR(175, 112, 37),
     WATER_COLOR(255, 245, 154), WATER_COLOR(229, 170, 52), WATER_COLOR(255, 225, 140)},
    {86, 211, 24, 1, SHELTER, STRIPED, WATER_COLOR(83, 217, 201), WATER_COLOR(37, 134, 152),
     WATER_COLOR(156, 245, 212), WATER_COLOR(65, 178, 188), WATER_COLOR(188, 243, 213)},
    {173, 205, 12, 1, SCHOOL, STRIPED, WATER_COLOR(246, 157, 121), WATER_COLOR(166, 77, 80),
     WATER_COLOR(255, 220, 161), WATER_COLOR(208, 104, 91), WATER_COLOR(255, 199, 145)},
};

static float clampf(float value, float low, float high)
{
    return fminf(high, fmaxf(low, value));
}

static void span(uint16_t *frame, int x, int y, int end_x, uint16_t color)
{
    if (y < 0 || y >= HEIGHT || end_x < 0 || x >= WIDTH)
    {
        return;
    }
    x = x < 0 ? 0 : x;
    end_x = end_x < WIDTH ? end_x : WIDTH - 1;
    for (int col = x; col <= end_x; ++col)
    {
        frame[y * WIDTH + col] = color;
    }
}

static void ellipse(uint16_t *frame, int x, int y, int rx, int ry, uint16_t color)
{
    int half_width = rx;
    const int rx_sq = rx * rx;
    const int ry_sq = ry * ry;
    for (int row = 0; row <= ry; ++row)
    {
        while (half_width > 0 && half_width * half_width * ry_sq + row * row * rx_sq > rx_sq * ry_sq)
        {
            --half_width;
        }
        span(frame, x - half_width, y + row, x + half_width, color);
        if (row != 0)
        {
            span(frame, x - half_width, y - row, x + half_width, color);
        }
    }
}

static void sort_by_height(point_t *a, point_t *b)
{
    if (a->y > b->y)
    {
        point_t swap = *a;
        *a = *b;
        *b = swap;
    }
}

static int edge_x(point_t a, point_t b, int y)
{
    return a.y == b.y ? a.x : a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y);
}

static void triangle(uint16_t *frame, point_t a, point_t b, point_t c, uint16_t color)
{
    sort_by_height(&a, &b);
    sort_by_height(&b, &c);
    sort_by_height(&a, &b);
    for (int y = a.y; y <= c.y; ++y)
    {
        int x1 = edge_x(a, c, y);
        int x2 = y < b.y ? edge_x(a, b, y) : edge_x(b, c, y);
        span(frame, x1 < x2 ? x1 : x2, y, x1 < x2 ? x2 : x1, color);
    }
}

static void line(uint16_t *frame, point_t a, point_t b, int thickness, uint16_t color)
{
    const int dx = b.x - a.x;
    const int dy = b.y - a.y;
    const int steps = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    span(frame, a.x, a.y, a.x + thickness - 1, color);
    for (int i = 1; i <= steps; ++i)
    {
        const int x = a.x + dx * i / steps;
        span(frame, x, a.y + dy * i / steps, x + thickness - 1, color);
    }
}

static bool reef_blocks(const aquarium_t *tank, float from_x, float from_y, float to_x, float to_y)
{
    // The reef has a 22-by-14 pixel collision ellipse regardless of its decoration.
    const float x = (from_x - tank->save.reef_x) / 22.0f;
    const float y = (from_y - REEF_Y) / 14.0f;
    const float dx = (to_x - from_x) / 22.0f;
    const float dy = (to_y - from_y) / 14.0f;
    const float length_squared = dx * dx + dy * dy;
    const float fraction = length_squared > .01f ? clampf((-x * dx - y * dy) / length_squared, 0, 1) : 0;
    const float near_x = x + dx * fraction;
    const float near_y = y + dy * fraction;
    return near_x * near_x + near_y * near_y < 1.0f;
}

static uint32_t next_random(uint32_t *seed)
{
    *seed = *seed * 1664525U + 1013904223U;
    return *seed >> 8;
}

static void plant(uint16_t *frame, int x, int y, int height, int bend, uint16_t stem, uint16_t leaf)
{
    for (int row = 0; row <= height; ++row)
    {
        const int center = x + bend * row * row / (height * height);
        span(frame, center - 1, y - row, center + 1, stem);
        if (row > 8 && row % 10 == 0)
        {
            const int side = row % 20 ? -1 : 1;
            const int reach = 5 + (height - row) / 5;
            triangle(frame, (point_t){center, y - row + 2},
                     (point_t){center + side * reach, y - row - 7},
                     (point_t){center + side * (reach - 2), y - row}, leaf);
        }
    }
}

static void draw_background(uint16_t *background)
{
    const int floor_y = 284;
    for (int y = 0; y < HEIGHT; ++y)
    {
        for (int x = 0; x < WIDTH; ++x)
        {
            // Ordered dithering softens the gradient on a 16-bit screen.
            const int dither = ((x & 1) * 2 + (y & 1)) * 2;
            const int dim = y < floor_y ? y : floor_y;
            const int beam = ((x + y / 3) % 61) < 15 + y / 25 ? (floor_y - dim) / 22 : 0;
            background[y * WIDTH + x] = WATER_COLOR(6 + beam + dither,
                                                     109 - dim / 3 + beam + dither,
                                                     147 - dim / 3 + beam + dither);
        }
    }

    uint32_t seed = 4103;
    for (int i = 0; i < 90; ++i)
    {
        const int x = (int)(next_random(&seed) % WIDTH);
        const int y = 34 + (int)(next_random(&seed) % 245);
        span(background, x, y, x + (i % 7 == 0), WATER_COLOR(40, 112, 137));
    }

    const uint16_t distant_plant = WATER_COLOR(26, 77, 99);
    for (int x = 7; x < WIDTH; x += 21)
    {
        int height = 17 + (int)(next_random(&seed) % 34);
        int bend = (int)(next_random(&seed) % 23) - 11;
        plant(background, x, floor_y + 7, height, bend, distant_plant, distant_plant);
    }

    ellipse(background, 29, 319, 112, 37, WATER_COLOR(20, 64, 77));
    ellipse(background, 200, 321, 146, 40, WATER_COLOR(22, 69, 82));
    ellipse(background, 112, 331, 139, 34, WATER_COLOR(27, 77, 88));
    for (int i = 0; i < 52; ++i)
    {
        const int x = (int)(next_random(&seed) % WIDTH);
        const int y = floor_y + 14 + (int)(next_random(&seed) % (HEIGHT - floor_y - 14));
        const int radius = 1 + (int)(next_random(&seed) % 7);
        ellipse(background, x, y, radius, 1 + radius / 3, WATER_COLOR(13, 47, 66));
        span(background, x - radius / 2, y - 1, x + radius / 2, WATER_COLOR(46, 94, 103));
    }

    ellipse(background, 20, 298, 31, 11, WATER_COLOR(17, 52, 68));
    ellipse(background, 14, 293, 17, 9, WATER_COLOR(51, 87, 102));
    ellipse(background, 29, 295, 15, 7, WATER_COLOR(38, 74, 93));
    ellipse(background, 204, 302, 31, 10, WATER_COLOR(15, 54, 74));
    ellipse(background, 198, 296, 23, 11, WATER_COLOR(54, 94, 110));
    ellipse(background, 215, 299, 16, 7, WATER_COLOR(38, 78, 96));
}

static float bubble_origin(size_t index)
{
    if (index >= AMBIENT_BUBBLES)
    {
        return (float)(PUMP_X - 10 + (int)(index * 7 % 21));
    }
    return (float)((index % 3) * 85 + 33 + index * 31 % 23) - 11.0f;
}

void aquarium_init(aquarium_t *tank, uint16_t *background)
{
    *tank = (aquarium_t){.jellyfish = {.x = 174, .y = 54}, .seahorse = {.x = 196, .y = 246},
                         .crab = {.x = 100, .direction = 1}, .random_seed = 9817,
                         .save = {.favorite = UINT8_MAX, .reef_x = 119}};
    for (size_t i = 0; i < AQUARIUM_FISH_COUNT; ++i)
    {
        tank->fish[i] = (aquarium_fish_t){.x = (float)styles[i].home_x, .y = (float)styles[i].home_y,
                                          .direction = styles[i].direction,
                                          .heading = (float)styles[i].direction,
                                          .tail_phase = (float)i};
        tank->minds[i].hunger = .76f - (float)i * .042f;
        tank->minds[i].decision_in = (float)i * .04f;
    }
    for (size_t i = 0; i < AMBIENT_BUBBLES; ++i)
    {
        tank->bubbles[i] = (aquarium_bubble_t){bubble_origin(i), 39.0f + (float)(i * 16)};
    }
    draw_background(background);
}

void aquarium_restore(aquarium_t *tank, const aquarium_save_t *save)
{
    tank->save = *save;
    tank->save.favorite = save->favorite < AQUARIUM_FISH_COUNT ? save->favorite : UINT8_MAX;
    tank->save.reef_style = save->reef_style % 3;
    tank->save.reef_x = (uint8_t)clampf(save->reef_x, 79, 161);
    for (size_t i = 0; i < AQUARIUM_FISH_COUNT; ++i)
    {
        if (save->preference_mask & (1U << i))
        {
            tank->minds[i].food_x = save->food_x[i] + 120.0f;
            tank->minds[i].food_y = save->food_y[i] * 2.0f;
            tank->minds[i].food_memory = .50f;
        }
    }
}

bool aquarium_feed(aquarium_t *tank)
{
    const int center = 95 + (int)(next_random(&tank->random_seed) % 51);
    int dropped = 0;
    for (size_t i = 0; i < AQUARIUM_FOOD_CAPACITY && dropped < 6; ++i)
    {
        if (tank->food[i].life > 0)
        {
            continue;
        }
        const int jitter = (int)(next_random(&tank->random_seed) % 9) - 4;
        tank->food[i] = (aquarium_food_t){.x = (float)(center - 30 + dropped * 12 + jitter),
                                          .y = 23.0f + (float)(dropped % 3 * 5),
                                          .vx = (float)jitter, .life = food_lifetime};
        ++dropped;
    }
    return dropped != 0;
}

uint8_t aquarium_handle_keys(aquarium_t *tank, uint8_t down, bool valid)
{
    if (!valid || !tank->key_sample_valid)
    {
        tank->key_sample_valid = valid;
        tank->last_key_sample = down;
        return 0;
    }

    // Each key needs two consecutive matching samples before it changes state.
    const uint8_t stable = (uint8_t)~(down ^ tank->last_key_sample);
    const uint8_t previous = tank->held_keys;
    uint8_t pressed = down & stable & (uint8_t)~(previous | AQUARIUM_KEY_Q);
    tank->held_keys = (tank->held_keys & (uint8_t)~stable) | (down & stable);
    tank->last_key_sample = down;

    if (tank->held_keys & AQUARIUM_KEY_Q)
    {
        if (tank->q_frames < Q_LONG_PRESS_FRAMES && ++tank->q_frames == Q_LONG_PRESS_FRAMES && !tank->observing)
        {
            tank->q_click_wait = 0;
            tank->observing = true;
            tank->page = tank->save.favorite < AQUARIUM_FISH_COUNT ? tank->save.favorite : 0;
            pressed |= AQUARIUM_KEY_Q;
        }
    }
    else if (previous & AQUARIUM_KEY_Q)
    {
        if (tank->q_frames < Q_LONG_PRESS_FRAMES)
        {
            if (tank->observing)
            {
                tank->observing = false;
                pressed |= AQUARIUM_KEY_Q;
            }
            else if (tank->q_click_wait != 0)
            {
                tank->q_click_wait = 0;
                aquarium_motion_request_zero(&tank->motion);
                pressed |= AQUARIUM_KEY_Q;
            }
            else
            {
                tank->q_click_wait = Q_DOUBLE_CLICK_FRAMES;
            }
        }
        tank->q_frames = 0;
    }
    else if (!(down & AQUARIUM_KEY_Q) && tank->q_click_wait != 0 && --tank->q_click_wait == 0)
    {
        tank->lure_seconds = tank->lure_seconds > 0 ? 0.0f : 8.0f;
        pressed |= AQUARIUM_KEY_Q;
    }
    if (tank->observing)
    {
        if (pressed & AQUARIUM_KEY_L)
        {
            tank->page = (tank->page + OBSERVATION_PAGES - 1) % OBSERVATION_PAGES;
        }
        if (pressed & AQUARIUM_KEY_R)
        {
            tank->page = (tank->page + 1) % OBSERVATION_PAGES;
        }
        if (pressed & AQUARIUM_KEY_M)
        {
            if (tank->page < AQUARIUM_FISH_COUNT)
            {
                tank->save.favorite = tank->page;
            }
            else if (tank->page == LAYOUT_PAGE)
            {
                tank->save.reef_style = (tank->save.reef_style + 1) % 3;
            }
        }
        return pressed;
    }
    if (pressed & AQUARIUM_KEY_L)
    {
        tank->lighting = (tank->lighting + 1) % AQUARIUM_LIGHTING_COUNT;
    }
    if ((pressed & AQUARIUM_KEY_M) && !aquarium_feed(tank))
    {
        pressed &= (uint8_t)~AQUARIUM_KEY_M;
    }
    if (pressed & AQUARIUM_KEY_R)
    {
        tank->pump_on = !tank->pump_on;
        if (tank->pump_on)
        {
            for (size_t i = AMBIENT_BUBBLES; i < AQUARIUM_BUBBLE_COUNT; ++i)
            {
                if (tank->bubbles[i].y == 0)
                {
                    tank->bubbles[i] = (aquarium_bubble_t){bubble_origin(i),
                                                         PUMP_Y + (float)(i - AMBIENT_BUBBLES) * 10.0f};
                }
            }
        }
    }
    return pressed;
}

static void drift(float *position, float *speed, float target, float pull, float force, float low, float high)
{
    *speed += (force + (target - *position) * pull - *speed * 3.0f) * frame_seconds;
    *position += *speed * frame_seconds;
    if (*position < low || *position > high)
    {
        *position = clampf(*position, low, high);
        *speed *= -0.35f;
    }
}

static void flow_at(const aquarium_t *tank, float x, float y, float *vx, float *vy)
{
    // The floor carries the return flow. Pump lift is strongest near the bubble column.
    const float depth = clampf((y - 170.0f) / 106.0f, 0, 1);
    const float lift = tank->pump_on ? fmaxf(0.0f, 21.0f - fabsf(x - PUMP_X) * .62f) : 0.0f;
    *vx = tank->current_x * (1.0f - 1.55f * depth);
    *vy = tank->current_y * (1.0f - .64f * depth) - lift;
}

static void update_water(aquarium_t *tank)
{
    const float *motion = tank->motion.impulse;
    const float slosh = tank->agitation * 26.0f * sinf(tank->phase * 5.0f);
    const float tilt_x = tank->observing && tank->page == LAYOUT_PAGE ? 0.0f : tank->motion.tilt_x;
    tank->current_x += (-motion[0] * 0.30f + tilt_x * 75.0f + slosh - tank->current_x) * 0.17f;
    tank->current_y += (motion[1] * 0.25f + tank->motion.tilt_y * 44.0f + slosh * 0.35f - tank->current_y) * 0.17f;

    for (size_t i = 0; i < AQUARIUM_BUBBLE_COUNT; ++i)
    {
        aquarium_bubble_t *bubble = &tank->bubbles[i];
        const bool from_pump = i >= AMBIENT_BUBBLES;
        if (from_pump && !tank->pump_on && (bubble->y > PUMP_Y || bubble->y == 0))
        {
            bubble->y = 0;
            continue;
        }
        const float origin = bubble_origin(i) + 5.0f * sinf(tank->phase * 3.0f + i);
        float vx, vy;
        flow_at(tank, bubble->x, bubble->y, &vx, &vy);
        const float velocity = vx * 0.85f + (origin - bubble->x) * 1.15f;
        bubble->x = clampf(bubble->x + velocity * frame_seconds, 5, WIDTH - 6);
        const float base_rise = from_pump ? 39.0f : 21.0f;
        const float rise = clampf(base_rise + (float)(i % 5) * 3.5f - vy * 0.43f, 9, 72);
        bubble->y -= rise * frame_seconds;
        if (bubble->y < 24)
        {
            bubble->x = bubble_origin(i);
            bubble->y = from_pump ? (tank->pump_on ? (float)PUMP_Y : 0.0f) : 278.0f;
        }
    }
}

static float food_sink_speed(const aquarium_t *tank, float x, float y)
{
    float vx, vy;
    flow_at(tank, x, y, &vx, &vy);
    return clampf(25.0f + vy * .80f, -15, 68);
}

static void update_food(aquarium_t *tank)
{
    for (size_t i = 0; i < AQUARIUM_FOOD_CAPACITY; ++i)
    {
        aquarium_food_t *food = &tank->food[i];
        if (food->life <= 0)
        {
            continue;
        }
        food->life -= frame_seconds;
        float vx, vy;
        flow_at(tank, food->x, food->y, &vx, &vy);
        food->vx += (vx - food->vx) * 0.22f;
        const float x = clampf(food->x + food->vx * frame_seconds, 8, WIDTH - 9);
        const float y = clampf(food->y + clampf(25.0f + vy * .80f, -15, 68) * frame_seconds, 21, 278);
        if (reef_blocks(tank, x, y, x, y))
        {
            const float side = food->x < tank->save.reef_x ? -1.0f : 1.0f;
            food->x += side * (6.0f + fabsf(food->vx)) * frame_seconds;
        }
        else
        {
            food->x = x;
            food->y = y;
        }
    }
}

static aquarium_food_t *nearest_food(aquarium_t *tank, const aquarium_fish_t *fish)
{
    aquarium_food_t *closest = NULL;
    float best_distance = INFINITY;
    for (size_t i = 0; i < AQUARIUM_FOOD_CAPACITY; ++i)
    {
        aquarium_food_t *food = &tank->food[i];
        if (food->life <= 0)
        {
            continue;
        }
        const float dx = food->x - fish->x;
        const float dy = food->y - fish->y;
        const float distance = dx * dx + dy * dy;
        const float notice_range = fminf(154.0f, 55.0f + (food_lifetime - food->life) * 37.0f);
        if (distance < notice_range * notice_range && distance < best_distance &&
            !reef_blocks(tank, fish->x, fish->y, food->x, food->y))
        {
            closest = food;
            best_distance = distance;
        }
    }
    return closest;
}

static void swim_target(const fish_style_t *style, float tank_phase, float fish_phase, float *x, float *y)
{
    float offset_x = 15.0f * sinf(fish_phase);
    float offset_y = 6.0f * sinf(fish_phase * 2.0f);
    switch (style->route)
    {
    case CRUISE:
        offset_x = 35.0f * sinf(tank_phase + 0.7f);
        offset_y = 22.0f * cosf(tank_phase + 0.7f);
        break;
    case SCHOOL:
        offset_x = 23.0f * sinf(tank_phase * 2.0f + 1.2f);
        offset_y = 9.0f * cosf(tank_phase * 2.0f + 1.2f);
        break;
    case SHELTER: {
        const float approach = (1.0f + sinf(tank_phase - 1.2f)) * 0.5f;
        const float hiding = approach * approach * approach;
        offset_x -= 33.0f * hiding;
        offset_y += 55.0f * hiding;
        break;
    }
    case WANDER:
        break;
    }
    *x = style->home_x + offset_x;
    *y = style->home_y + offset_y;
}

static void update_reef_animals(aquarium_t *tank)
{
    aquarium_drifter_t *jelly = &tank->jellyfish;
    const float phase = tank->phase;
    float vx, vy;
    flow_at(tank, jelly->x, jelly->y, &vx, &vy);
    drift(&jelly->x, &jelly->vx, 173.0f + 20.0f * sinf(phase), 2.5f, vx * 1.95f, 95, 214);
    drift(&jelly->y, &jelly->vy, 54.0f - 9.0f * cosf(phase * 2.0f), 3.0f,
          vy * 1.65f, 33, 86);
    if (tank->pump_on && fabsf(jelly->x - PUMP_X) < 21 && jelly->y < 50)
    {
        tank->save.findings |= AQUARIUM_FOUND_JELLY;
    }

    aquarium_drifter_t *horse = &tank->seahorse;
    flow_at(tank, horse->x, horse->y, &vx, &vy);
    const float flow = fabsf(vx) + fabsf(vy);
    tank->clinging = tank->clinging ? flow > 19.0f || tank->agitation > .26f :
                                     flow > 31.0f || tank->agitation > .43f;
    const float target_x = tank->clinging ? 208.0f : 194.0f + 10.0f * sinf(phase + 1.6f);
    const float target_y = tank->clinging ? 250.0f : 243.0f + 10.0f * sinf(phase * 2.0f + 2.5f);
    const float pull = tank->clinging ? 12.0f : 4.0f;
    const float grip = tank->clinging ? .15f : 1.0f;
    drift(&horse->x, &horse->vx, target_x, pull, vx * grip, 150, 213);
    drift(&horse->y, &horse->vy, target_y, pull, vy * grip, 215, 265);
    if (tank->clinging && fabsf(horse->x - target_x) + fabsf(horse->y - target_y) < 8)
    {
        tank->save.findings |= AQUARIUM_FOUND_CLING;
    }

    aquarium_crab_t *crab = &tank->crab;
    crab->nibble = fmaxf(0.0f, crab->nibble - frame_seconds);
    if (tank->agitation > 0.72f)
    {
        return;
    }
    float target = 114.0f + 51.0f * sinf(phase - 0.3f);
    float closest = 52.0f;
    aquarium_food_t *scrap = NULL;
    for (size_t i = 0; i < AQUARIUM_FOOD_CAPACITY; ++i)
    {
        aquarium_food_t *food = &tank->food[i];
        const float distance = fabsf(crab->x - food->x);
        if (food->life > 0 && food->y >= 270 && distance < closest)
        {
            closest = distance;
            scrap = food;
        }
    }
    if (scrap)
    {
        target = scrap->x;
        if (closest <= 15 && scrap->y >= 276)
        {
            crab->direction = scrap->x < crab->x ? -1 : 1;
            scrap->life = 0;
            crab->nibble = 0.6f;
            tank->save.findings |= AQUARIUM_FOUND_SCRAP;
        }
    }
    else if (!(tank->save.findings & AQUARIUM_FOUND_SHELL) && tank->motion.still_seconds > 4)
    {
        target = (float)SPARE_SHELL_X;
        if (fabsf(crab->x - target) < 8)
        {
            tank->save.findings |= AQUARIUM_FOUND_SHELL;
            crab->nibble = .75f;
        }
    }
    const float speed = clampf((target - crab->x) * 1.3f, -26, 26);
    if (fabsf(speed) > 2.0f && crab->nibble == 0)
    {
        crab->direction = speed < 0 ? -1 : 1;
        crab->x = clampf(crab->x + speed * frame_seconds, 26, WIDTH - 27);
        crab->step += fabsf(speed) * 0.18f * frame_seconds;
        if (crab->step >= tau)
        {
            crab->step -= tau;
        }
    }
}

static void update_events(aquarium_t *tank)
{
    tank->knock_ripple = fmaxf(0, tank->knock_ripple - frame_seconds);
    tank->lure_seconds = fmaxf(0, tank->lure_seconds - frame_seconds);
    tank->ink = fmaxf(0, tank->ink - frame_seconds);
    tank->pearl_glow = fmaxf(0, tank->pearl_glow - frame_seconds);
    tank->pearl_delay = fmaxf(0, tank->pearl_delay - frame_seconds);
    if (tank->motion.shake > .40f && tank->octopus > .44f)
    {
        tank->ink = .9f;
        tank->octopus = .35f;
    }
    const bool quiet_night = tank->lighting == AQUARIUM_NIGHT && !tank->pump_on && tank->motion.still_seconds > 7;
    tank->octopus = clampf(tank->octopus + frame_seconds * (quiet_night ? .54f : -1.85f), 0, 1);
    if (tank->octopus >= .92f)
    {
        tank->save.findings |= AQUARIUM_FOUND_OCTOPUS;
    }

    if (!tank->pearl_active && tank->pearl_delay == 0 && tank->motion.still_seconds > 3)
    {
        tank->pearl_active = true;
        tank->pearl_x = PUMP_X;
        tank->pearl_y = 278;
    }
    if (tank->pearl_active)
    {
        float vx, vy;
        flow_at(tank, tank->pearl_x, tank->pearl_y, &vx, &vy);
        const float lift = tank->pump_on ? fmaxf(0.0f, 35.0f - fabsf(tank->pearl_x - PUMP_X) * 1.15f) : 0;
        tank->pearl_x = clampf(tank->pearl_x + vx * frame_seconds, 24, WIDTH - 25);
        const float surface = tank->pump_on ? 194.0f : 28.0f;
        tank->pearl_y = clampf(tank->pearl_y + (14.0f + vy - lift) * frame_seconds, surface, 278);
        if (fabsf(tank->pearl_x - 176) < 13 && fabsf(tank->pearl_y - 212) < 17)
        {
            tank->pearl_active = false;
            tank->pearl_glow = 1.8f;
            tank->pearl_delay = 6.0f;
            tank->save.findings |= AQUARIUM_FOUND_PEARL;
        }
        else if (tank->pearl_y >= 277 && fabsf(tank->pearl_x - PUMP_X) > 32)
        {
            tank->pearl_active = false;
            tank->pearl_delay = 4.5f;
        }
    }
    if (tank->observing && tank->page == LAYOUT_PAGE)
    {
        const int shift = (int)lroundf(tank->motion.tilt_x * 2.0f);
        tank->save.reef_x = (uint8_t)clampf((float)(tank->save.reef_x + shift), 79, 161);
    }
}

static void update_fish(aquarium_t *tank, unsigned i, bool startled)
{
    aquarium_fish_t *fish = &tank->fish[i];
    aquarium_mind_t *mind = &tank->minds[i];
    const fish_style_t *style = &styles[i];
    const aquarium_personality_t *personality = &aquarium_personalities[i];
    const float phase = tank->phase + i * 1.73f;
    aquarium_food_t *food = nearest_food(tank, fish);
    const aquarium_fish_t *neighbor = NULL;
    float neighbor_distance = 90.0f * 90.0f;
    bool neighbor_feeding = false;
    for (unsigned j = 0; j < AQUARIUM_FISH_COUNT; ++j)
    {
        if (i == j)
        {
            continue;
        }
        const float dx = tank->fish[j].x - fish->x;
        const float dy = tank->fish[j].y - fish->y;
        const float distance = dx * dx + dy * dy;
        neighbor_feeding |= distance < 94.0f * 94.0f && tank->minds[j].action == AQUARIUM_FORAGE;
        if (distance < neighbor_distance && !reef_blocks(tank, fish->x, fish->y, tank->fish[j].x, tank->fish[j].y))
        {
            neighbor = &tank->fish[j];
            neighbor_distance = distance;
        }
    }
    const aquarium_fish_t *buddy = personality->buddy >= 0 ? &tank->fish[personality->buddy] : neighbor;
    const bool light_visible = tank->lure_seconds > .35f &&
                               fabsf(fish->x - LURE_X) + fabsf(fish->y - LURE_Y) < 125.0f &&
                               !reef_blocks(tank, fish->x, fish->y, LURE_X, LURE_Y);
    aquarium_mind_update(tank, i, food != NULL, light_visible, neighbor_feeding, buddy != NULL, startled);

    float target_x, target_y;
    float pull = 5.0f;
    swim_target(style, tank->phase, phase, &target_x, &target_y);
    if (mind->food_memory > .12f && mind->hunger > .43f)
    {
        target_x += (mind->food_x - target_x) * mind->food_memory * .65f;
        target_y += (mind->food_y - target_y) * mind->food_memory * .55f;
    }
    switch (mind->action)
    {
    case AQUARIUM_FORAGE:
        if (food)
        {
            const float to_food = food->x - fish->x;
            if (fabsf(to_food) > style->radius * .6f)
            {
                fish->direction = to_food < 0 ? -1 : 1;
            }
            target_x = food->x - fish->direction * (style->radius * .60f) + food->vx * .28f;
            target_y = clampf(food->y + food_sink_speed(tank, food->x, food->y) * .35f, 21, 278);
            pull = 8.0f;
        }
        break;
    case AQUARIUM_HIDE:
        target_x = (mind->danger_x < 122 ? 61.0f : 186.0f) + (float)(i % 3) * 7.0f;
        target_y = 239.0f + (float)(i % 3) * 8.0f;
        pull = 7.0f;
        break;
    case AQUARIUM_FOLLOW:
        if (buddy)
        {
            const bool left = personality->buddy >= 0 ? i < (unsigned)personality->buddy : i % 2 != 0;
            const float side = left ? -1.0f : 1.0f;
            target_x = buddy->x + side * 22.0f + sinf(phase) * 6.0f;
            target_y = buddy->y + side * 10.0f;
        }
        break;
    case AQUARIUM_GUARD:
        target_x = (float)style->home_x;
        target_y = style->home_y + 12.0f;
        if (neighbor && neighbor_distance < 39.0f * 39.0f && fabsf(fish->x - target_x) < 24.0f)
        {
            target_x += clampf(neighbor->x - target_x, -24, 24);
            target_y += clampf(neighbor->y - target_y, -17, 17);
        }
        break;
    case AQUARIUM_REST:
        target_x = (float)style->home_x;
        target_y = fminf(260.0f, style->home_y + 38.0f);
        pull = 2.75f;
        break;
    case AQUARIUM_INVESTIGATE:
        target_x = 119.0f + (float)i * 5.0f - 18.0f;
        target_y = 95.0f + (float)i * 13.0f;
        pull = 4.0f;
        break;
    case AQUARIUM_INSPECT_LIGHT:
        if (light_visible)
        {
            target_x = LURE_X + cosf(phase) * (17.0f + (1.0f - personality->boldness) * 24.0f);
            target_y = LURE_Y + sinf(phase) * 12.0f;
            pull = 4.5f;
        }
        break;
    default:
        if (mind->danger_memory > .1f && fabsf(target_x - mind->danger_x) < 32.0f &&
            fabsf(target_y - mind->danger_y) < 34.0f)
        {
            target_x += copysignf(25.0f * mind->danger_memory, target_x - mind->danger_x);
        }
        break;
    }

    if (reef_blocks(tank, fish->x, fish->y, target_x, target_y))
    {
        target_y = fish->y > REEF_Y ? REEF_Y + 25.0f : REEF_Y - 26.0f;
        target_x = fish->x + clampf(target_x - fish->x, -26, 26);
    }
    if ((mind->action != AQUARIUM_FORAGE || !food) && fish->vx * fish->direction < -9.0f)
    {
        fish->direction = -fish->direction;
    }
    float vx, vy;
    flow_at(tank, fish->x, fish->y, &vx, &vy);
    const float surge = tank->agitation * (145.0f + i * 11.0f);
    const float margin = (float)(style->radius * 2 + 3);
    drift(&fish->x, &fish->vx, target_x, pull,
          -tank->motion.impulse[0] * 1.42f + vx * 1.9f + surge * sinf(phase * 5.0f), margin, WIDTH - 1 - margin);
    drift(&fish->y, &fish->vy, target_y, pull,
          tank->motion.impulse[1] * 1.42f + vy * 1.3f + surge * cosf(phase * 4.0f), 35, 271);
    fish->heading += clampf(fish->direction - fish->heading, -.22f, .22f);
    fish->tail_phase += frame_seconds * (6.5f + fabsf(fish->vx) * .11f + tank->agitation * 4.0f);
    if (fish->tail_phase >= tau)
    {
        fish->tail_phase -= tau;
    }
    if (mind->action == AQUARIUM_FORAGE && food && fabsf(food->y - fish->y) < 5.0f &&
        fabsf(food->x - fish->x - fish->heading * style->radius * .7f) < 8.0f)
    {
        aquarium_mind_eat(tank, i, food->x, food->y);
        food->life = 0;
    }
}

void aquarium_update(aquarium_t *tank, const int acceleration_mg[3], bool audio_peak)
{
    const bool knock = aquarium_motion_update(&tank->motion, acceleration_mg, audio_peak);
    const bool startled = tank->motion.shake > .42f && tank->agitation <= .38f;
    tank->agitation = fmaxf(tank->motion.shake, tank->agitation * (1.0f - 1.9f * frame_seconds));
    if (knock)
    {
        tank->knock_ripple = 1.65f;
        tank->save.findings |= AQUARIUM_FOUND_KNOCK;
    }
    tank->phase += 0.65f * frame_seconds;
    if (tank->phase >= tau)
    {
        tank->phase -= tau;
    }

    update_water(tank);
    update_events(tank);
    update_food(tank);
    for (unsigned i = 0; i < AQUARIUM_FISH_COUNT; ++i)
    {
        update_fish(tank, i, startled);
    }
    const float pair_distance = fabsf(tank->fish[3].x - tank->fish[5].x) + fabsf(tank->fish[3].y - tank->fish[5].y);
    if (pair_distance > 74 && (tank->minds[3].fear > .27f || tank->minds[5].fear > .27f))
    {
        tank->pair_separated = true;
    }
    if (tank->pair_separated && pair_distance < 40 && tank->agitation < .17f)
    {
        tank->pair_separated = false;
        tank->save.findings |= AQUARIUM_FOUND_REUNION;
    }
    update_reef_animals(tank);
}

static void draw_fish_pattern(uint16_t *frame, int x, int y, int r, int h, int facing,
                              const fish_style_t *style)
{
    if (style->pattern == CLOWNFISH)
    {
        for (int row = -h + 2; row <= h - 2; ++row)
        {
            const int curve = row * row / (h * 3);
            const int shoulder = x + facing * (r / 5 + curve);
            span(frame, shoulder - 4, y + row, shoulder + 4, style->shadow);
            span(frame, shoulder - 3, y + row, shoulder + 3, style->stripe);
            if (abs(row) <= h * 2 / 3)
            {
                const int rear = x - facing * (r * 5 / 8 - curve);
                span(frame, rear - 3, y + row, rear + 3, style->shadow);
                span(frame, rear - 2, y + row, rear + 2, style->stripe);
            }
        }
    }
    else if (style->pattern == BLUE_TANG)
    {
        ellipse(frame, x - facing * r / 6, y - 1, r * 3 / 4, h * 2 / 3, style->stripe);
        ellipse(frame, x - facing * r / 5, y + 2, r / 2, h / 3, style->body);
        span(frame, x - r / 4, y - h / 2, x + r / 4, style->highlight);
    }
    else
    {
        ellipse(frame, x - facing * r / 4, y, 2, h - 2, style->stripe);
        ellipse(frame, x - facing * r / 2, y, 1, h - 3, style->stripe);
    }
}

static void draw_fish(uint16_t *frame, const aquarium_fish_t *fish, const fish_style_t *style)
{
    const int x = (int)lroundf(fish->x);
    const int y = (int)lroundf(fish->y);
    const int r = (int)lroundf(style->radius * (0.62f + fabsf(fish->heading) * 0.38f));
    const int h = style->pattern == BLUE_TANG ? style->radius * 2 / 3 : style->radius / 2;
    const int facing = fish->heading < 0 ? -1 : 1;
    const int tail_base = x - facing * (r - 4);
    const int sweep = (int)(sinf(fish->tail_phase) * ((float)r / 5.0f));
    const int tail = x - facing * (r * 3 / 2 + sweep);
    triangle(frame, (point_t){tail_base, y}, (point_t){tail, y - h - 2},
             (point_t){tail + facing * 3, y + 1}, style->fin);
    triangle(frame, (point_t){tail_base, y}, (point_t){tail + facing * 3, y + 1},
             (point_t){tail - facing, y + h}, style->pattern == BLUE_TANG ? style->fin : style->shadow);
    triangle(frame, (point_t){tail_base, y}, (point_t){tail, y - h - 2},
             (point_t){tail + facing * 5, y - 3}, style->highlight);
    triangle(frame, (point_t){x - facing * r / 2, y - h / 2},
             (point_t){x - facing * r / 3, y - h - 4},
             (point_t){x + facing * r / 3, y - h / 2}, style->fin);

    ellipse(frame, x, y, r, h, style->shadow);
    ellipse(frame, x + facing, y - 1, r - 2, h - 1, style->body);
    ellipse(frame, x + facing * r / 7, y - h / 3, r * 2 / 3, h / 3, style->highlight);
    draw_fish_pattern(frame, x, y, r, h, facing, style);
    triangle(frame, (point_t){x + facing * 2, y + 1},
             (point_t){x - facing * r / 3, y + h / 2 + 2},
             (point_t){x + facing * r / 5, y + h / 2}, style->fin);

    const int eye_x = x + facing * (r * 2 / 3);
    const int eye_y = y - h / 4;
    const int eye_radius = r >= 20 ? 4 : 3;
    ellipse(frame, eye_x, eye_y, eye_radius, eye_radius, WATER_COLOR(255, 241, 207));
    ellipse(frame, eye_x + facing, eye_y, eye_radius - 2, eye_radius - 2, WATER_COLOR(11, 34, 61));
    span(frame, eye_x, eye_y - 1, eye_x, WATER_COLOR(255, 255, 255));
}

static void draw_jellyfish(uint16_t *frame, const aquarium_t *tank)
{
    const int x = (int)lroundf(tank->jellyfish.x);
    const int y = (int)lroundf(tank->jellyfish.y);
    const float pulse = tank->phase * 9.0f;
    const int width = 15 + (int)(3.0f * sinf(pulse));
    const int height = 9 - (width - 15) / 2;
    const uint16_t lilac = WATER_COLOR(184, 138, 241);
    const uint16_t rim = WATER_COLOR(241, 189, 252);
    const uint16_t shadow = WATER_COLOR(111, 96, 193);
    for (int arm = -2; arm <= 2; ++arm)
    {
        const int arm_x = x + arm * (width - 3) / 3;
        point_t previous = {arm_x, y + 3};
        for (int row = 4; row <= 24 + (2 - abs(arm)) * 3; row += 4)
        {
            const float sway = sinf(pulse + row * 0.21f + arm) * (2.0f + row / 13.0f);
            const int drift = (int)(tank->current_x * row / 450.0f);
            const point_t next = {arm_x + (int)sway - drift, y + row};
            line(frame, previous, next, 1, row < 16 ? lilac : shadow);
            previous = next;
        }
    }
    ellipse(frame, x, y - 3, width, height, shadow);
    ellipse(frame, x, y - 4, width - 2, height - 1, lilac);
    ellipse(frame, x - width / 4, y - 7, width / 2, 2, rim);
    ellipse(frame, x, y + 3, width - 1, 3, shadow);
    span(frame, x - width + 3, y + 2, x + width - 3, rim);
    span(frame, x + 4, y - 6, x + 5, WATER_COLOR(255, 226, 253));
}

static void draw_seahorse(uint16_t *frame, const aquarium_t *tank)
{
    const int x = (int)lroundf(tank->seahorse.x);
    const int y = (int)lroundf(tank->seahorse.y);
    const int curl = tank->clinging ? 5 : (int)(3.0f * sinf(tank->phase * 4.0f));
    const uint16_t shade = WATER_COLOR(174, 74, 50);
    const uint16_t amber = WATER_COLOR(244, 156, 72);
    const uint16_t light = WATER_COLOR(255, 214, 119);
    const point_t tail[] = {
        {x + 1, y + 7}, {x + 4, y + 13}, {x + 6 + curl, y + 19},
        {x + 2 + curl, y + 23}, {x - 4 + curl, y + 21}, {x - 5 + curl, y + 17},
        {x - 1 + curl, y + 16},
    };
    for (size_t i = 1; i < sizeof(tail) / sizeof(tail[0]); ++i)
    {
        line(frame, tail[i - 1], tail[i], i < 3 ? 3 : 2, amber);
    }
    const int fin = 9 + (int)(3.0f * sinf(tank->phase * 17.0f));
    triangle(frame, (point_t){x + 4, y - 6}, (point_t){x + fin, y - 10},
             (point_t){x + 5, y + 3}, WATER_COLOR(250, 185, 98));
    ellipse(frame, x + 1, y + 1, 7, 10, shade);
    ellipse(frame, x, y, 6, 8, amber);
    ellipse(frame, x - 2, y + 1, 3, 5, light);
    for (int row = -3; row <= 5; row += 4)
    {
        span(frame, x - 4, y + row, x + 3, WATER_COLOR(224, 127, 63));
    }
    ellipse(frame, x, y - 7, 4, 7, amber);
    ellipse(frame, x - 3, y - 13, 6, 5, amber);
    triangle(frame, (point_t){x - 3, y - 18}, (point_t){x + 2, y - 22},
             (point_t){x + 3, y - 13}, light);
    line(frame, (point_t){x - 12, y - 11}, (point_t){x - 5, y - 13}, 3, amber);
    span(frame, x - 12, y - 12, x - 9, light);
    span(frame, x - 6, y - 14, x - 5, WATER_COLOR(32, 29, 63));
}

static void draw_hermit_crab(uint16_t *frame, const aquarium_t *tank)
{
    const int x = (int)lroundf(tank->crab.x);
    const int y = 298;
    const int facing = tank->crab.direction;
    const int shell_x = x - facing * 6;
    const bool tucked = tank->agitation > 0.72f;
    const uint16_t rust = WATER_COLOR(183, 76, 66);
    const uint16_t coral = WATER_COLOR(245, 136, 94);
    const bool new_shell = (tank->save.findings & AQUARIUM_FOUND_SHELL) != 0;
    const uint16_t shell_rim = new_shell ? WATER_COLOR(177, 159, 230) : WATER_COLOR(219, 171, 121);
    ellipse(frame, x, y + 8, 20, 3, WATER_COLOR(17, 51, 63));
    if (!tucked)
    {
        for (int leg = 0; leg < 3; ++leg)
        {
            const int swing = (int)(4.0f * sinf(tank->crab.step + leg * 2.2f));
            const point_t root = {x + facing * (8 - leg * 6), y};
            const point_t knee = {root.x + facing * (4 - leg * 3) + swing, y + 4};
            line(frame, root, knee, 2, rust);
            line(frame, knee, (point_t){knee.x - facing * 3, y + 8}, 2, coral);
        }
        const int claw_x = x + facing * 18;
        const int claw_y = y - (tank->crab.nibble > 0 ? 15 : 5);
        ellipse(frame, x + facing * 8, y - 3, 8, 5, coral);
        line(frame, (point_t){x + facing * 10, y - 2}, (point_t){claw_x, claw_y}, 3, rust);
        ellipse(frame, claw_x, claw_y, 5, 3, rust);
        ellipse(frame, claw_x + facing * 2, claw_y - 2, 4, 2, coral);
        span(frame, claw_x + facing * 3, claw_y - 1, claw_x + facing * 3, rust);
        for (int stalk = 0; stalk < 2; ++stalk)
        {
            const int eye = x + facing * (8 + stalk * 5);
            line(frame, (point_t){eye, y - 3}, (point_t){eye, y - 10 + stalk}, 1, coral);
            span(frame, eye, y - 10 + stalk, eye + 1, WATER_COLOR(26, 38, 60));
            span(frame, eye, y - 11 + stalk, eye, WATER_COLOR(255, 236, 194));
        }
    }
    ellipse(frame, shell_x, y - 5, 12, 11, WATER_COLOR(125, 86, 84));
    ellipse(frame, shell_x - facing, y - 7, 10, 9, shell_rim);
    ellipse(frame, shell_x - facing * 2, y - 8, 7, 6, WATER_COLOR(165, 113, 93));
    ellipse(frame, shell_x - facing * 2, y - 9, 5, 4,
            new_shell ? WATER_COLOR(219, 193, 248) : WATER_COLOR(237, 191, 137));
    ellipse(frame, shell_x - facing, y - 9, 2, 2, WATER_COLOR(141, 96, 89));
}

static void draw_bubbles(uint16_t *frame, const aquarium_t *tank)
{
    for (size_t i = 0; i < AQUARIUM_BUBBLE_COUNT; ++i)
    {
        const int x = (int)tank->bubbles[i].x;
        const int y = (int)tank->bubbles[i].y;
        if (y == 0 || y > PUMP_Y)
        {
            continue;
        }
        const int r = 1 + (int)(i % 4);
        for (int row = -r; row <= r; ++row)
        {
            const int edge = (int)lroundf(sqrtf((float)(r * r - row * row)));
            const uint16_t rim = row < 0 ? WATER_COLOR(112, 205, 211) : WATER_COLOR(55, 143, 167);
            span(frame, x - edge, y + row, x - edge, rim);
            span(frame, x + edge, y + row, x + edge, rim);
        }
    }
}

static void draw_food(uint16_t *frame, const aquarium_t *tank)
{
    for (size_t i = 0; i < AQUARIUM_FOOD_CAPACITY; ++i)
    {
        const aquarium_food_t *food = &tank->food[i];
        if (food->life <= 0)
        {
            continue;
        }
        const int x = (int)lroundf(food->x);
        const int y = (int)lroundf(food->y);
        const uint16_t crust = food->life > 1.0f ? WATER_COLOR(166, 83, 42) : WATER_COLOR(106, 92, 72);
        const uint16_t center = food->life > 1.0f ? WATER_COLOR(255, 185, 93) : WATER_COLOR(171, 142, 99);
        ellipse(frame, x, y, 3, 2, crust);
        span(frame, x - 1, y - 1, x + 1, center);
    }
}

static void draw_surface(uint16_t *frame, const aquarium_t *tank)
{
    const float height = 2.5f + tank->agitation * 4.0f;
    const float shift = tank->current_x * 0.018f;
    for (int x = 0; x < WIDTH; x += 3)
    {
        const float angle = x * 0.049f - tank->phase * 2.0f + shift;
        const int y = 16 + (int)(height * sinf(angle) + 1.5f * sinf(angle * 2.0f + tank->phase));
        span(frame, x, y, x + 2, WATER_COLOR(97, 198, 211));
        span(frame, x, y + 1, x + 2, WATER_COLOR(52, 163, 190));
        if ((x % 83) < 54)
        {
            span(frame, x, y + 8, x + 2, WATER_COLOR(45, 152, 176));
        }
    }
}

static void tint_light(uint16_t *frame, int x, int y, unsigned strength)
{
    if (x < 0 || x >= WIDTH || y < 0 || y >= HEIGHT)
    {
        return;
    }
    uint16_t *pixel = &frame[y * WIDTH + x];
    const uint16_t color = (uint16_t)((*pixel >> 8) | (*pixel << 8));
    unsigned r = (color >> 11) + strength;
    unsigned g = ((color >> 5) & 63) + strength * 2;
    unsigned b = (color & 31) + strength;
    r = r > 31 ? 31 : r;
    g = g > 63 ? 63 : g;
    b = b > 31 ? 31 : b;
    const uint16_t light = (uint16_t)((r << 11) | (g << 5) | b);
    *pixel = (uint16_t)((light >> 8) | (light << 8));
}

static void draw_caustics(uint16_t *frame, const aquarium_t *tank)
{
    for (int i = 0; i < 16; ++i)
    {
        const float phase = tank->phase * 2.0f + i * 2.39996f;
        const int x = 12 + i * 43 % 200 + (int)(15.0f * sinf(phase) + tank->current_x * 0.16f);
        const int y = 43 + i * 29 % 207 + (int)(8.0f * cosf(phase));
        const int half = 5 + i % 7;
        const int tilt = (int)(3.0f * sinf(phase + tank->phase));
        for (int col = -half; col <= half; ++col)
        {
            const int row = y + col * tilt / half + col * col / (half * 3);
            tint_light(frame, x + col, row, i < 6 ? 3 : 2);
            if (col > -half / 2 && col < half / 2)
            {
                tint_light(frame, x + col, row + 1, 1);
            }
        }
    }
}

static void draw_reef(uint16_t *frame, const aquarium_t *tank)
{
    const int x = tank->save.reef_x;
    const int y = REEF_Y;
    ellipse(frame, x, y + 9, 26, 7, WATER_COLOR(18, 49, 66));
    ellipse(frame, x, y, 23, 13, WATER_COLOR(32, 77, 96));
    ellipse(frame, x - 7, y - 3, 11, 8, WATER_COLOR(53, 100, 113));
    if (tank->save.reef_style == 0)
    {
        const uint16_t coral = WATER_COLOR(159, 90, 133);
        line(frame, (point_t){x - 3, y + 3}, (point_t){x - 3, y - 21}, 3, coral);
        line(frame, (point_t){x - 3, y - 7}, (point_t){x - 13, y - 16}, 3, coral);
        line(frame, (point_t){x - 3, y - 10}, (point_t){x + 7, y - 24}, 3, coral);
        line(frame, (point_t){x + 9, y + 4}, (point_t){x + 15, y - 12}, 3, WATER_COLOR(212, 126, 118));
    }
    else if (tank->save.reef_style == 1)
    {
        ellipse(frame, x, y - 3, 17, 13, WATER_COLOR(93, 134, 142));
        ellipse(frame, x + 1, y, 11, 9, WATER_COLOR(10, 31, 53));
        span(frame, x - 7, y + 6, x + 9, WATER_COLOR(52, 91, 106));
    }
    else
    {
        const uint16_t wood = WATER_COLOR(146, 107, 80);
        triangle(frame, (point_t){x - 22, y - 6}, (point_t){x + 23, y - 9}, (point_t){x + 11, y + 9}, wood);
        triangle(frame, (point_t){x - 22, y - 6}, (point_t){x - 10, y + 10}, (point_t){x + 11, y + 9}, wood);
        line(frame, (point_t){x - 4, y - 6}, (point_t){x - 9, y - 28}, 2, WATER_COLOR(199, 149, 105));
        line(frame, (point_t){x - 12, y - 18}, (point_t){x + 8, y - 15}, 2, wood);
        ellipse(frame, x - 5, y + 1, 3, 3, WATER_COLOR(14, 39, 54));
        ellipse(frame, x + 6, y, 3, 3, WATER_COLOR(14, 39, 54));
    }
}

static void draw_events(uint16_t *frame, const aquarium_t *tank)
{
    if (tank->knock_ripple > 0)
    {
        const int radius = 8 + (int)((1.65f - tank->knock_ripple) * 56.0f);
        for (int i = 0; i < 32; ++i)
        {
            const float angle = (float)i * tau / 32.0f;
            const int x = 119 + (int)(cosf(angle) * radius);
            const int y = 111 + (int)(sinf(angle) * radius * .66f);
            tint_light(frame, x, y, 8);
            tint_light(frame, x + 1, y, 4);
        }
    }
    if (tank->octopus > .03f)
    {
        const int x = 194;
        const int y = 299 - (int)(27.0f * tank->octopus);
        const uint16_t glow = WATER_COLOR(145, 100, 183);
        for (int i = -2; i <= 2; ++i)
        {
            const int end = x + i * 8 + (int)(3.0f * sinf(tank->phase * 12.0f + i));
            line(frame, (point_t){x + i * 3, y + 2}, (point_t){end, y + 11}, 2, glow);
        }
        ellipse(frame, x, y - 1, 12, 9, glow);
        ellipse(frame, x - 2, y - 4, 7, 4, WATER_COLOR(171, 130, 203));
        span(frame, x - 6, y, x - 4, WATER_COLOR(210, 226, 242));
        span(frame, x + 3, y, x + 5, WATER_COLOR(210, 226, 242));
    }
    if (tank->ink > 0)
    {
        int radius = 7 + (int)((.9f - tank->ink) * 15.0f);
        ellipse(frame, 192, 271, radius, radius / 2, WATER_COLOR(26, 29, 70));
        ellipse(frame, 196, 275, radius / 2, radius / 3, WATER_COLOR(31, 37, 85));
    }
    if (tank->lighting == AQUARIUM_NIGHT && tank->motion.still_seconds > 4)
    {
        for (int i = 0; i < 12; ++i)
        {
            const float phase = tank->phase * 2.0f + i * 2.5f;
            const int x = 36 + i * 53 % 166 + (int)(9.0f * sinf(phase));
            const int y = 60 + i * 31 % 181 + (int)(8.0f * cosf(phase));
            tint_light(frame, x, y, (unsigned)(6 + (int)(4.0f * sinf(phase))));
        }
    }
    ellipse(frame, 176, 214, 10, 4, WATER_COLOR(112, 74, 109));
    ellipse(frame, 176, 211, 9, 3, WATER_COLOR(210, 130, 160));
    span(frame, 171, 212, 181, WATER_COLOR(64, 47, 86));
    if (tank->pearl_active || tank->pearl_glow > 0)
    {
        const int x = tank->pearl_active ? (int)lroundf(tank->pearl_x) : 176;
        const int y = tank->pearl_active ? (int)lroundf(tank->pearl_y) : 207;
        ellipse(frame, x, y, 4, 4, WATER_COLOR(132, 177, 211));
        ellipse(frame, x - 1, y - 1, 2, 2, WATER_COLOR(239, 255, 238));
    }
}

static void draw_lure_light(uint16_t *frame, const aquarium_t *tank)
{
    if (tank->lure_seconds <= 0)
    {
        return;
    }
    const int top = 28;
    const int bottom = LURE_Y + 21;
    const int fade = (int)(fminf(1.0f, tank->lure_seconds / .7f) * 16.0f);
    const int bend = (int)(6.0f * sinf(tank->phase * 3.0f));
    for (int y = top + 1; y <= bottom; ++y)
    {
        const int depth = y - top;
        const int width = 4 + depth / 3;
        const int center = LURE_X + bend * depth / (bottom - top);
        const int lower_fade = bottom - y + 1;
        const int strength = fade * (lower_fade < 24 ? lower_fade : 24);
        for (int col = -width; col <= width; ++col)
        {
            const unsigned light = (unsigned)((8 * width - 7 * abs(col)) * strength / (width * 384));
            if (light != 0)
            {
                tint_light(frame, center + col, y, light);
            }
        }
    }
    ellipse(frame, LURE_X, top, 8, 3, WATER_COLOR(213, 169, 88));
    span(frame, LURE_X - 5, top, LURE_X + 5, WATER_COLOR(255, 245, 165));
}

static void apply_lighting(uint16_t *frame, aquarium_lighting_t lighting)
{
    if (lighting == AQUARIUM_DAY)
    {
        return;
    }
    const bool dusk = lighting == AQUARIUM_DUSK;
    const unsigned red_scale = dusk ? 6 : 3;
    const unsigned green_scale = dusk ? 5 : 3;
    const unsigned blue_scale = dusk ? 6 : 5;
    const unsigned red_offset = dusk ? 7 : 0;
    for (size_t i = 0; i < WIDTH * HEIGHT; ++i)
    {
        const uint16_t wire = frame[i];
        const uint16_t color = (uint16_t)((wire >> 8) | (wire << 8));
        const unsigned r = ((color >> 11) * red_scale >> 3) + red_offset;
        const unsigned g = (((color >> 5) & 63) * green_scale) >> 3;
        const unsigned b = (((color & 31) * blue_scale) >> 3) + 5;
        const uint16_t tinted = (uint16_t)((r << 11) | (g << 5) | b);
        frame[i] = (uint16_t)((tinted >> 8) | (tinted << 8));
    }
}

static void draw_text(uint16_t *frame, int x, int y, const char *text, int scale, uint16_t color)
{
    for (; *text; ++text, x += 6 * scale)
    {
        const uint8_t *glyph = box2_font5x7_glyph(*text);
        for (int col = 0; col < 5; ++col)
        {
            for (int row = 0; row < 7; ++row)
            {
                if (glyph[col] & (1U << row))
                {
                    const int left = x + col * scale;
                    for (int line = 0; line < scale; ++line)
                    {
                        span(frame, left, y + row * scale + line, left + scale - 1, color);
                    }
                }
            }
        }
    }
}

static void draw_observation(uint16_t *frame, const aquarium_t *tank)
{
    static const char *const names[] = {"CLOWNFISH", "CORAL FISH", "BLUE TANG", "GOLD FRY", "REEF FISH", "PEACH FRY"};
    static const char *const actions[AQUARIUM_ACTION_COUNT] = {
        [AQUARIUM_EXPLORE] = "EXPLORING", [AQUARIUM_FORAGE] = "LOOKING FOR FOOD",
        [AQUARIUM_HIDE] = "SEEKING COVER", [AQUARIUM_FOLLOW] = "FOLLOWING A FISH",
        [AQUARIUM_GUARD] = "GUARDING HOME", [AQUARIUM_REST] = "RESTING",
        [AQUARIUM_INVESTIGATE] = "CHECKING THE RIPPLE", [AQUARIUM_INSPECT_LIGHT] = "CHECKING THE LIGHT",
    };
    static const char *const findings[] = {"CRAB FOUND FOOD", "FRY REUNITED", "SEAHORSE HELD ON", "NIGHT OCTOPUS",
                                           "PEARL DELIVERED", "DOUBLE TAP", "JELLY IN THE PUMP", "CRAB CHANGED SHELL"};
    const uint16_t border = WATER_COLOR(57, 132, 153);
    const uint16_t text = WATER_COLOR(219, 240, 245);
    const uint16_t accent = WATER_COLOR(115, 234, 198);
    const int top = tank->page == JOURNAL_PAGE ? 192 : 254;
    const uint16_t panel = WATER_COLOR(12, 35, 56);
    span(frame, 13, top, 226, border);
    for (int y = top + 1; y < HEIGHT - 5; ++y)
    {
        span(frame, 13, y, 226, panel);
    }

    if (tank->page < AQUARIUM_FISH_COUNT)
    {
        const aquarium_fish_t *fish = &tank->fish[tank->page];
        const aquarium_mind_t *mind = &tank->minds[tank->page];
        const int x = (int)fish->x;
        const int y = (int)fish->y - 15;
        span(frame, x - 10, y, x - 5, accent);
        span(frame, x + 5, y, x + 10, accent);
        draw_text(frame, 21, 261, names[tank->page], 1, text);
        draw_text(frame, 21, 272, actions[mind->action], 1, accent);
        draw_text(frame, 21, 284, "HUNGER", 1, text);
        draw_text(frame, 118, 284, "ALERT", 1, text);
        for (int row = 285; row <= 289; ++row)
        {
            span(frame, 64, row, 101, border);
            span(frame, 153, row, 190, border);
            span(frame, 64, row, 63 + (int)(mind->hunger * 38.0f), accent);
            span(frame, 153, row, 152 + (int)clampf(mind->fear * 38.0f, 0, 38), WATER_COLOR(245, 155, 104));
        }
        draw_text(frame, 21, 297, mind->food_memory > .12f ? "REMEMBERS FOOD" : "LEARNING ITS HOME", 1, text);
        draw_text(frame, 155, 297, tank->page == tank->save.favorite ? "PINNED" : "M PIN", 1, accent);
    }
    else if (tank->page == JOURNAL_PAGE)
    {
        draw_text(frame, 21, 199, "REEF DISCOVERIES", 1, accent);
        for (unsigned i = 0; i < sizeof(findings) / sizeof(findings[0]); ++i)
        {
            const bool found = (tank->save.findings & (1U << i)) != 0;
            draw_text(frame, 21, 212 + (int)i * 11, found ? "X" : "-", 1, found ? accent : border);
            draw_text(frame, 34, 212 + (int)i * 11, findings[i], 1, found ? text : border);
        }
    }
    else
    {
        static const char *const decor[] = {"CORAL", "CAVE", "WRECK"};
        draw_text(frame, 21, 262, "REEF LAYOUT", 1, accent);
        draw_text(frame, 153, 262, decor[tank->save.reef_style], 1, text);
        draw_text(frame, 21, 276, "TILT TO MOVE THE REEF", 1, text);
        draw_text(frame, 21, 290, "M CHANGE DECOR", 1, text);
    }
    draw_text(frame, 21, 307, "L/R PAGE    Q RETURN", 1, accent);
}

static void draw_tilt_feedback(uint16_t *frame, aquarium_zero_state_t state)
{
    if (state == AQUARIUM_ZERO_IDLE)
    {
        return;
    }
    const uint16_t edge = WATER_COLOR(57, 132, 153);
    const uint16_t panel = WATER_COLOR(12, 35, 56);
    span(frame, 52, 31, 187, edge);
    for (int y = 32; y < 52; ++y)
    {
        span(frame, 52, y, 187, panel);
    }
    span(frame, 52, 52, 187, edge);
    if (state == AQUARIUM_ZERO_WAITING)
    {
        draw_text(frame, 90, 39, "HOLD STILL", 1, WATER_COLOR(219, 240, 245));
    }
    else if (state == AQUARIUM_ZERO_SET)
    {
        draw_text(frame, 81, 39, "TILT ZERO SET", 1, WATER_COLOR(115, 234, 198));
    }
    else
    {
        draw_text(frame, 78, 39, "TILT ZERO FAIL", 1, WATER_COLOR(245, 172, 111));
    }
}

void aquarium_draw(const aquarium_t *tank, const uint16_t *background, uint16_t *frame)
{
    memcpy(frame, background, WIDTH * HEIGHT * sizeof(*frame));
    draw_surface(frame, tank);
    draw_bubbles(frame, tank);
    draw_jellyfish(frame, tank);
    draw_seahorse(frame, tank);
    for (size_t i = 0; i < AQUARIUM_FISH_COUNT; ++i)
    {
        draw_fish(frame, &tank->fish[i], &styles[i]);
    }
    draw_food(frame, tank);
    draw_caustics(frame, tank);
    draw_reef(frame, tank);

    const int sway = (int)clampf(3.0f * sinf(tank->phase * 3.0f) + tank->current_x * 0.17f, -17, 17);
    const int view = (int)(tank->motion.tilt_x * 7.0f);
    plant(frame, 14 + view, 304, 67, -9 + sway, WATER_COLOR(21, 103, 108), WATER_COLOR(44, 149, 133));
    plant(frame, 30, 302, 48, 8 + sway, WATER_COLOR(22, 115, 118), WATER_COLOR(57, 165, 140));
    plant(frame, 41, 307, 69, 13 + sway, WATER_COLOR(23, 117, 115), WATER_COLOR(42, 154, 129));
    plant(frame, 219, 302, 61, 7 + sway, WATER_COLOR(28, 108, 115), WATER_COLOR(45, 151, 140));
    plant(frame, 231 + view, 299, 68, -8 + sway, WATER_COLOR(19, 90, 104), WATER_COLOR(36, 126, 130));
    ellipse(frame, PUMP_X, PUMP_Y + 4, 8, 3, WATER_COLOR(41, 77, 87));
    span(frame, PUMP_X - 4, PUMP_Y + 3, PUMP_X + 4,
         tank->pump_on ? WATER_COLOR(103, 217, 185) : WATER_COLOR(70, 113, 118));
    const bool changed_shell = (tank->save.findings & AQUARIUM_FOUND_SHELL) != 0;
    ellipse(frame, SPARE_SHELL_X, 302, 7, 5, changed_shell ? WATER_COLOR(202, 152, 105) : WATER_COLOR(153, 134, 196));
    ellipse(frame, SPARE_SHELL_X - 1, 301, 4, 3, WATER_COLOR(82, 89, 126));
    draw_hermit_crab(frame, tank);
    apply_lighting(frame, tank->lighting);
    draw_lure_light(frame, tank);
    draw_events(frame, tank);
    if (tank->observing)
    {
        draw_observation(frame, tank);
    }
    if (tank->lure_seconds > 0 && tank->motion.zero_state == AQUARIUM_ZERO_IDLE)
    {
        for (int y = 30; y <= 46; ++y)
        {
            span(frame, 170, y, 230, WATER_COLOR(20, 37, 50));
        }
        draw_text(frame, 179, 35, "LURE ON", 1, WATER_COLOR(255, 245, 165));
    }
    draw_tilt_feedback(frame, tank->motion.zero_state);
}
