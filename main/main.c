#include "box2_board.h"
#include "box2_lcd.h"
#include "box2_motion.h"
#include "control.h"
#include "usb.h"
#include "wireless.h"
#include "screen.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MODE_REQUEST 0x424f5832u
#define SCREEN_TIMEOUT_MS 10000
#define MOTION_POLL_MS 40
#define MOTION_RETRY_MS 3000
static RTC_NOINIT_ATTR struct
{
    uint32_t magic;
    uint16_t light_ms;
    uint16_t hid;
} next_boot;
static int64_t screen_off_at;
static bool hid, display, info;
static board_state_t board;
static int countdown = -1;

static void leave_mode(bool target_hid, bool shutdown)
{
    control_stop("STOPPED");
    usb_shutdown();
    wireless_stop();
    if (display)
        box2_lcd_set_backlight(0);
    if (shutdown)
        board_power_off();
    // Q changes mode via a software reset. Carry over the display timer so
    // switching modes in the dark cannot flash the panel or wake it.
    int64_t remaining = screen_off_at - now_ms();
    next_boot.light_ms = remaining > 0 ? remaining : 0;
    next_boot.hid = target_hid;
    next_boot.magic = MODE_REQUEST;
    esp_restart();
}

static bool waiting = true;
static uint8_t candidate, keys;
static int64_t changed, pressed;

static void check_buttons(int64_t now)
{
    uint8_t buttons = board.keys & (KEY_Q | KEY_M | KEY_R);
    if (buttons != candidate)
    {
        changed = now;
        candidate = buttons;
        return;
    }
    if (now - changed < 30)
        return;
    if (waiting)
    {
        if (!candidate)
        {
            waiting = false;
            keys = 0;
        }
        return;
    }
    if (candidate != keys)
    {
        uint8_t previous = keys;
        keys = candidate;
        if (!keys)
        {
            if (previous == KEY_M && countdown == 0)
                leave_mode(false, true);
            if (previous == KEY_Q)
                leave_mode(!hid, false);
            if (previous == KEY_R)
                info = !info;
            countdown = -1;
            return;
        }
        if (previous || (keys & (keys - 1)))
        {
            waiting = true;
            countdown = -1;
            return;
        }
        pressed = now;
        if (keys == KEY_M)
            control_stop("POWER OFF");
    }
    if (keys == KEY_M)
        countdown = (now - pressed >= 3000) ? 0 : 3 - (now - pressed) / 1000;
}

void app_main(void)
{
    bool switching = esp_reset_reason() == ESP_RST_SW && next_boot.magic == MODE_REQUEST;
    hid = switching && next_boot.hid;
    int initial_light_ms = switching ? next_boot.light_ms : SCREEN_TIMEOUT_MS;
    next_boot.magic = 0;
    if (box2_board_init() != ESP_OK)
    {
        usb_restore_serial();
        ESP_LOGE("BOX2", "Board initialization failed. Serial recovery only.");
        return;
    }
    board_check_wake();
    if (!hid && esp_reset_reason() != ESP_RST_POWERON)
        usb_restore_serial();
    display = box2_lcd_init() == ESP_OK;
    bool motion_ready = box2_motion_init() == ESP_OK;
    if (hid)
    {
        // The Serial/JTAG console no longer has a PHY when the OTG driver starts.
        esp_log_level_set("*", ESP_LOG_NONE);
        if (!display || usb_start() != ESP_OK)
            esp_restart();
        wireless_start();
    }
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    int64_t sample = 0, refresh = 0, log = 0;
    screen_off_at = now_ms() + initial_light_ms;
    int64_t motion_at = now_ms() + (motion_ready ? MOTION_POLL_MS : MOTION_RETRY_MS);
    unsigned motion_errors = 0;
    bool backlight_on = false;
    bool healthy = false;
    uint8_t reported = 255;
    while (true)
    {
        esp_task_wdt_reset();
        int64_t now = now_ms();
        if (now >= sample)
        {
            sample = now + 8;
            healthy = board_poll(&board) == ESP_OK;
            if (healthy)
            {
                check_buttons(now);
            }
            else
            {
                waiting = true;
                countdown = -1;
                control_stop("IO FAULT");
                sample = now + 200;
            }
        }
        if (display && now >= motion_at)
        {
            bool moving = false;
            if (!motion_ready)
            {
                motion_ready = box2_motion_init() == ESP_OK;
                motion_errors = 0;
                screen_off_at = now + SCREEN_TIMEOUT_MS;
            }
            else if (box2_motion_poll(&moving) == ESP_OK)
            {
                motion_errors = 0;
                if (moving)
                    screen_off_at = now + SCREEN_TIMEOUT_MS;
            }
            else if (++motion_errors >= 3)
                motion_ready = false;

            // Keep the UI usable during a sensor fault, without assigning a wake key.
            motion_at = now + (motion_ready ? MOTION_POLL_MS : MOTION_RETRY_MS);
            if (!backlight_on && (moving || !motion_ready))
                refresh = now;
        }
        if (hid)
        {
            control_tick(healthy && display && !waiting && !(candidate & (KEY_Q | KEY_M)));
            usb_poll();
            wireless_poll();
        }
        else if (now >= log || board.keys != reported)
        {
            log = now + 3000;
            reported = board.keys;
            ESP_LOGI("BOX2", "SERIAL io=%04x keys=%02x lcd=%d ready=%d battery=%d mV", board.raw,
                     board.keys, display, healthy && !waiting, board.mv);
        }
        if (display && now >= refresh)
        {
            refresh = now + 200;
            bool awake = !motion_ready || now < screen_off_at;
            if (awake)
            {
                if (motion_ready && refresh > screen_off_at)
                    refresh = screen_off_at;
                display = screen_draw(&board, hid, info, countdown, waiting, motion_ready);
                if (!display)
                    control_stop("LCD FAULT");
            }
            if (display && awake != backlight_on && box2_lcd_set_backlight(awake ? 100 : 0) == ESP_OK)
                backlight_on = awake;
        }
        vTaskDelay(pdMS_TO_TICKS(hid ? 2 : 8));
    }
}
