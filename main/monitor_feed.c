#include "monitor_feed.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "monitor_parse.h"
#include "monitor_wifi.h"
#include "nvs.h"

#define BASE_URL "https://codex-reset.com"
#define MAX_BODY (256 * 1024)
#define MIN_REQUEST_GAP 61

static const char *TAG = "monitor_feed";
static monitor_feed_view_t s_view;
static SemaphoreHandle_t s_mutex;
static nvs_handle_t s_store;
static char *s_body;

typedef struct {
    const char *path;
    unsigned interval;
    bool (*parse)(const char *, int64_t, monitor_data_t *);
    int64_t next;
    unsigned failures;
} endpoint_t;

typedef struct {
    char *body;
    size_t used;
    int64_t published;
    int64_t retry_seconds;
} response_t;

static void *json_malloc(size_t size)
{
    return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
}

static int64_t retry_delay(const char *value)
{
    char *end;
    long seconds = strtol(value, &end, 10);
    if (end != value && *end == '\0' && seconds >= 0) {
        return seconds;
    }
    unsigned day, year, hour, minute, second;
    char month[4];
    if (sscanf(value, "%*3s %2u %3s %4u %2u:%2u:%2u GMT",
               &day, month, &year, &hour, &minute, &second) != 6) {
        return 0;
    }
    const char *names = "JanFebMarAprMayJunJulAugSepOctNovDec";
    for (unsigned i = 0; i < 12; ++i) {
        if (strncmp(names + i * 3, month, 3) == 0) {
            char iso[32];
            snprintf(iso, sizeof(iso), "%04u-%02u-%02uT%02u:%02u:%02uZ",
                     year, i + 1, day, hour, minute, second);
            return monitor_parse_time(iso) - time(NULL);
        }
    }
    return 0;
}

static esp_err_t on_http(esp_http_client_event_t *event)
{
    response_t *response = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_HEADER) {
        if (strcasecmp(event->header_key, "x-published-checked-at") == 0) {
            response->published = monitor_parse_time(event->header_value);
        } else if (strcasecmp(event->header_key, "retry-after") == 0) {
            response->retry_seconds = retry_delay(event->header_value);
        }
    }
    return ESP_OK;
}

static int64_t uptime(void)
{
    return esp_timer_get_time() / 1000000;
}

static bool fetch(const endpoint_t *endpoint, response_t *response, monitor_data_t *data,
                  int64_t *hold_until)
{
    char url[160];
    snprintf(url, sizeof(url), BASE_URL "%s", endpoint->path);
    response->used = 0;
    response->published = response->retry_seconds = 0;
    esp_http_client_config_t config = {
        .url = url,
        .user_agent = "BOX2-Codex-Monitor/1.0 (+https://github.com/mlpre/esp32_box2)",
        .event_handler = on_http,
        .user_data = response,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 7000,
        .buffer_size = 4096,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        return false;
    }
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_header(client, "Accept-Encoding", "identity");
    esp_err_t err = esp_http_client_open(client, 0);
    int status = 0;
    bool valid = false;
    if (err == ESP_OK) {
        int64_t content_length = esp_http_client_fetch_headers(client);
        status = esp_http_client_get_status_code(client);
        if (status == 429) {
            int64_t delay = response->retry_seconds > MIN_REQUEST_GAP ?
                            response->retry_seconds : MIN_REQUEST_GAP;
            *hold_until = uptime() + delay;
        } else if (status == 200 && content_length <= MAX_BODY) {
            int read;
            int64_t stop = uptime() + 20;
            do {
                size_t room = MAX_BODY + 1 - response->used;
                read = esp_http_client_read(client, response->body + response->used,
                                            room < 4096 ? room : 4096);
                if (read > 0) {
                    response->used += read;
                }
            } while (read > 0 && response->used <= MAX_BODY && uptime() < stop);
            if (read >= 0 && response->used && response->used <= MAX_BODY &&
                esp_http_client_is_complete_data_received(client)) {
                response->body[response->used] = '\0';
                valid = endpoint->parse(response->body, response->published, data);
            }
        }
    }
    esp_http_client_cleanup(client);
    if (valid) {
        ESP_LOGI(TAG, "%s synced (HTTP %d, %u bytes)", endpoint->path, status,
                 (unsigned)response->used);
    } else {
        ESP_LOGW(TAG, "%s sync failed (HTTP %d, %s, %u bytes)", endpoint->path, status,
                 esp_err_to_name(err), (unsigned)response->used);
    }
    return valid;
}

