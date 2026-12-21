#include "microphone.h"
#include "box2_audio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb_default_config.h"
#include "tusb.h"
#include <stdatomic.h>

enum
{
    FRAME_SAMPLES = BOX2_AUDIO_SAMPLE_RATE / 1000,
    MAX_READ_ERRORS = 3,
};
static const uint8_t silence[CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ / 2];
static QueueHandle_t requests;
static SemaphoreHandle_t stopped;
static atomic_bool shutdown_requested;
static atomic_int state = MIC_UNAVAILABLE;

microphone_state_t microphone_state(void)
{
    return atomic_load(&state);
}

// SET_INTERFACE runs on the USB task. Only the latest request matters, but
// even a quick close/reopen must discard the block currently being captured.
void microphone_stream(bool enable)
{
    if (requests)
        xQueueOverwrite(requests, &enable);
}

static void capture(void *arg)
{
    bool enable;
    int16_t samples[FRAME_SAMPLES];
    while (xQueueReceive(requests, &enable, portMAX_DELAY) == pdTRUE)
    {
        if (shutdown_requested)
            break;
        if (!enable || !tud_ready())
            continue;

        // Give the host silence while the codec starts. TinyUSB adjusts the
        // packet length around 48 samples/ms to follow the I2S clock.
        tud_audio_write(silence, sizeof(silence));
        if (box2_audio_start() != ESP_OK)
        {
            state = MIC_UNAVAILABLE;
            continue;
        }
        if (shutdown_requested)
        {
            box2_audio_stop();
            break;
        }
        state = MIC_ACTIVE;
        tu_fifo_t *fifo = tud_audio_get_ep_in_ff();
        if (fifo && !uxQueueMessagesWaiting(requests) && tud_ready() && tu_fifo_empty(fifo))
            tud_audio_write(silence, sizeof(silence));
        unsigned errors = 0;
        while (tud_ready() && !uxQueueMessagesWaiting(requests))
        {
            esp_err_t result = box2_audio_read(samples, FRAME_SAMPLES);
            if (uxQueueMessagesWaiting(requests) || !tud_ready())
                break;
            if (result != ESP_OK)
            {
                // Never send a partial read. Refill after a transient timeout.
                if (++errors >= MAX_READ_ERRORS)
                {
                    state = MIC_UNAVAILABLE;
                    break;
                }
                tud_audio_write(silence, sizeof(silence));
                continue;
            }
            errors = 0;
            tud_audio_write(samples, sizeof(samples));
        }
        box2_audio_stop();
        if (state == MIC_ACTIVE)
            state = MIC_IDLE;
    }
    xSemaphoreGive(stopped);
    vTaskDelete(NULL);
}

void microphone_init(void)
{
    // A missing microphone or task allocation failure must not prevent HID.
    requests = xQueueCreate(1, sizeof(bool));
    stopped = xSemaphoreCreateBinary();
    if (requests && stopped &&
        xTaskCreatePinnedToCore(capture, "box2_mic", 4096, NULL, TINYUSB_DEFAULT_TASK_PRIO - 1,
                                NULL, TINYUSB_DEFAULT_TASK_AFFINITY) == pdPASS)
    {
        state = MIC_IDLE;
        return;
    }
    if (requests)
        vQueueDelete(requests);
    if (stopped)
        vSemaphoreDelete(stopped);
    requests = NULL;
    stopped = NULL;
}

void microphone_shutdown(void)
{
    if (!requests)
        return;
    // Mode changes and power-off always reset the MCU. Keep the queue valid
    // through the final USB callbacks, but stop the writer before uninstall.
    shutdown_requested = true;
    microphone_stream(false);
    xSemaphoreTake(stopped, pdMS_TO_TICKS(1000));
}
