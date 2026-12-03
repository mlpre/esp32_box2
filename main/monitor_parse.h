#pragma once
#include "monitor_data.h"

int64_t monitor_parse_time(const char *text);
bool monitor_parse_forecast(const char *body, int64_t published, monitor_data_t *data);
bool monitor_parse_timeline(const char *body, int64_t published, monitor_data_t *data);
bool monitor_parse_status(const char *body, int64_t published, monitor_data_t *data);
