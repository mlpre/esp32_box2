#include "box2_audio.h"
#include "box2_board.h"
#include "box2_config.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <pthread.h>

enum
{
    FRAMES_PER_MS = BOX2_AUDIO_SAMPLE_RATE / 1000,
    DMA_BLOCKS = 8,
};
static const char *TAG = "box2_audio";
static i2s_chan_handle_t tx, rx;
static const audio_codec_ctrl_if_t *ctrl;
static const audio_codec_if_t *codec;
// Serialize hardware transitions only. Each stream has a single task that
// owns its start, I/O and stop, so a blocking read never holds up a write.
static pthread_mutex_t stream_lock = PTHREAD_MUTEX_INITIALIZER;
static bool recording, playing;

static void release_devices(void)
{
    if (codec)
        audio_codec_delete_codec_if(codec);
    if (ctrl)
        audio_codec_delete_ctrl_if(ctrl);
    if (rx)
        i2s_del_channel(rx);
    if (tx)
        i2s_del_channel(tx);
    codec = NULL;
    ctrl = NULL;
    tx = rx = NULL;
}

static esp_err_t prepare_devices(void)
{
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(i2c_master_get_bus_handle(I2C_NUM_0, &bus), TAG, "get board I2C bus");
    // Configure MCLK before contacting the ES8389. An address-only probe
    // before I2S initialization returns ESP_ERR_NOT_FOUND on this board.
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_frame_num = FRAMES_PER_MS;
    channel.dma_desc_num = DMA_BLOCKS;
    channel.auto_clear_after_cb = true; // Silence during capture-only use or a USB underrun.
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, &tx, &rx), TAG, "create duplex I2S");
    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(BOX2_AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                       I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = BOX2_I2S_MCLK,
            .bclk = BOX2_I2S_BCLK,
            .ws = BOX2_I2S_WS,
            .din = BOX2_I2S_DIN,
            .dout = BOX2_I2S_DOUT,
        },
    };
    // Initialize TX first so it supplies BCLK and WS to both directions.
    // In mono TX mode the S3 duplicates each sample into both DAC slots.
    config.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &config), TAG, "configure speaker TX");
    // The BOX2 microphone is connected to ES8389 ADCL.
    config.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &config), TAG, "configure microphone RX");

    audio_codec_i2c_cfg_t i2c = {
        .port = I2C_NUM_0,
        .addr = ES8389_CODEC_DEFAULT_ADDR,
        .bus_handle = bus,
    };
    ctrl = audio_codec_new_i2c_ctrl(&i2c);
    ESP_RETURN_ON_FALSE(ctrl, ESP_FAIL, TAG, "create codec control interface");
    es8389_codec_cfg_t es8389 = {
        .ctrl_if = ctrl,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = GPIO_NUM_NC,
        .use_mclk = true,
        .no_dac_ref = true,
    };
    // Codec creation checks the actual I2C initialization writes.
    codec = es8389_codec_new(&es8389);
    ESP_RETURN_ON_FALSE(codec, ESP_FAIL, TAG, "open ES8389");
    esp_codec_dev_sample_info_t format = {
        .sample_rate = BOX2_AUDIO_SAMPLE_RATE,
        .bits_per_sample = 16,
        .channel = 1,
        .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
    };
    return codec->set_fs(codec, &format);
}

static esp_err_t configure_gain(void)
{
    // ES8389 standby toggles reset. Apply the left PGA after each wake-up.
    ESP_RETURN_ON_ERROR(codec->set_mic_channel_gain(codec, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
                                                   36.5f), TAG, "set microphone gain");
    // Register 0x72 bits 3:0 select the analog gain. 0xE is the 36.5 dB step.
    int value = 0;
    ESP_RETURN_ON_ERROR(codec->get_reg(codec, 0x72, &value), TAG, "read microphone gain");
    ESP_RETURN_ON_FALSE((value & 0x0f) == 0x0e, ESP_ERR_INVALID_RESPONSE, TAG, "unexpected PGA");
    return ESP_OK;
}

