#include <time.h>
#include "box2.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "monitor_feed.h"
#include "monitor_screen.h"
#include "monitor_wifi.h"
#include "nvs_flash.h"

#define SCREEN_IDLE_MS 300000
#define MOTION_SAMPLE_MS 100
#define MOTION_THRESHOLD_MG 85

static const char *TAG = "box2_monitor";

typedef struct {
    bool has_reference;
    box2_motion_state_t reference;
} motion_detector_t;

static bool motion_detected(motion_detector_t *motion, const box2_motion_state_t *sample)
{
    if (!motion->has_reference) {
        motion->reference = *sample;
        motion->has_reference = true;
        return false;
    }
    int dx = sample->x_mg - motion->reference.x_mg;
    int dy = sample->y_mg - motion->reference.y_mg;
    int dz = sample->z_mg - motion->reference.z_mg;
    if (dx * dx + dy * dy + dz * dz < MOTION_THRESHOLD_MG * MOTION_THRESHOLD_MG) {
        return false;
    }
    motion->reference = *sample;
    return true;
}

static monitor_screen_state_t screen_state(monitor_wifi_state_t wifi, const monitor_feed_view_t *feed,
                                           int64_t now, bool startup_error)
{
    switch (wifi) {
    case WIFI_VIEW_SETUP: return SCREEN_SETUP;
    case WIFI_VIEW_SETUP_JOINING: return SCREEN_JOINING;
    case WIFI_VIEW_SETUP_FAILED: return SCREEN_JOIN_FAILED;
    case WIFI_VIEW_OFFLINE: return SCREEN_OFFLINE;
    case WIFI_VIEW_CONNECTING: return startup_error ? SCREEN_OFFLINE : SCREEN_CONNECTING;
    default: break;
    }
    if (feed->failed || startup_error) {
        return SCREEN_STALE;
    }
    if (feed->busy || !feed->data.checked_at || now < MONITOR_MIN_EPOCH) {
        return SCREEN_SYNCING;
    }
    if (!monitor_is_fresh(feed->data.forecast_at, now, MONITOR_FRESH_SECONDS) ||
        !monitor_is_fresh(feed->data.timeline_at, now, MONITOR_FRESH_SECONDS)) {
        return SCREEN_STALE;
    }
    return SCREEN_READY;
}

void app_main(void)
{
    ESP_ERROR_CHECK(box2_board_init());
    ESP_ERROR_CHECK(box2_lcd_init());
    uint16_t *pixels = heap_caps_malloc(MONITOR_SCREEN_WIDTH * MONITOR_SCREEN_HEIGHT * sizeof(*pixels),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(pixels ? ESP_OK : ESP_ERR_NO_MEM);

    bool motion_ready = box2_motion_init(box2_board_i2c_bus()) == ESP_OK;
    if (!motion_ready) {
        ESP_LOGW(TAG, "Motion sensor unavailable; display will stay on");
    }

    esp_err_t err = nvs_flash_init();
    ESP_ERROR_CHECK_WITHOUT_ABORT(err);
    bool feed_ok = err == ESP_OK && monitor_feed_start() == ESP_OK;
    bool wifi_ok = err == ESP_OK && monitor_wifi_start() == ESP_OK;
    bool startup_error = !feed_ok || !wifi_ok;
    if (startup_error) {
        ESP_LOGE(TAG, "Monitor startup failed (Wi-Fi=%d, feed=%d)", wifi_ok, feed_ok);
    }

    static monitor_feed_view_t feed;
    monitor_screen_view_t view = {0};
    motion_detector_t motion = {0};
    TickType_t last_draw = 0, last_motion = 0, last_activity = xTaskGetTickCount();
    bool screen_on = true;
    monitor_screen_state_t last_state = SCREEN_CONNECTING;

    for (;;) {
        TickType_t tick = xTaskGetTickCount();
        bool activity = false;
        if (motion_ready && tick - last_motion >= pdMS_TO_TICKS(MOTION_SAMPLE_MS)) {
            last_motion = tick;
            box2_motion_state_t sample;
            if (box2_motion_read(&sample) == ESP_OK) {
                activity = motion_detected(&motion, &sample);
            }
        }

        if (activity) {
            last_activity = tick;
        }

        if (screen_on && motion.has_reference &&
            tick - last_activity >= pdMS_TO_TICKS(SCREEN_IDLE_MS)) {
            if (box2_lcd_set_backlight(0) == ESP_OK) {
                screen_on = false;
                ESP_LOGI(TAG, "Display off after %d ms idle", SCREEN_IDLE_MS);
            }
        }
        if (screen_on || activity) {
            monitor_wifi_view_t wifi = monitor_wifi_view();
            monitor_feed_snapshot(&feed);
            view.now = time(NULL);
            view.state = screen_state(wifi.state, &feed, view.now, startup_error);
            view.ap_name = wifi.ap_name;
            view.ap_password = wifi.ap_password;
            if (!screen_on || last_state != view.state ||
                tick - last_draw >= pdMS_TO_TICKS(1000)) {
                monitor_screen_render(pixels, &feed.data, &view);
                ESP_ERROR_CHECK_WITHOUT_ABORT(box2_lcd_draw_bitmap(
                    0, 0, MONITOR_SCREEN_WIDTH, MONITOR_SCREEN_HEIGHT, pixels));
                last_draw = tick;
                last_state = view.state;
            }
            if (!screen_on && box2_lcd_set_backlight(100) == ESP_OK) {
                screen_on = true;
                ESP_LOGI(TAG, "Display on");
            }
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}
