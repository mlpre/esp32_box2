#include "aquarium.h"
#include "box2_audio.h"
#include "box2_board.h"
#include "box2_config.h"
#include "box2_lcd.h"
#include "box2_motion.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <string.h>

static const char *TAG = "aquarium";

static void listen_for_taps(void *argument)
{
    TaskHandle_t aquarium = argument;
    int16_t pcm[192];
    float noise = 350;
    int cooldown = 0;
    unsigned windows = 0;
    while (true)
    {
        if (box2_audio_read(pcm, sizeof(pcm) / sizeof(pcm[0])) != ESP_OK)
        {
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        int low = pcm[0];
        int high = pcm[0];
        for (size_t i = 1; i < sizeof(pcm) / sizeof(pcm[0]); ++i)
        {
            low = pcm[i] < low ? pcm[i] : low;
            high = pcm[i] > high ? pcm[i] : high;
        }
        const int range = high - low;
        if (windows < 100 && ++windows == 100)
        {
            ESP_LOGI(TAG, "Tap microphone: 100 acoustic windows received");
        }
        if (cooldown > 0)
        {
            --cooldown;
        }
        else if (windows > 30 && range > 1100 && range > noise * 3.4f)
        {
            xTaskNotify(aquarium, 1, eSetBits);
            cooldown = 9;
        }
        noise += ((float)range - noise) * .025f;
    }
}

typedef struct
{
    nvs_handle_t nvs;
    QueueHandle_t queue;
    aquarium_save_t written;
} aquarium_storage_t;

static void save_aquarium(void *argument)
{
    aquarium_storage_t *storage = argument;
    aquarium_save_t next;
    while (true)
    {
        if (xQueueReceive(storage->queue, &next, portMAX_DELAY) != pdTRUE ||
            memcmp(&next, &storage->written, sizeof(next)) == 0)
        {
            continue;
        }
        esp_err_t err = nvs_set_blob(storage->nvs, "reef_v1", &next, sizeof(next));
        if (err == ESP_OK)
        {
            err = nvs_commit(storage->nvs);
        }
        if (err == ESP_OK)
        {
            storage->written = next;
        }
        else
        {
            ESP_LOGW(TAG, "Could not save the reef: %s", esp_err_to_name(err));
        }
    }
}

static void open_storage(aquarium_t *tank, aquarium_storage_t *storage)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK)
    {
        err = nvs_open("aquarium", NVS_READWRITE, &storage->nvs);
    }
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "Aquarium storage unavailable: %s", esp_err_to_name(err));
        return;
    }
    aquarium_save_t saved;
    size_t size = sizeof(saved);
    if (nvs_get_blob(storage->nvs, "reef_v1", &saved, &size) == ESP_OK && size == sizeof(saved))
    {
        aquarium_restore(tank, &saved);
        ESP_LOGI(TAG, "Aquarium restored: discoveries=0x%02x layout=%u", tank->save.findings, tank->save.reef_style);
    }
    storage->written = tank->save;
    storage->queue = xQueueCreate(1, sizeof(aquarium_save_t));
    if (!storage->queue || xTaskCreate(save_aquarium, "reef_save", 3072, storage, 1, NULL) != pdPASS)
    {
        if (storage->queue)
        {
            vQueueDelete(storage->queue);
            storage->queue = NULL;
        }
        nvs_close(storage->nvs);
        ESP_LOGW(TAG, "Could not start aquarium storage task");
    }
}

static void sample_keys(aquarium_t *tank, bool board_ready)
{
    box2_board_state_t board;
    const bool valid = board_ready && box2_board_read_state(&board, false) == ESP_OK;
    uint8_t down = 0;
    if (valid)
    {
        down = (board.q_pressed ? AQUARIUM_KEY_Q : 0) |
               (board.left_pressed ? AQUARIUM_KEY_L : 0) |
               (board.middle_pressed ? AQUARIUM_KEY_M : 0) |
               (board.right_pressed ? AQUARIUM_KEY_R : 0);
    }
    const uint8_t actions = aquarium_handle_keys(tank, down, valid);
    if (actions != 0)
    {
        ESP_LOGI(TAG, "Keys Q=%d L=%d M=%d R=%d, lure=%d light=%d pump=%d",
                 (actions & AQUARIUM_KEY_Q) != 0, (actions & AQUARIUM_KEY_L) != 0,
                 (actions & AQUARIUM_KEY_M) != 0, (actions & AQUARIUM_KEY_R) != 0,
                 tank->lure_seconds > 0, (int)tank->lighting, tank->pump_on);
    }
}

