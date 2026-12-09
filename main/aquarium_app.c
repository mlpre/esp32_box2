#include "aquarium.h"
#include "box2_board.h"
#include "box2_config.h"
#include "box2_lcd.h"
#include "box2_motion.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "aquarium";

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
        ESP_LOGI(TAG, "Keys Q=%d L=%d M=%d R=%d, help=%d light=%d pump=%d",
                 (actions & AQUARIUM_KEY_Q) != 0, (actions & AQUARIUM_KEY_L) != 0,
                 (actions & AQUARIUM_KEY_M) != 0, (actions & AQUARIUM_KEY_R) != 0,
                 tank->help_open, (int)tank->lighting, tank->pump_on);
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

    aquarium_t tank;
    aquarium_init(&tank, background);
    const TickType_t frame_period = pdMS_TO_TICKS(AQUARIUM_FRAME_MS);
    TickType_t last_wake = xTaskGetTickCount();
    const int64_t start_us = esp_timer_get_time();
    unsigned rendered = 0;
    unsigned samples = 0;
    unsigned missed = 0;
    bool reported = false;
    while (true)
    {
        sample_keys(&tank, board_ready);
        box2_motion_state_t motion;
        const bool sampled = motion_ready && box2_motion_read(&motion) == ESP_OK;
        if (sampled)
        {
            const int acceleration_mg[] = {motion.x_mg, motion.y_mg, motion.z_mg};
            if (!tank.has_gravity)
            {
                ESP_LOGI(TAG, "First acceleration sample: x=%d y=%d z=%d mg",
                         motion.x_mg, motion.y_mg, motion.z_mg);
            }
            aquarium_update(&tank, acceleration_mg);
        }
        else
        {
            aquarium_update(&tank, NULL);
        }
        aquarium_draw(&tank, background, frame);
        const esp_err_t err = box2_lcd_draw_bitmap(0, 0, BOX2_LCD_WIDTH, BOX2_LCD_HEIGHT, frame);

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
