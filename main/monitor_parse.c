#include "monitor_parse.h"
#include <stdio.h>
#include <string.h>
#include "cJSON.h"

static const cJSON *field(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}

static const char *str(const cJSON *obj, const char *key)
{
    const char *value = cJSON_GetStringValue(field(obj, key));
    return value ? value : "";
}

static bool is(const cJSON *obj, const char *key, const char *value)
{
    return strcmp(str(obj, key), value) == 0;
}

int64_t monitor_parse_time(const char *text)
{
    int year, month, day, hour = 0, minute = 0, second = 0, length = 0;
    if (sscanf(text, "%4d-%2d-%2d%n", &year, &month, &day, &length) != 3 ||
        length != 10 || year < 1970 || year > 2199 || month < 1 || month > 12) {
        return 0;
    }
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const int days_per_month[] = {31, 28 + leap, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (day < 1 || day > days_per_month[month - 1]) {
        return 0;
    }
    int offset = 0;
    if (text[10]) {
        if (sscanf(text + 10, "T%2d:%2d:%2d%n", &hour, &minute, &second, &length) != 3 ||
            length != 9 || hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
            second < 0 || second > 59) {
            return 0;
        }
        const char *zone = text + 10 + length;
        if (*zone == '.') {
            do {
                ++zone;
            } while (*zone >= '0' && *zone <= '9');
        }
        if (*zone == '+' || *zone == '-') {
            int h, m;
            if (sscanf(zone + 1, "%2d:%2d%n", &h, &m, &length) != 2 ||
                length != 5 || zone[6] || h < 0 || h > 23 || m < 0 || m > 59) {
                return 0;
            }
            offset = (*zone == '-' ? -1 : 1) * (h * 3600 + m * 60);
        } else if (*zone != 'Z' || zone[1]) {
            return 0;
        }
    }
    const int prev = year - 1;
    int64_t days = (year - 1970) * 365 + prev / 4 - prev / 100 + prev / 400 - 477;
    for (int i = 0; i < month - 1; i++) {
        days += days_per_month[i];
    }
    return (days + day - 1) * 86400 + hour * 3600 + minute * 60 + second - offset;
}

static void summary_copy(char *out, size_t size, const char *text)
{
    size_t n = 0;
    while (*text && n + 1 < size) {
        if (strncmp(text, "https://", 8) == 0 || strncmp(text, "http://", 7) == 0) {
            text += strcspn(text, " \r\n\t");
            continue;
        }
        unsigned char ch = (unsigned char)*text++;
        if (ch >= 128) {
            if (ch == 0xe2 && (unsigned char)text[0] == 0x80) {
                switch ((unsigned char)text[1]) {
                case 0x98: case 0x99: ch = '\''; break;
                case 0x9c: case 0x9d: ch = '"'; break;
                case 0x93: case 0x94: ch = '-'; break;
                default: break;
                }
            }
            while (((unsigned char)*text & 0xc0) == 0x80) {
                ++text;
            }
        }
        if (ch < 32 || ch >= 127) {
            ch = ' ';
        }
        if (ch != ' ' || (n && out[n - 1] != ' ')) {
            out[n++] = (char)ch;
        }
    }
    if (n && out[n - 1] == ' ') {
        --n;
    }
    out[n] = '\0';
}

static bool percent(const cJSON *obj, const char *key, int *out)
{
    const cJSON *value = field(obj, key);
    if (!cJSON_IsNumber(value) || !(value->valuedouble >= 0 && value->valuedouble <= 100)) {
        return false;
    }
    *out = (int)(value->valuedouble + 0.5);
    return true;
}

bool monitor_parse_forecast(const char *body, int64_t published, monitor_data_t *data)
{
    cJSON *root = cJSON_ParseWithOpts(body, NULL, true);
    const cJSON *probabilities = field(root, "probabilities");
    int odds24, odds48;
    int64_t timestamp = published ? published : monitor_parse_time(str(root, "updated_at"));
    bool valid = timestamp && timestamp >= data->forecast_at &&
                 percent(probabilities, "rounded_24h", &odds24) &&
                 percent(probabilities, "rounded_48h", &odds48);
    if (valid) {
        data->forecast_at = timestamp;
        data->odds24 = odds24;
        data->odds48 = odds48;
        snprintf(data->confidence, sizeof(data->confidence), "%s", str(root, "confidence"));
        data->last_reset = monitor_parse_time(str(root, "last_reset_at"));
        const cJSON *alert = field(root, "latest_alert");
        const cJSON *watch = alert;
        if (!cJSON_IsObject(alert)) {
            watch = field(root, "official_signal");
        }
        monitor_watch_t parsed = {0};
        if (is(alert, "kind", "watch") || (!cJSON_IsObject(alert) && cJSON_IsObject(watch))) {
            const cJSON *window = field(watch, "window");
            parsed.at = monitor_parse_time(str(watch, alert == watch ? "source_at" : "at"));
            parsed.start = monitor_parse_time(str(window, "start_at"));
            parsed.end = monitor_parse_time(str(window, "end_at"));
            parsed.target = monitor_parse_time(str(window, "target_at"));
            parsed.deadline = is(window, "target_kind", "deadline");
            parsed.expired = is(watch, "state", "expired");
            summary_copy(parsed.summary, sizeof(parsed.summary), str(watch, "summary"));
        }
        data->watch = parsed;
    }
    cJSON_Delete(root);
    return valid;
}

static monitor_event_kind_t event_kind(const cJSON *item)
{
    if (is(item, "group", "reset") && is(item, "announcement_state", "announced")) {
        return EVENT_RESET;
    }
    if (!is(item, "group", "credits")) {
        return EVENT_NONE;
    }
    if (is(item, "banked_state", "available")) {
        return EVENT_BANKED_AVAILABLE;
    }
    if (is(item, "banked_state", "arriving")) {
        return EVENT_BANKED_ARRIVING;
    }
    if (is(item, "banked_state", "announced") || cJSON_IsTrue(field(item, "banked_grant"))) {
        return EVENT_BANKED;
    }
    return EVENT_BANKED_UPDATE;
}

static bool newer(const monitor_event_t *a, const monitor_event_t *b)
{
    return a->at > b->at || (a->at == b->at && strcmp(a->id, b->id) > 0);
}

bool monitor_parse_timeline(const char *body, int64_t published, monitor_data_t *data)
{
    cJSON *root = cJSON_ParseWithOpts(body, NULL, true);
    const cJSON *events = field(root, "events");
    int64_t timestamp = published ? published : monitor_parse_time(str(root, "updated_at"));
    bool valid = cJSON_IsArray(events) && timestamp && timestamp >= data->timeline_at;
    if (valid) {
        data->timeline_at = timestamp;
        data->event_count = 0;
        memset(&data->last_announced, 0, sizeof(data->last_announced));
        memset(data->events, 0, sizeof(data->events));
        const cJSON *item;
        cJSON_ArrayForEach(item, events) {
            monitor_event_t event = {0};
            event.kind = event_kind(item);
            event.at = monitor_parse_time(str(item, "announced_at"));
            event.global = is(item, "scope", "global");
            const char *id = str(item, "id");
            if (!event.kind || !event.at || !*id || strlen(id) >= sizeof(event.id)) {
                continue;
            }
            strcpy(event.id, id);
            summary_copy(event.summary, sizeof(event.summary), str(item, "summary"));
            if (event.kind == EVENT_RESET && newer(&event, &data->last_announced)) {
                data->last_announced = event;
            }
            unsigned pos = 0;
            bool duplicate = false;
            for (unsigned i = 0; i < data->event_count; ++i) {
                duplicate |= strcmp(data->events[i].id, event.id) == 0;
                pos += newer(&data->events[i], &event);
            }
            if (duplicate || pos == MONITOR_EVENT_COUNT) {
                continue;
            }
            if (data->event_count < MONITOR_EVENT_COUNT) {
                ++data->event_count;
            }
            if (pos + 1 < data->event_count) {
                memmove(&data->events[pos + 1], &data->events[pos],
                        (data->event_count - 1 - pos) * sizeof(event));
            }
            data->events[pos] = event;
        }
    }
    cJSON_Delete(root);
    return valid;
}

bool monitor_parse_status(const char *body, int64_t published, monitor_data_t *data)
{
    cJSON *root = cJSON_ParseWithOpts(body, NULL, true);
    const cJSON *current = field(root, "current");
    if (!cJSON_IsObject(current)) {
        current = root;
    }
    const char *status = str(current, "codex");
    const int64_t checked = monitor_parse_time(str(root, "checked_at"));
    int64_t timestamp = checked ? checked : published;
    bool valid = *status && timestamp && timestamp >= data->status_at &&
                 !cJSON_IsTrue(field(root, "stale"));
    if (valid) {
        data->status_at = timestamp;
        if (strcmp(status, "operational") == 0) {
            data->service = STATUS_NORMAL;
        } else if (strstr(status, "outage")) {
            data->service = STATUS_OUTAGE;
        } else if (strstr(status, "maintenance")) {
            data->service = STATUS_MAINTENANCE;
        } else if (strstr(status, "degrad") || cJSON_IsTrue(field(current, "degraded"))) {
            data->service = STATUS_DEGRADED;
        } else {
            data->service = STATUS_UNKNOWN;
        }
    }
    cJSON_Delete(root);
    return valid;
}
