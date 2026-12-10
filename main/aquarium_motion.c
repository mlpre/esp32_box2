#include "aquarium_motion.h"
#include "aquarium.h"
#include <math.h>

static float dead_zone(float value, float dead, float maximum)
{
    return copysignf(fminf(maximum, fmaxf(0.0f, fabsf(value) - dead)), value);
}

void aquarium_motion_request_zero(aquarium_motion_t *motion)
{
    motion->zero_state = AQUARIUM_ZERO_WAITING;
    motion->zero_frames = 2000 / AQUARIUM_FRAME_MS;
    motion->zero_stable_frames = 0;
}

static void update_tilt_zero(aquarium_motion_t *motion, bool still)
{
    if (motion->zero_state == AQUARIUM_ZERO_IDLE)
    {
        return;
    }
    --motion->zero_frames;
    if (motion->zero_state != AQUARIUM_ZERO_WAITING)
    {
        if (motion->zero_frames == 0)
        {
            motion->zero_state = AQUARIUM_ZERO_IDLE;
        }
        return;
    }

    motion->zero_stable_frames = still ? motion->zero_stable_frames + 1 : 0;
    if (motion->zero_stable_frames >= 200 / AQUARIUM_FRAME_MS)
    {
        for (unsigned i = 0; i < 3; ++i)
        {
            motion->neutral[i] = motion->previous[i];
            motion->gravity[i] = motion->previous[i];
        }
        motion->zero_state = AQUARIUM_ZERO_SET;
        motion->zero_frames = 1350 / AQUARIUM_FRAME_MS;
    }
    else if (motion->zero_frames == 0)
    {
        motion->zero_state = AQUARIUM_ZERO_TIMEOUT;
        motion->zero_frames = 1350 / AQUARIUM_FRAME_MS;
    }
}

bool aquarium_motion_update(aquarium_motion_t *motion, const int acceleration_mg[3], bool audio_peak)
{
    ++motion->tick;
    float jerk = 0;
    float high_pass = 0;
    float delta[3] = {0};
    if (acceleration_mg)
    {
        for (unsigned i = 0; i < 3; ++i)
        {
            const float sample = (float)acceleration_mg[i];
            if (!motion->ready)
            {
                motion->neutral[i] = sample;
                motion->gravity[i] = sample;
                motion->previous[i] = sample;
            }
            jerk += fabsf(sample - motion->previous[i]);
            motion->previous[i] = sample;
            delta[i] = sample - motion->gravity[i];
            high_pass += fabsf(delta[i]);
            // Filter steady gravity from the brief acceleration of a shake.
            motion->gravity[i] += delta[i] * 0.085f;
        }
        motion->ready = true;
    }
    const bool stable_pose = jerk < 30 && high_pass < 110;
    update_tilt_zero(motion, acceleration_mg && stable_pose);
    if (acceleration_mg)
    {
        motion->tilt_x = -dead_zone(motion->gravity[0] - motion->neutral[0], 45, 490) / 490.0f;
        motion->tilt_y = dead_zone(motion->gravity[1] - motion->neutral[1], 45, 490) / 490.0f;
    }

    const float gate = fminf(1.0f, fmaxf(0.0f, (jerk - 48.0f) / 115.0f));
    float energy = 0;
    for (unsigned i = 0; i < 3; ++i)
    {
        motion->impulse[i] = dead_zone(delta[i], 35, 700) * gate;
        energy += fabsf(motion->impulse[i]);
    }
    motion->shake = fminf(1.0f, energy / 650.0f);
    if (!motion->ready || !stable_pose)
    {
        motion->still_seconds = 0;
    }
    else
    {
        motion->still_seconds = fminf(30.0f, motion->still_seconds + AQUARIUM_FRAME_MS / 1000.0f);
    }

    if (jerk >= 70 && jerk < 470 && high_pass < 450 && motion->shake < 0.52f)
    {
        motion->acceleration_tap = motion->tick;
    }
    if (audio_peak)
    {
        motion->audio_tap = motion->tick;
    }
    if (motion->shake > 0.64f)
    {
        motion->acceleration_tap = motion->audio_tap = motion->first_tap = 0;
    }
    // Pair independent signals in a 75 ms window, then look for two separate taps.
    if (motion->acceleration_tap && motion->audio_tap &&
        motion->tick - motion->acceleration_tap <= 3 && motion->tick - motion->audio_tap <= 3)
    {
        motion->acceleration_tap = motion->audio_tap = 0;
        const unsigned elapsed = motion->tick - motion->first_tap;
        if (motion->first_tap && elapsed < 5)
        {
            return false;
        }
        if (motion->first_tap && elapsed <= 16)
        {
            motion->first_tap = 0;
            return true;
        }
        motion->first_tap = motion->tick;
    }
    return false;
}
