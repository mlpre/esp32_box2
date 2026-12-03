#pragma once
#include "monitor_data.h"

#define MONITOR_SCREEN_WIDTH 240
#define MONITOR_SCREEN_HEIGHT 320

typedef enum {
    SCREEN_CONNECTING,
    SCREEN_SETUP,
    SCREEN_JOINING,
    SCREEN_JOIN_FAILED,
    SCREEN_OFFLINE,
    SCREEN_SYNCING,
    SCREEN_STALE,
    SCREEN_READY,
} monitor_screen_state_t;

typedef struct {
    monitor_screen_state_t state;
    int64_t now;
    const char *ap_name;
    const char *ap_password;
} monitor_screen_view_t;

void monitor_screen_render(uint16_t *pixels, const monitor_data_t *data,
                           const monitor_screen_view_t *view);
