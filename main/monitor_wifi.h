#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    WIFI_VIEW_CONNECTING,
    WIFI_VIEW_READY,
    WIFI_VIEW_SETUP,
    WIFI_VIEW_SETUP_JOINING,
    WIFI_VIEW_SETUP_FAILED,
    WIFI_VIEW_OFFLINE,
} monitor_wifi_state_t;

typedef struct {
    monitor_wifi_state_t state;
    const char *ap_name;
    const char *ap_password;
} monitor_wifi_view_t;

esp_err_t monitor_wifi_start(void);
bool monitor_wifi_ready(void);
monitor_wifi_view_t monitor_wifi_view(void);
