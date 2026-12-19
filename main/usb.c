#include "usb.h"
#include "control.h"
#include "esp_mac.h"
#include "hal/usb_serial_jtag_ll.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tusb.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum
{
    KEYBOARD = 1,
    MOUSE = 2
};
static const uint8_t reports[] = {TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(KEYBOARD)),
                                  TUD_HID_REPORT_DESC_MOUSE(HID_REPORT_ID(MOUSE))};
// CDC needs two interfaces. Sharing the HID endpoint keeps within the S3 IN budget.
static const uint8_t config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 3, 0, TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_HID_DESC_LEN, 0,
                          500),
    TUD_CDC_DESCRIPTOR(0, 4, 0x81, 8, 0x02, 0x82, 64),
    TUD_HID_DESCRIPTOR(2, 5, HID_ITF_PROTOCOL_NONE, sizeof(reports), 0x83, 16, 2),
};
static char serial[20];
static const char *strings[] = {"\x09\x04", "BOX2",         "BOX2 Controller",
                                serial,     "BOX2 Control", "BOX2 Keyboard and Mouse"};
static atomic_bool interrupted, closed;
static bool installed;
static char rx[160];
static size_t used;
static bool discard;
static char tx[192];
static size_t sent, length;

void usb_restore_serial(void)
{
    // ESP32-S3 keeps RTC USB mux bits through software resets. Uninstalling
    // TinyUSB alone does not return the pads to the Serial/JTAG controller.
    usb_serial_jtag_ll_phy_enable_pad(false);
    usb_serial_jtag_ll_phy_enable_external(false);
    usb_serial_jtag_ll_phy_disable_pull_override();
    vTaskDelay(pdMS_TO_TICKS(250));
    usb_serial_jtag_ll_phy_enable_pad(true);
}

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    return reports;
}
uint16_t tud_hid_get_report_cb(uint8_t i, uint8_t id, hid_report_type_t t, uint8_t *buf, uint16_t n)
{
    if (t != HID_REPORT_TYPE_INPUT || (id != KEYBOARD && id != MOUSE))
        return 0;
    uint16_t size = id == KEYBOARD ? sizeof(hid_keyboard_report_t) : sizeof(hid_mouse_report_t);
    if (n < size)
        return 0;
    memset(buf, 0, size);
    return size;
}
void tud_hid_set_report_cb(uint8_t i, uint8_t id, hid_report_type_t t, uint8_t const *buf,
                           uint16_t n)
{
}
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
    if (!dtr)
        closed = true;
}
static void on_usb(tinyusb_event_t *event, void *arg)
{
    interrupted = true;
}
esp_err_t usb_start(void)
{
    uint8_t id[6];
    esp_err_t e = esp_read_mac(id, ESP_MAC_WIFI_STA);
    if (e != ESP_OK)
        return e;
    snprintf(serial, sizeof(serial), "BOX2%02X%02X%02X%02X%02X%02X", id[0], id[1], id[2], id[3],
             id[4], id[5]);
    tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG();
    cfg.descriptor.string = strings;
    cfg.descriptor.string_count = sizeof(strings) / sizeof(strings[0]);
    cfg.descriptor.full_speed_config = config;
    cfg.event_cb = on_usb;
    e = tinyusb_driver_install(&cfg);
    installed = e == ESP_OK;
    return e;
}
bool usb_online(void)
{
    return installed && tud_ready();
}
bool usb_terminal(void)
{
    return usb_online() && tud_cdc_connected();
}
bool usb_interrupted(void)
{
    return atomic_exchange(&interrupted, false);
}
bool usb_terminal_closed(void)
{
    return atomic_exchange(&closed, false);
}
bool usb_key(uint8_t mod, uint8_t keys[6])
{
    return usb_online() && tud_hid_ready() && tud_hid_keyboard_report(KEYBOARD, mod, keys);
}
bool usb_mouse(uint8_t buttons, int x, int y, int wheel)
{
    return usb_online() && tud_hid_ready() && tud_hid_mouse_report(MOUSE, buttons, x, y, wheel, 0);
}

static void flush_tx(void)
{
    if (sent < length)
    {
        sent += tud_cdc_write(tx + sent, length - sent);
        tud_cdc_write_flush();
    }
}
void usb_poll(void)
{
    static bool was_open;
    if (usb_terminal_closed() || !usb_terminal())
    {
        if (!was_open)
            return;
        was_open = false;
        control_lost(USB);
        used = sent = length = 0;
        discard = false;
        memset(rx, 0, sizeof(rx));
        if (usb_online())
        {
            tud_cdc_read_flush();
            tud_cdc_write_clear();
        }
        return;
    }
    was_open = true;
    flush_tx();
    if (sent < length)
        return;
    // Limit work even for a misbehaving client. Drop an entire malformed frame.
    for (int i = 0; i < 256 && tud_cdc_available(); ++i)
    {
        int c = tud_cdc_read_char();
        if (c < 0)
            break;
        if (c == '\n')
        {
            rx[used] = 0;
            if (discard)
                strcpy(tx, "ERR frame\n");
            else
                control_command(USB, rx, tx);
            memset(rx, 0, used);
            used = sent = 0;
            discard = false;
            length = strlen(tx);
            flush_tx();
            break;
        }
        if (c < 32 || c > 126 || used + 1 >= sizeof(rx))
            discard = true;
        if (!discard)
            rx[used++] = c;
    }
}
void usb_shutdown(void)
{
    if (!installed)
        return;
    // No new commands. Allow both neutral reports to complete before detach.
    for (int i = 0; i < 40 && usb_online(); ++i)
    {
        control_tick(false);
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(180));
    tinyusb_driver_uninstall();
    installed = false;
}
