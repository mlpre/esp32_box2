#pragma once
#include <stdbool.h>
#include <stdint.h>

#define MONITOR_MIN_EPOCH INT64_C(1735689600)
#define MONITOR_EVENT_COUNT 4
#define MONITOR_FRESH_SECONDS 360
#define MONITOR_STATUS_FRESH_SECONDS 900

typedef enum {
    EVENT_NONE,
    EVENT_RESET,
    EVENT_BANKED,
    EVENT_BANKED_ARRIVING,
    EVENT_BANKED_AVAILABLE,
    EVENT_BANKED_UPDATE,
} monitor_event_kind_t;

typedef enum {
    STATUS_UNKNOWN,
    STATUS_NORMAL,
    STATUS_DEGRADED,
    STATUS_OUTAGE,
    STATUS_MAINTENANCE,
} monitor_service_t;

typedef struct {
    int64_t at;
    monitor_event_kind_t kind;
    bool global;
    char id[48];
    char summary[184];
} monitor_event_t;

typedef struct {
    int64_t at;
    int64_t start;
    int64_t end;
    int64_t target;
    bool deadline;
    bool expired;
    char summary[184];
} monitor_watch_t;

typedef struct {
    int64_t forecast_at;
    int64_t timeline_at;
    int64_t status_at;
    int64_t last_reset;
    int64_t checked_at;
    int odds24;
    int odds48;
    char confidence[16];
    monitor_watch_t watch;
    monitor_event_t events[MONITOR_EVENT_COUNT];
    monitor_event_t last_announced;
    unsigned event_count;
    monitor_service_t service;
} monitor_data_t;

static inline bool monitor_is_fresh(int64_t stamp, int64_t now, int limit)
{
    return stamp > 0 && now >= MONITOR_MIN_EPOCH && now - stamp < limit && stamp - now <= 60;
}
