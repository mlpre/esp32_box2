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
                         .crab = {.x = 100, .direction = 1}, .random_seed = 9817};
    for (size_t i = 0; i < AQUARIUM_FISH_COUNT; ++i)
    {
        tank->fish[i] = (aquarium_fish_t){.x = (float)styles[i].home_x, .y = (float)styles[i].home_y,
                                          .direction = styles[i].direction,
                                          .heading = (float)styles[i].direction,
                                          .tail_phase = (float)i};
    }
    for (size_t i = 0; i < AMBIENT_BUBBLES; ++i)
    {
        tank->bubbles[i] = (aquarium_bubble_t){bubble_origin(i), 39.0f + (float)(i * 16)};
    }
    draw_background(background);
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
    uint8_t pressed = down & stable & (uint8_t)~tank->held_keys;
    tank->held_keys = (tank->held_keys & (uint8_t)~stable) | (down & stable);
    tank->last_key_sample = down;

    if (pressed & AQUARIUM_KEY_Q)
    {
        tank->help_open = !tank->help_open;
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

static void update_water(aquarium_t *tank, const float motion[3])
{
    const float slosh = tank->agitation * 26.0f * sinf(tank->phase * 5.0f);
    tank->current_x += (-motion[0] * 0.24f + slosh - tank->current_x) * 0.17f;
    tank->current_y += (motion[1] * 0.20f + slosh * 0.35f - tank->current_y) * 0.17f;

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
        const float velocity = tank->current_x * 0.85f + (origin - bubble->x) * 1.15f;
        bubble->x = clampf(bubble->x + velocity * frame_seconds, 5, WIDTH - 6);
        const float base_rise = from_pump ? 39.0f : 21.0f;
        const float rise = clampf(base_rise + (float)(i % 5) * 3.5f - tank->current_y * 0.30f, 9, 72);
        bubble->y -= rise * frame_seconds;
        if (bubble->y < 24)
        {
            bubble->x = bubble_origin(i);
            bubble->y = from_pump ? (tank->pump_on ? (float)PUMP_Y : 0.0f) : 278.0f;
        }
    }
}