void app_main(void)
{
    const bool board_ready = box2_board_init() == ESP_OK;
    const bool motion_ready = board_ready && box2_motion_init(box2_board_i2c_bus()) == ESP_OK;
    if (!motion_ready)
    {
        ESP_LOGW(TAG, "Motion sensor unavailable; continuing with idle animation");
    }
    ESP_ERROR_CHECK(box2_lcd_init());
    const size_t frame_bytes = BOX2_LCD_WIDTH * BOX2_LCD_HEIGHT * sizeof(uint16_t);
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    uint16_t *background = heap_caps_malloc(frame_bytes, caps);
    uint16_t *frame = heap_caps_aligned_alloc(64, frame_bytes, caps);
    if (!background || !frame)
    {
        heap_caps_free(background);
        heap_caps_free(frame);
        ESP_LOGE(TAG, "Could not allocate aquarium buffers");
        return;
    }

    static aquarium_t tank;
    aquarium_init(&tank, background);
    static aquarium_storage_t storage;
    open_storage(&tank, &storage);
    if (board_ready && box2_audio_init(box2_board_i2c_bus()) == ESP_OK)
    {
        if (xTaskCreatePinnedToCore(listen_for_taps, "reef_taps", 3072, xTaskGetCurrentTaskHandle(), 3, NULL, 1) != pdPASS)
        {
            ESP_LOGW(TAG, "Could not start microphone sampling");
        }
    }
    else
    {
        ESP_LOGW(TAG, "Tap microphone unavailable");
    }
    const TickType_t frame_period = pdMS_TO_TICKS(AQUARIUM_FRAME_MS);
    TickType_t last_wake = xTaskGetTickCount();
    TickType_t last_save = last_wake;
    const int64_t start_us = esp_timer_get_time();
    unsigned rendered = 0;
    unsigned samples = 0;
    unsigned missed = 0;
    bool reported = false;
    while (true)
    {
        sample_keys(&tank, board_ready);
        uint32_t acoustic_events = 0;
        xTaskNotifyWait(0, UINT32_MAX, &acoustic_events, 0);
        const bool zero_waiting = tank.motion.zero_state == AQUARIUM_ZERO_WAITING;
        const bool acoustic_peak = acoustic_events != 0 && !zero_waiting &&
                                   !(tank.last_key_sample & AQUARIUM_KEY_Q);
        box2_motion_state_t motion;
        const bool sampled = motion_ready && box2_motion_read(&motion) == ESP_OK;
        if (sampled)
        {
            const int acceleration_mg[] = {motion.x_mg, motion.y_mg, motion.z_mg};
            if (!tank.motion.ready)
            {
                ESP_LOGI(TAG, "First acceleration sample: x=%d y=%d z=%d mg",
                         motion.x_mg, motion.y_mg, motion.z_mg);
            }
            aquarium_update(&tank, acceleration_mg, acoustic_peak);
        }
        else
        {
            aquarium_update(&tank, NULL, acoustic_peak);
        }
        if (zero_waiting && tank.motion.zero_state == AQUARIUM_ZERO_SET)
        {
            ESP_LOGI(TAG, "Q double-click: tilt zero set");
        }
        else if (zero_waiting && tank.motion.zero_state == AQUARIUM_ZERO_TIMEOUT)
        {
            ESP_LOGW(TAG, "Q double-click: no steady pose for tilt calibration");
        }
        if (tank.knock_ripple > 1.62f)
        {
            ESP_LOGI(TAG, "Double tap confirmed by accelerometer and microphone");
        }
        aquarium_draw(&tank, background, frame);
        const esp_err_t err = box2_lcd_draw_bitmap(0, 0, BOX2_LCD_WIDTH, BOX2_LCD_HEIGHT, frame);

        const TickType_t now = xTaskGetTickCount();
        if (storage.queue && now - last_save >= pdMS_TO_TICKS(5000))
        {
            last_save = now;
            xQueueOverwrite(storage.queue, &tank.save);
        }

        if (!reported)
        {
            samples += sampled;
            rendered += err == ESP_OK;
            if (rendered == 120)
            {
                const int64_t elapsed_us = esp_timer_get_time() - start_us;
                ESP_LOGI(TAG, "Animation running: %u frames in %lld ms, %u sensor samples, %u late frames",
                         rendered, (long long)(elapsed_us / 1000), samples, missed);
                reported = true;
            }
        }
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "LCD refresh failed: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (xTaskDelayUntil(&last_wake, frame_period) == pdFALSE)
        {
            missed += !reported;
            vTaskDelay(1);
            last_wake = xTaskGetTickCount();
        }
    }
}
