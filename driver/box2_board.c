#include "box2_board.h"
#include "box2_config.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define TCA9555_REG_INPUT0 0x00
#define TCA9555_REG_OUTPUT0 0x02
#define TCA9555_REG_CONFIG0 0x06
static const char *TAG = "box2_board";
static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_tca9555;
static adc_oneshot_unit_handle_t s_adc;
static esp_err_t tca_write_u16(uint8_t reg, uint16_t value)
{
    const uint8_t data[] = {reg, (uint8_t)value, (uint8_t)(value >> 8)};
    return i2c_master_transmit(s_tca9555, data, sizeof(data), 100);
}
static esp_err_t tca_read_u16(uint8_t reg, uint16_t *value)
{
    uint8_t data[2] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_tca9555, &reg, 1, data, sizeof(data), 100);
    if (err == ESP_OK)
    {
        *value = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    }
    return err;
}
static int battery_percent_from_raw(int raw)
{
    static const struct
    {
        int raw;
        int percent;
    } levels[] = {
        {2696, 0}, {2724, 20}, {2861, 40}, {3038, 60}, {3150, 80}, {3280, 100},
    };
    if (raw <= levels[0].raw)
    {
        return 0;
    }
    if (raw >= levels[5].raw)
    {
        return 100;
    }
    for (int i = 0; i < 5; ++i)
    {
        if (raw < levels[i + 1].raw)
        {
            return levels[i].percent + (raw - levels[i].raw) *
                                           (levels[i + 1].percent - levels[i].percent) /
                                           (levels[i + 1].raw - levels[i].raw);
        }
    }
    return 100;
}
static int battery_mv_from_raw(int raw)
{
    static const struct
    {
        int raw;
        int mv;
    } levels[] = {
        {2696, 3480}, {2724, 3530}, {2861, 3700}, {3038, 3900}, {3150, 4020}, {3280, 4140},
    };
    if (raw <= levels[0].raw)
    {
        return levels[0].mv;
    }
    if (raw >= levels[5].raw)
    {
        return levels[5].mv;
    }
    for (int i = 0; i < 5; ++i)
    {
        if (raw < levels[i + 1].raw)
        {
            return levels[i].mv + (raw - levels[i].raw) * (levels[i + 1].mv - levels[i].mv) /
                                      (levels[i + 1].raw - levels[i].raw);
        }
    }
    return levels[5].mv;
}
esp_err_t box2_board_init(void)
{
    if (s_i2c_bus)
    {
        return ESP_OK;
    }
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = BOX2_I2C_SDA,
        .scl_io_num = BOX2_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_i2c_bus), TAG, "create I2C bus");
    const i2c_device_config_t tca_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOX2_TCA9555_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c_bus, &tca_cfg, &s_tca9555), TAG,
                        "add TCA9555");
    ESP_RETURN_ON_ERROR(tca_write_u16(TCA9555_REG_OUTPUT0, BOX2_XIO_SAFE_OUTPUTS), TAG,
                        "set safe expander outputs");
    ESP_RETURN_ON_ERROR(tca_write_u16(TCA9555_REG_CONFIG0, BOX2_XIO_INPUT_MASK), TAG,
                        "configure expander directions");
    gpio_deep_sleep_hold_dis();
    gpio_hold_dis(BOX2_LCD_BACKLIGHT);
    const gpio_config_t key_cfg = {
        .pin_bit_mask = (1ULL << BOX2_BUTTON_RIGHT) | (1ULL << BOX2_TCA9555_INT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&key_cfg), TAG, "configure keys");
    const adc_oneshot_unit_init_cfg_t adc_unit_cfg = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&adc_unit_cfg, &s_adc), TAG, "create ADC");
    const adc_oneshot_chan_cfg_t adc_chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, BOX2_BATTERY_ADC_CHANNEL, &adc_chan_cfg),
                        TAG, "configure battery ADC");
    return ESP_OK;
}

// Playback only changes the amplifier latch. Battery sampling uses the direction
// registers and relies on CHG_CTRL's output latch staying low.
esp_err_t board_speaker_enable(bool enable)
{
    return tca_write_u16(TCA9555_REG_OUTPUT0,
                         BOX2_XIO_SAFE_OUTPUTS | (enable ? BOX2_XIO_SPK_EN : 0));
}

esp_err_t board_poll(board_state_t *s)
{
    uint16_t raw;
    esp_err_t err = tca_read_u16(TCA9555_REG_INPUT0, &raw);
    if (err != ESP_OK)
        return err;
    s->raw = raw;
    s->charging = !(raw & BOX2_XIO_CHRG);
    s->keys = ((raw & BOX2_XIO_KEY_M) ? KEY_M : 0) | ((raw & BOX2_XIO_KEY_L) ? 0 : KEY_L) |
              ((raw & BOX2_XIO_KEY_Q) ? 0 : KEY_Q) |
              (gpio_get_level(BOX2_BUTTON_RIGHT) ? 0 : KEY_R);
    static int64_t next;
    static bool sampling;
    int64_t now = esp_timer_get_time();
    if (now < next)
        return ESP_OK;
    if (!sampling)
    {
        err = tca_write_u16(TCA9555_REG_CONFIG0, BOX2_XIO_INPUT_MASK & ~BOX2_XIO_CHG_CTRL);
        sampling = err == ESP_OK;
        next = now + 100000;
        return err;
    }
    int total = 0;
    for (int i = 0; i < 16; ++i)
    {
        int sample;
        err = adc_oneshot_read(s_adc, BOX2_BATTERY_ADC_CHANNEL, &sample);
        if (err != ESP_OK)
            break;
        total += sample;
    }
    if (tca_write_u16(TCA9555_REG_CONFIG0, BOX2_XIO_INPUT_MASK) != ESP_OK)
        return ESP_FAIL;
    sampling = false;
    next = now + 5000000;
    if (err == ESP_OK)
    {
        s->mv = battery_mv_from_raw(total / 16);
        s->percent = battery_percent_from_raw(total / 16);
    }
    return err;
}

void board_power_off(void)
{
    // Called with keys released. CHG_CTRL's output latch has been low since boot.
    tca_write_u16(TCA9555_REG_CONFIG0, BOX2_XIO_INPUT_MASK & ~BOX2_XIO_CHG_CTRL);
    vTaskDelay(pdMS_TO_TICKS(100));
    tca_write_u16(TCA9555_REG_OUTPUT0, BOX2_XIO_SAFE_OUTPUTS & ~BOX2_XIO_SYS_POW);
    vTaskDelay(pdMS_TO_TICKS(500));
    // Some revisions remain powered on USB. Restore charger operation before sleeping.
    tca_write_u16(TCA9555_REG_CONFIG0, BOX2_XIO_INPUT_MASK);
    uint16_t ignored;
    tca_read_u16(TCA9555_REG_INPUT0, &ignored);
    gpio_hold_en(BOX2_LCD_BACKLIGHT);
    gpio_deep_sleep_hold_en();
    ESP_ERROR_CHECK(
        esp_sleep_enable_ext1_wakeup_io(1ULL << BOX2_TCA9555_INT, ESP_EXT1_WAKEUP_ANY_LOW));
    esp_deep_sleep_start();
}

void board_check_wake(void)
{
    if (!(esp_sleep_get_wakeup_causes() & (1UL << ESP_SLEEP_WAKEUP_EXT1)))
        return;
    uint16_t raw;
    if (tca_read_u16(TCA9555_REG_INPUT0, &raw) == ESP_OK && !(raw & BOX2_XIO_KEY_M))
    {
        board_power_off();
    }
}
