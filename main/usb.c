#include "usb.h"
#include "box2_audio.h"
#include "control.h"
#include "microphone.h"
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
    MOUSE = 2,
    MIC_CONTROL = 3,
    MIC_STREAM = 4,
    MIC_CLOCK = 1,
    MIC_INPUT = 2,
    MIC_OUTPUT = 3,
    MIC_DESCRIPTOR_LEN = TUD_AUDIO20_MIC_ONE_CH_DESC_LEN - TUD_AUDIO20_DESC_FEATURE_UNIT_LEN(1),
    CONFIG_LEN = TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_HID_DESC_LEN + MIC_DESCRIPTOR_LEN,
};
static const uint8_t reports[] = {TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(KEYBOARD)),
                                  TUD_HID_REPORT_DESC_MOUSE(HID_REPORT_ID(MOUSE))};
// The S3 has four non-control IN endpoints. Keep the CDC and HID addresses
// stable and use the last endpoint for asynchronous, capture-only UAC2.
static const uint8_t config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 5, 0, CONFIG_LEN, 0, 500),
    TUD_CDC_DESCRIPTOR(0, 4, 0x81, 8, 0x02, 0x82, 64),
    TUD_HID_DESCRIPTOR(2, 5, HID_ITF_PROTOCOL_NONE, sizeof(reports), 0x83, 16, 2),
    TUD_AUDIO20_DESC_IAD(MIC_CONTROL, 2, 6),
    TUD_AUDIO20_DESC_STD_AC(MIC_CONTROL, 0, 6),
    TUD_AUDIO20_DESC_CS_AC(0x0200, AUDIO20_FUNC_MICROPHONE,
                           TUD_AUDIO20_DESC_CLK_SRC_LEN + TUD_AUDIO20_DESC_INPUT_TERM_LEN +
                               TUD_AUDIO20_DESC_OUTPUT_TERM_LEN, 0),
    TUD_AUDIO20_DESC_CLK_SRC(MIC_CLOCK, AUDIO20_CLOCK_SOURCE_ATT_INT_FIX_CLK,
                             AUDIO20_CTRL_R << AUDIO20_CLOCK_SOURCE_CTRL_CLK_FRQ_POS, 0, 0),
    TUD_AUDIO20_DESC_INPUT_TERM(MIC_INPUT, AUDIO_TERM_TYPE_IN_GENERIC_MIC, 0, MIC_CLOCK,
                                1, AUDIO20_CHANNEL_CONFIG_NON_PREDEFINED, 0, 0, 6),
    TUD_AUDIO20_DESC_OUTPUT_TERM(MIC_OUTPUT, AUDIO_TERM_TYPE_USB_STREAMING, 0, MIC_INPUT,
                                 MIC_CLOCK, 0, 0),
    TUD_AUDIO20_DESC_STD_AS_INT(MIC_STREAM, 0, 0, 0),
    TUD_AUDIO20_DESC_STD_AS_INT(MIC_STREAM, 1, 1, 0),
    TUD_AUDIO20_DESC_CS_AS_INT(MIC_OUTPUT, 0, AUDIO20_FORMAT_TYPE_I, AUDIO20_DATA_FORMAT_TYPE_I_PCM,
                               1, AUDIO20_CHANNEL_CONFIG_NON_PREDEFINED, 0),
    TUD_AUDIO20_DESC_TYPE_I_FORMAT(2, 16),
    TUD_AUDIO20_DESC_STD_AS_ISO_EP(
        0x84, (uint8_t)TUSB_XFER_ISOCHRONOUS | (uint8_t)TUSB_ISO_EP_ATT_ASYNCHRONOUS,
        CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX, 1),
    TUD_AUDIO20_DESC_CS_AS_ISO_EP(AUDIO20_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, 0, 0, 0),
};
_Static_assert(sizeof(config) == CONFIG_LEN, "USB configuration length");
_Static_assert(CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX == (BOX2_AUDIO_SAMPLE_RATE / 1000 + 1) * 2,
               "Allow one extra 16-bit sample per USB frame for clock drift");
static char serial[20];
static const char *strings[] = {"\x09\x04", "BOX2", "BOX2 Controller", serial, "BOX2 Control",
                                "BOX2 Keyboard and Mouse", "BOX2 Microphone"};
static atomic_bool interrupted, closed;
static bool mic_selected;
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

bool tud_audio_get_req_entity_cb(uint8_t rhport, const tusb_control_request_t *req)
{
    if (req->wIndex != ((MIC_CLOCK << 8) | MIC_CONTROL) ||
        req->wValue != (AUDIO20_CS_CTRL_SAM_FREQ << 8))
        return false;
    // The TinyUSB helper also passes the clock frequency to IN flow control.
    if (req->bRequest == AUDIO20_CS_REQ_CUR)
    {
        audio20_control_cur_4_t rate = {.bCur = BOX2_AUDIO_SAMPLE_RATE};
        return tud_audio_buffer_and_schedule_control_xfer(rhport, req, &rate, sizeof(rate));
    }
    if (req->bRequest == AUDIO20_CS_REQ_RANGE)
    {
        audio20_control_range_4_n_t(1) range = {
            .wNumSubRanges = 1,
            .subrange = {{.bMin = BOX2_AUDIO_SAMPLE_RATE, .bMax = BOX2_AUDIO_SAMPLE_RATE, .bRes = 0}},
        };
        return tud_audio_buffer_and_schedule_control_xfer(rhport, req, &range, sizeof(range));
    }
    return false;
}

bool tud_audio_set_itf_cb(uint8_t rhport, const tusb_control_request_t *req)
{
    if (req->wIndex != MIC_STREAM)
        return req->wIndex == MIC_CONTROL && req->wValue == 0;
    mic_selected = req->wValue == 1;
    microphone_stream(mic_selected);
    return req->wValue <= 1;
}

static void on_usb(tinyusb_event_t *event, void *arg)
{
    interrupted = true;
    // Resume may keep the selected alternate setting without SET_INTERFACE.
    if (event->id == TINYUSB_EVENT_ATTACHED || event->id == TINYUSB_EVENT_DETACHED)
        mic_selected = false;
#ifdef CONFIG_TINYUSB_SUSPEND_CALLBACK
    if (event->id == TINYUSB_EVENT_SUSPENDED)
    {
        microphone_stream(false);
        tud_audio_clear_ep_in_ff();
        return;
    }
#endif
    microphone_stream(mic_selected && tud_ready());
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
    microphone_init();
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
    microphone_shutdown();
    vTaskDelay(pdMS_TO_TICKS(180));
    tinyusb_driver_uninstall();
    installed = false;
}
