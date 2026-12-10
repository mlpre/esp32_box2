#include "aquarium.h"
#include <math.h>

const aquarium_personality_t aquarium_personalities[AQUARIUM_FISH_COUNT] = {
    {.boldness = .91f, .curiosity = .77f, .social = .27f, .territory = .92f, .buddy = -1},
    {.boldness = .62f, .curiosity = .63f, .social = .42f, .territory = .48f, .buddy = -1},
    {.boldness = .24f, .curiosity = .46f, .social = .82f, .territory = .11f, .buddy = -1},
    {.boldness = .49f, .curiosity = .81f, .social = .91f, .territory = .10f, .buddy = 5},
    {.boldness = .39f, .curiosity = .39f, .social = .25f, .territory = .63f, .buddy = -1},
    {.boldness = .36f, .curiosity = .56f, .social = .94f, .territory = .10f, .buddy = 3},
};

void aquarium_mind_update(aquarium_t *tank, unsigned index, bool food_visible, bool light_visible,
                          bool neighbor_feeding, bool neighbor_near, bool startled)
{
    const float dt = AQUARIUM_FRAME_MS / 1000.0f;
    const aquarium_personality_t *personality = &aquarium_personalities[index];
    const aquarium_fish_t *fish = &tank->fish[index];
    aquarium_mind_t *mind = &tank->minds[index];
    mind->hunger = fminf(1.0f, mind->hunger + dt * .010f);
    const float effort = fminf(1.0f, (fabsf(fish->vx) + fabsf(fish->vy)) / 85.0f);
    const float effort_change = mind->action == AQUARIUM_REST ? -.25f : effort * .055f - .009f;
    mind->fatigue = fminf(1.0f, fmaxf(0.0f, mind->fatigue + dt * effort_change));
    mind->food_memory = fmaxf(0.0f, mind->food_memory - dt * .012f);
    mind->danger_memory = fmaxf(0.0f, mind->danger_memory - dt * .11f);
    if (startled)
    {
        mind->fear = .60f + (1.0f - personality->boldness) * .52f;
        mind->danger_x = fish->x;
        mind->danger_y = fish->y;
        mind->danger_memory = mind->fear;
    }
    else
    {
        mind->fear = fmaxf(0, mind->fear - dt * (.17f + personality->boldness * .46f));
    }
    mind->decision_in -= dt;
    if (mind->decision_in > 0 && !startled)
    {
        return;
    }

    const float night = tank->lighting == AQUARIUM_NIGHT ? 1.0f : 0.0f;
    const float reassurance = neighbor_feeding && mind->fear < .48f ? personality->social * .27f : 0;
    float scores[AQUARIUM_ACTION_COUNT] = {
        [AQUARIUM_EXPLORE] = .34f + personality->curiosity * .21f + mind->food_memory * .12f - night * .13f,
        [AQUARIUM_FORAGE] = food_visible ? .19f + mind->hunger * .82f + personality->boldness * .16f +
                                           reassurance - mind->fear * 1.05f : -1.0f,
        [AQUARIUM_HIDE] = mind->fear * (1.24f + (1.0f - personality->boldness) * .32f),
        [AQUARIUM_FOLLOW] = neighbor_near ? .12f + personality->social * .47f - mind->fear * .55f : -1.0f,
        [AQUARIUM_GUARD] = .09f + personality->territory * (.80f - mind->hunger * .56f) - mind->fear * .65f,
        [AQUARIUM_REST] = .12f + mind->fatigue * .64f + night * .37f - mind->hunger * .14f,
        [AQUARIUM_INVESTIGATE] = tank->knock_ripple > .3f ? .32f + personality->curiosity * .68f -
                                                           mind->fear * .90f : -1.0f,
        [AQUARIUM_INSPECT_LIGHT] = light_visible ? .10f + personality->curiosity * .43f +
                                                  personality->boldness * .42f - mind->hunger * .20f -
                                                  mind->fear * .90f : -1.0f,
    };
    // Keep a small preference for the current action so nearby scores do not cause flickering.
    scores[mind->action] += .075f;
    aquarium_action_t chosen = AQUARIUM_EXPLORE;
    for (unsigned action = AQUARIUM_FORAGE; action < AQUARIUM_ACTION_COUNT; ++action)
    {
        if (scores[action] > scores[chosen])
        {
            chosen = (aquarium_action_t)action;
        }
    }
    mind->action = chosen;
    mind->decision_in = .23f + (float)index * .023f;
}

void aquarium_mind_eat(aquarium_t *tank, unsigned index, float x, float y)
{
    aquarium_mind_t *mind = &tank->minds[index];
    const float learned = mind->food_memory > 0.05f ? .58f : 1.0f;
    mind->food_x += (x - mind->food_x) * learned;
    mind->food_y += (y - mind->food_y) * learned;
    mind->food_memory = fminf(1.0f, mind->food_memory + .46f);
    mind->hunger = fmaxf(.05f, mind->hunger - .30f);
    ++mind->meals;
    tank->save.food_x[index] = (int8_t)lroundf(mind->food_x - 120.0f);
    tank->save.food_y[index] = (uint8_t)lroundf(mind->food_y * .5f);
    tank->save.preference_mask |= 1U << index;
}