static float food_sink_speed(const aquarium_t *tank, float x)
{
    const float lift = tank->pump_on ? fmaxf(0.0f, 14.0f - fabsf(x - PUMP_X) * 0.52f) : 0.0f;
    return clampf(25.0f + tank->current_y * 0.55f - lift, -15, 68);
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
        food->vx += (tank->current_x - food->vx) * 0.22f;
        food->x = clampf(food->x + food->vx * frame_seconds, 8, WIDTH - 9);
        food->y = clampf(food->y + food_sink_speed(tank, food->x) * frame_seconds, 21, 278);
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
        const float notice_range = 62.0f + (food_lifetime - food->life) * 78.0f;
        if (distance < notice_range * notice_range && distance < best_distance)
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
    drift(&jelly->x, &jelly->vx, 173.0f + 20.0f * sinf(phase), 2.5f, tank->current_x * 1.95f, 95, 214);
    drift(&jelly->y, &jelly->vy, 54.0f - 9.0f * cosf(phase * 2.0f), 3.0f,
          tank->current_y * 1.25f, 34, 86);

    aquarium_drifter_t *horse = &tank->seahorse;
    drift(&horse->x, &horse->vx, 194.0f + 10.0f * sinf(phase + 1.6f), 4.0f,
          tank->current_x * 1.20f, 150, 213);
    drift(&horse->y, &horse->vy, 243.0f + 10.0f * sinf(phase * 2.0f + 2.5f), 4.0f,
          tank->current_y * 0.85f, 215, 265);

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

void aquarium_update(aquarium_t *tank, const int acceleration_mg[3])
{
    float motion[3] = {0};
    if (acceleration_mg)
    {
        for (size_t axis = 0; axis < 3; ++axis)
        {
            // Follow gravity slowly so only changes in acceleration push the fish.
            if (!tank->has_gravity)
            {
                tank->gravity[axis] = (float)acceleration_mg[axis];
            }
            const float delta = (float)acceleration_mg[axis] - tank->gravity[axis];
            tank->gravity[axis] += delta * 0.045f;
            motion[axis] = clampf(fabsf(delta) - 35.0f, 0.0f, 700.0f) * copysignf(1.0f, delta);
        }
        tank->has_gravity = true;
    }

    const float shake = clampf((fabsf(motion[0]) + fabsf(motion[1]) + fabsf(motion[2])) / 650.0f, 0, 1);
    tank->agitation = fmaxf(shake, tank->agitation * (1.0f - 1.9f * frame_seconds));
    tank->phase += 0.65f * frame_seconds;
    if (tank->phase >= tau)
    {
        tank->phase -= tau;
    }

    update_water(tank, motion);
    update_food(tank);
    for (size_t i = 0; i < AQUARIUM_FISH_COUNT; ++i)
    {
        aquarium_fish_t *fish = &tank->fish[i];
        const fish_style_t *style = &styles[i];
        const float phase = tank->phase + i * 1.73f;
        const float current = tank->agitation * (200.0f + i * 12.0f);
        float target_x;
        float target_y;
        float pull = 5.0f;
        swim_target(style, tank->phase, phase, &target_x, &target_y);
        aquarium_food_t *food = nearest_food(tank, fish);
        if (food)
        {
            const float to_food = food->x - fish->x;
            if (fabsf(to_food) > style->radius * 0.6f)
            {
                fish->direction = to_food < 0 ? -1 : 1;
            }
            target_x = food->x - fish->direction * (style->radius * 0.60f) + food->vx * 0.28f;
            target_y = clampf(food->y + food_sink_speed(tank, food->x) * 0.35f, 21, 278);
            pull = 8.0f;
        }
        else if (fish->vx * fish->direction < -9.0f)
        {
            fish->direction = -fish->direction;
        }

        const float margin = (float)(style->radius * 2 + 3);
        const float force_x = -motion[0] * 1.65f + current * sinf(phase * 5.0f);
        const float force_y = motion[1] * 1.65f + current * cosf(phase * 4.0f);
        drift(&fish->x, &fish->vx, target_x, pull, force_x, margin, WIDTH - 1 - margin);
        drift(&fish->y, &fish->vy, target_y, pull, force_y, 35, 271);
        fish->heading += clampf(fish->direction - fish->heading, -0.22f, 0.22f);
        fish->tail_phase += frame_seconds * (6.5f + fabsf(fish->vx) * 0.11f + tank->agitation * 4.0f);
        if (fish->tail_phase >= tau)
        {
            fish->tail_phase -= tau;
        }
        if (food && fabsf(food->y - fish->y) < 5.0f &&
            fabsf(food->x - fish->x - fish->heading * style->radius * 0.7f) < 8.0f)
        {
            food->life = 0;
        }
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
    const int curl = (int)(3.0f * sinf(tank->phase * 4.0f));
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
    const uint16_t shell_rim = WATER_COLOR(219, 171, 121);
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
    ellipse(frame, shell_x - facing * 2, y - 9, 5, 4, WATER_COLOR(237, 191, 137));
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

static void draw_controls(uint16_t *frame, const aquarium_t *tank)
{
    const uint16_t edge = WATER_COLOR(56, 139, 155);
    const uint16_t panel = WATER_COLOR(12, 35, 56);
    const uint16_t text = WATER_COLOR(218, 234, 242);
    const uint16_t accent = WATER_COLOR(124, 231, 211);
    for (int y = 169; y <= 285; ++y)
    {
        span(frame, 17, y, 222, edge);
        if (y > 169 && y < 285)
        {
            span(frame, 18, y, 221, panel);
        }
    }
    draw_text(frame, 29, 181, "CONTROLS", 2, text);
    span(frame, 29, 203, 210, edge);
    const char *const labels[] = {"Q  CLOSE", "L  LIGHT", "M  FEED", "R  BUBBLES"};
    for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i)
    {
        draw_text(frame, 29, 214 + (int)i * 17, labels[i], 1, text);
    }
    static const char *const light_names[] = {"DAY", "DUSK", "NIGHT"};
    draw_text(frame, 168, 231, light_names[tank->lighting], 1, accent);
    draw_text(frame, 168, 265, tank->pump_on ? "ON" : "OFF", 1, accent);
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

    const int sway = (int)clampf(3.0f * sinf(tank->phase * 3.0f) + tank->current_x * 0.17f, -17, 17);
    plant(frame, 14, 304, 67, -9 + sway, WATER_COLOR(21, 103, 108), WATER_COLOR(44, 149, 133));
    plant(frame, 30, 302, 48, 8 + sway, WATER_COLOR(22, 115, 118), WATER_COLOR(57, 165, 140));
    plant(frame, 41, 307, 69, 13 + sway, WATER_COLOR(23, 117, 115), WATER_COLOR(42, 154, 129));
    plant(frame, 219, 302, 61, 7 + sway, WATER_COLOR(28, 108, 115), WATER_COLOR(45, 151, 140));
    plant(frame, 231, 299, 68, -8 + sway, WATER_COLOR(19, 90, 104), WATER_COLOR(36, 126, 130));
    ellipse(frame, PUMP_X, PUMP_Y + 4, 8, 3, WATER_COLOR(41, 77, 87));
    span(frame, PUMP_X - 4, PUMP_Y + 3, PUMP_X + 4,
         tank->pump_on ? WATER_COLOR(103, 217, 185) : WATER_COLOR(70, 113, 118));
    draw_hermit_crab(frame, tank);
    apply_lighting(frame, tank->lighting);
    if (tank->help_open)
    {
        draw_controls(frame, tank);
    }
}