static bool save_cache(const monitor_data_t *cache)
{
    esp_err_t err = nvs_set_blob(s_store, "cache_v2", cache, sizeof(*cache));
    if (err == ESP_OK) {
        err = nvs_commit(s_store);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not store snapshot: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

static void load_cache(monitor_data_t *cache)
{
    size_t size = sizeof(*cache);
    if (nvs_get_blob(s_store, "cache_v2", cache, &size) == ESP_OK &&
        size == sizeof(*cache) && cache->event_count <= MONITOR_EVENT_COUNT) {
        return;
    }

    memset(cache, 0, sizeof(*cache));
    // The previous snapshot appended a 64-byte announcement notification record.
    size = 0;
    if (nvs_get_blob(s_store, "cache_v1", NULL, &size) == ESP_OK &&
        size == sizeof(*cache) + 64) {
        void *legacy = json_malloc(size);
        if (legacy && nvs_get_blob(s_store, "cache_v1", legacy, &size) == ESP_OK) {
            memcpy(cache, legacy, sizeof(*cache));
            if (cache->event_count > MONITOR_EVENT_COUNT) {
                memset(cache, 0, sizeof(*cache));
            }
        }
        free(legacy);
    }
}

static void feed_task(void *arg)
{
    monitor_data_t *cache = arg;
    endpoint_t endpoints[] = {
        { .path = "/api/forecast?tz=Asia%2FShanghai", .interval = 120, .parse = monitor_parse_forecast },
        { .path = "/api/timeline?group=reset", .interval = 120, .parse = monitor_parse_timeline },
        { .path = "/api/status", .interval = 300, .parse = monitor_parse_status },
    };
    response_t response = { .body = s_body };
    bool sntp_started = false;
    int64_t hold_until = 0;
    int64_t last_save = -1800;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(250));
        bool ready = monitor_wifi_ready();
        if (ready && !sntp_started) {
            esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, "pool.ntp.org");
            esp_sntp_setservername(1, "time.cloudflare.com");
            esp_sntp_init();
            sntp_started = true;
        }
        if (!ready || time(NULL) < MONITOR_MIN_EPOCH) {
            continue;
        }
        for (unsigned i = 0; i < sizeof(endpoints) / sizeof(endpoints[0]); ++i) {
            endpoint_t *endpoint = &endpoints[i];
            int64_t now = uptime();
            if (now < endpoint->next || now < hold_until || !monitor_wifi_ready()) {
                continue;
            }
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_view.busy = true;
            xSemaphoreGive(s_mutex);
            const int64_t previous_announcement = cache->last_announced.at;
            const bool had_timeline = cache->timeline_at != 0;
            bool ok = fetch(endpoint, &response, cache, &hold_until);
            if (ok) {
                endpoint->failures = 0;
                endpoint->next = now + endpoint->interval;
                if (endpoint->parse != monitor_parse_status) {
                    cache->checked_at = time(NULL);
                }
                bool timeline_changed = endpoint->parse == monitor_parse_timeline &&
                                        (!had_timeline || previous_announcement != cache->last_announced.at);
                if ((timeline_changed || uptime() - last_save >= 1800) && save_cache(cache)) {
                    last_save = uptime();
                }
            } else {
                if (endpoint->failures < 4) {
                    ++endpoint->failures;
                }
                endpoint->next = now + (MIN_REQUEST_GAP << endpoint->failures);
            }
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            if (ok) {
                s_view.data = *cache;
            }
            s_view.failed = endpoints[0].failures || endpoints[1].failures;
            s_view.busy = false;
            xSemaphoreGive(s_mutex);
        }
    }
}

esp_err_t monitor_feed_start(void)
{
    s_mutex = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_mutex, ESP_ERR_NO_MEM, TAG, "allocate feed mutex");
    ESP_RETURN_ON_ERROR(nvs_open("monitor_feed", NVS_READWRITE, &s_store), TAG, "open snapshot store");
    cJSON_Hooks hooks = { .malloc_fn = json_malloc, .free_fn = free };
    cJSON_InitHooks(&hooks);
    monitor_data_t *cache = json_malloc(sizeof(*cache));
    ESP_RETURN_ON_FALSE(cache, ESP_ERR_NO_MEM, TAG, "allocate feed cache");
    load_cache(cache);
    s_view.data = *cache;
    s_body = json_malloc(MAX_BODY + 1);
    if (!s_body || xTaskCreate(feed_task, "monitor_feed", 10240, cache, 4, NULL) != pdPASS) {
        free(s_body);
        free(cache);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void monitor_feed_snapshot(monitor_feed_view_t *out)
{
    if (s_mutex) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        *out = s_view;
        xSemaphoreGive(s_mutex);
    }
}
