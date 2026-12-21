#include "box2_audio.h"
#include "box2_config.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"

static const char *TAG = "box2_audio";
static i2s_chan_handle_t rx;
static const audio_codec_ctrl_if_t *ctrl;
static const audio_codec_if_t *codec;
static bool recording;

static void release_devices(void)
{
    if (codec)
        audio_codec_delete_codec_if(codec);
    if (ctrl)
        audio_codec_delete_ctrl_if(ctrl);
    if (rx)
        i2s_del_channel(rx);
    codec = NULL;
    ctrl = NULL;
    rx = NULL;
}

static esp_err_t prepare_devices(void)
{
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(i2c_master_get_bus_handle(I2C_NUM_0, &bus), TAG, "get board I2C bus");
    // Configure MCLK before contacting the ES8389. An address-only probe
    // before I2S initialization returns ESP_ERR_NOT_FOUND on this board.
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_frame_num = BOX2_AUDIO_SAMPLE_RATE / 1000;
    channel.dma_desc_num = 8;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, NULL, &rx), TAG, "create microphone RX");
    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(BOX2_AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                       I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = BOX2_I2S_MCLK,
            .bclk = BOX2_I2S_BCLK,
            .ws = BOX2_I2S_WS,
            .din = BOX2_I2S_DIN,
            .dout = I2S_GPIO_UNUSED,
        },
    };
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
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_ADC,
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

esp_err_t box2_audio_start(void)
{
    if (recording)
        return ESP_OK;
    esp_err_t ret = ESP_OK;
    if (!codec)
        ESP_GOTO_ON_ERROR(prepare_devices(), fail, TAG, "initialize microphone");
    ESP_GOTO_ON_ERROR(codec->enable(codec, true), fail, TAG, "enable microphone");
    ret = configure_gain();
    if (ret == ESP_OK)
        ret = i2s_channel_enable(rx);
    if (ret != ESP_OK)
    {
        codec->enable(codec, false);
        goto fail;
    }
    recording = true;
    return ESP_OK;
fail:
    release_devices();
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
    recording = false;
    // Stop DMA before the codec's 70 ms standby sequence. IDF clears the RX
    // queue on enable, so the next session starts with fresh samples.
    i2s_channel_disable(rx);
    if (codec->enable(codec, false) != ESP_OK)
        release_devices();
}
