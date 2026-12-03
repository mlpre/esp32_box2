#pragma once
#include "esp_err.h"
#include "monitor_data.h"

typedef struct {
    monitor_data_t data;
    bool busy;
    bool failed;
} monitor_feed_view_t;

esp_err_t monitor_feed_start(void);
void monitor_feed_snapshot(monitor_feed_view_t *out);
