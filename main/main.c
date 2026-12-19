#include "box2_board.h"
#include "box2_lcd.h"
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

#define HID_REQUEST 0x424f5832u
static RTC_NOINIT_ATTR uint32_t next_boot;
static bool hid, display, info;
static board_state_t board;
static uint32_t shown;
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
    next_boot = target_hid ? HID_REQUEST : 0;
    esp_restart();
}

static bool waiting = true;
static uint8_t candidate, keys;
static int64_t changed, pressed;
static uint32_t approval;

static void check_buttons(int64_t now)
{
    if (board.keys != candidate)
    {
        changed = now;
        candidate = board.keys;
        // Stop on first edge, without waiting for release or for the display.
        control_view_t view = control_view();
        approval = candidate == KEY_L && view.pending && view.ticket == shown ? shown : 0;
        if ((candidate & KEY_L) && view.owner)
        {
            control_stop("LOCAL STOP");
            // An emergency stop must never also approve a new request.
            waiting = true;
            approval = 0;
        }
        if (candidate & (KEY_Q | KEY_M))
            control_stop("LOCKED");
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
            approval = 0;
            return;
        }
        if (previous || (keys & (keys - 1)))
        {
            waiting = true;
            approval = 0;
            countdown = -1;
            control_stop("LOCKED");
            return;
        }
        pressed = now;
        if (keys == KEY_M)
            control_stop("POWER OFF");
    }
    if (keys == KEY_M)
        countdown = (now - pressed >= 3000) ? 0 : 3 - (now - pressed) / 1000;
    if (keys == KEY_L && approval && now - pressed >= 1000)
    {
        if (approval == shown)
            control_grant(approval);
        approval = 0;
    }
}

void app_main(void)
{
    hid = esp_reset_reason() == ESP_RST_SW && next_boot == HID_REQUEST;
    next_boot = 0;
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
                check_buttons(now);
            else
            {
                waiting = true;
                approval = 0;
                countdown = -1;
                control_stop("IO FAULT");
                sample = now + 200;
            }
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
            display = screen_draw(&board, hid, info, countdown, waiting);
            control_view_t s = control_view();
            shown = display && s.pending ? s.ticket : 0;
            if (!display)
                control_stop("LCD FAULT");
        }
        vTaskDelay(pdMS_TO_TICKS(hid ? 2 : 8));
    }
}
