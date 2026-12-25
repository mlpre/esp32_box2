#include "usb_audio.h"
#include "box2_audio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb_default_config.h"
#include "tusb.h"
#include <math.h>
#include <stdatomic.h>

enum
{
    FRAMES_PER_MS = BOX2_AUDIO_SAMPLE_RATE / 1000,
    MAX_IO_ERRORS = 3,
    UNITY_GAIN = 32768,
};

typedef struct
{
    QueueHandle_t requests;
    SemaphoreHandle_t stopped;
    atomic_int state;
} stream_t;

static stream_t streams[2];
static atomic_bool shutdown_requested;
static atomic_int speaker_gain;
static const uint8_t silence[CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ / 2];

usb_audio_state_t usb_audio_state(usb_audio_stream_t stream)
{
    return atomic_load(&streams[stream].state);
}

void usb_audio_volume(int16_t db256, bool muted)
{
    speaker_gain = muted ? 0 : (int)(UNITY_GAIN * powf(10.0f, db256 / (20.0f * 256)) + 0.5f);
}

// SET_INTERFACE runs on the USB task. Preserve the latest request, even
// during codec startup, and interrupt pending I/O on a quick close/reopen.
void usb_audio_stream(usb_audio_stream_t stream, bool enable)
{
    if (streams[stream].requests)
        xQueueOverwrite(streams[stream].requests, &enable);
}

static bool running(stream_t *stream)
{
    return !shutdown_requested && tud_ready() && !uxQueueMessagesWaiting(stream->requests);
}

static esp_err_t capture_block(stream_t *stream)
{
    int16_t samples[FRAMES_PER_MS];
    esp_err_t err = box2_audio_read(samples, FRAMES_PER_MS);
    if (running(stream))
    {
        if (err == ESP_OK)
            tud_audio_write(samples, sizeof(samples));
        else
            tud_audio_write(silence, sizeof(silence));
    }
    return err;
}

// The host and the I2S clock drift independently. Outside the middle of the
// 16 ms FIFO, spread a one-frame correction over the whole millisecond.
static esp_err_t play_block(bool *primed)
{
    int16_t stereo[FRAMES_PER_MS + 1][2];
    int16_t mono[FRAMES_PER_MS] = {0};
    int available = tud_audio_available() / sizeof(stereo[0]);
    int count = FRAMES_PER_MS;
    if (available < 4 * FRAMES_PER_MS)
        --count;
    else if (available > 10 * FRAMES_PER_MS)
        ++count;

    // Feed silence on startup or underrun until several packets are buffered.
    int bytes = count * sizeof(stereo[0]);
    if ((!*primed && available < 6 * FRAMES_PER_MS) || available < count ||
        tud_audio_read(stereo, bytes) != bytes)
    {
        *primed = false;
        return box2_audio_write(mono, FRAMES_PER_MS);
    }
    *primed = true;
    int gain = atomic_load(&speaker_gain);
    for (int i = 0; i < count; ++i)
        stereo[i][0] = (stereo[i][0] + stereo[i][1]) / 2;
    for (int i = 0; i < FRAMES_PER_MS; ++i)
    {
        int position = i * (count - 1);
        int index = position / (FRAMES_PER_MS - 1);
        int fraction = position % (FRAMES_PER_MS - 1);
        int sample = stereo[index][0];
        if (fraction)
            sample += (stereo[index + 1][0] - sample) * fraction / (FRAMES_PER_MS - 1);
        mono[i] = sample * gain / UNITY_GAIN;
    }
    return box2_audio_write(mono, FRAMES_PER_MS);
}

static void audio_task(void *arg)
{
    stream_t *stream = arg;
    bool mic = stream == &streams[USB_MIC];
    bool enable;
    while (xQueueReceive(stream->requests, &enable, portMAX_DELAY) == pdTRUE)
    {
        if (shutdown_requested)
            break;
        if (!enable || !tud_ready())
            continue;

        // TinyUSB adjusts IN packet lengths to follow the I2S sampling clock.
        if (mic)
            tud_audio_write(silence, sizeof(silence));
        if ((mic ? box2_audio_start() : box2_audio_play_start()) != ESP_OK)
        {
            stream->state = AUDIO_UNAVAILABLE;
            continue;
        }
        stream->state = AUDIO_ACTIVE;
        if (mic && running(stream))
        {
            tu_fifo_t *fifo = tud_audio_get_ep_in_ff();
            if (fifo && tu_fifo_empty(fifo))
                tud_audio_write(silence, sizeof(silence));
        }
        bool primed = false;
        unsigned errors = 0;
        while (running(stream))
        {
            esp_err_t err = mic ? capture_block(stream) : play_block(&primed);
            if (err == ESP_OK)
                errors = 0;
            else if (++errors >= MAX_IO_ERRORS)
            {
                stream->state = AUDIO_UNAVAILABLE;
                break;
            }
        }
        if (mic)
            box2_audio_stop();
        else
            box2_audio_play_stop();
        if (stream->state == AUDIO_ACTIVE)
            stream->state = AUDIO_IDLE;
    }
    xSemaphoreGive(stream->stopped);
    vTaskDelete(NULL);
}

static void start_task(stream_t *stream, const char *name)
{
    stream->requests = xQueueCreate(1, sizeof(bool));
    stream->stopped = xSemaphoreCreateBinary();
    if (stream->requests && stream->stopped &&
        xTaskCreatePinnedToCore(audio_task, name, 4096, stream, TINYUSB_DEFAULT_TASK_PRIO - 1,
                                NULL, TINYUSB_DEFAULT_TASK_AFFINITY) == pdPASS)
    {
        stream->state = AUDIO_IDLE;
        return;
    }
    if (stream->requests)
        vQueueDelete(stream->requests);
    if (stream->stopped)
        vSemaphoreDelete(stream->stopped);
    stream->requests = NULL;
    stream->stopped = NULL;
}

void usb_audio_init(void)
{
    // Either direction can fail independently without preventing HID startup.
    start_task(&streams[USB_MIC], "box2_mic");
    start_task(&streams[USB_SPEAKER], "box2_speaker");
}

void usb_audio_shutdown(void)
{
    // Mode changes and power-off reset the MCU. Keep queues valid for the
    // last USB callbacks, but stop both workers before uninstalling TinyUSB.
    shutdown_requested = true;
    usb_audio_stream(USB_MIC, false);
    usb_audio_stream(USB_SPEAKER, false);
    for (int i = 0; i < 2; ++i)
        if (streams[i].stopped)
            xSemaphoreTake(streams[i].stopped, pdMS_TO_TICKS(1000));
}