static esp_err_t start_devices(void)
{
    if (recording || playing)
        return ESP_OK;
    esp_err_t ret = ESP_OK;
    if (!codec)
        ESP_GOTO_ON_ERROR(prepare_devices(), fail, TAG, "initialize audio");
    ESP_GOTO_ON_ERROR(codec->enable(codec, true), fail, TAG, "enable ES8389");
    ret = i2s_channel_enable(tx);
    if (ret != ESP_OK)
    {
        codec->enable(codec, false);
        goto fail;
    }
    return ESP_OK;
fail:
    release_devices();
    return ret;
}

static void standby_if_idle(void)
{
    if (!codec || recording || playing)
        return;
    i2s_channel_disable(tx);
    if (codec->enable(codec, false) != ESP_OK)
        release_devices();
}

esp_err_t box2_audio_start(void)
{
    if (pthread_mutex_lock(&stream_lock) != 0)
        return ESP_ERR_NO_MEM;
    esp_err_t ret = ESP_OK;
    if (!recording)
    {
        ret = start_devices();
        if (ret == ESP_OK)
            ret = configure_gain();
        if (ret == ESP_OK)
            ret = i2s_channel_enable(rx);
        recording = ret == ESP_OK;
        if (!recording)
            standby_if_idle();
    }
    pthread_mutex_unlock(&stream_lock);
    return ret;
}

esp_err_t box2_audio_read(int16_t *samples, size_t sample_count)
{
    if (!recording)
        return ESP_ERR_INVALID_STATE;
    if (!samples || !sample_count || sample_count > SIZE_MAX / sizeof(*samples))
        return ESP_ERR_INVALID_ARG;
    size_t bytes = sample_count * sizeof(*samples);
    size_t received = 0;
    esp_err_t err = i2s_channel_read(rx, samples, bytes, &received, 20);
    if (err != ESP_OK)
        return err;
    return received == bytes ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

void box2_audio_stop(void)
{
    if (!recording)
        return;
    pthread_mutex_lock(&stream_lock);
    recording = false;
    // IDF resets the RX queue on enable, even if playback stays active.
    i2s_channel_disable(rx);
    standby_if_idle();
    pthread_mutex_unlock(&stream_lock);
}

esp_err_t box2_audio_play_start(void)
{
    if (pthread_mutex_lock(&stream_lock) != 0)
        return ESP_ERR_NO_MEM;
    esp_err_t ret = ESP_OK;
    if (!playing)
    {
        ret = start_devices();
        // Leave headroom even at full USB volume.
        if (ret == ESP_OK)
            ret = codec->set_vol(codec, -12.0f);
        if (ret == ESP_OK)
            ret = board_speaker_enable(true);
        playing = ret == ESP_OK;
        if (!playing)
            standby_if_idle();
    }
    pthread_mutex_unlock(&stream_lock);
    return ret;
}

esp_err_t box2_audio_write(const int16_t *mono, size_t sample_count)
{
    if (!playing)
        return ESP_ERR_INVALID_STATE;
    if (!mono || !sample_count || sample_count > SIZE_MAX / sizeof(*mono))
        return ESP_ERR_INVALID_ARG;
    size_t bytes = sample_count * sizeof(*mono);
    size_t sent = 0;
    esp_err_t err = i2s_channel_write(tx, mono, bytes, &sent, 20);
    if (err != ESP_OK)
        return err;
    return sent == bytes ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

void box2_audio_play_stop(void)
{
    if (!playing)
        return;
    // Let the last samples drain and auto-clear before the next session.
    // Capture can continue or start during this one DMA ring rotation.
    vTaskDelay(pdMS_TO_TICKS(DMA_BLOCKS + 1));
    pthread_mutex_lock(&stream_lock);
    ESP_ERROR_CHECK_WITHOUT_ABORT(board_speaker_enable(false));
    playing = false;
    standby_if_idle();
    pthread_mutex_unlock(&stream_lock);
}
