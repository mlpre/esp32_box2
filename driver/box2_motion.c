#include "box2_motion.h"
#include <stdint.h>
#include <string.h>
#include "driver/i2c_master.h"
#include "esp_check.h"

#define SC7A20_ADDR 0x19
#define SC7A20_WHO_AM_I 0x0f
#define SC7A20_ID 0x11
#define SC7A20_OUT_X_L 0x28
#define I2C_TIMEOUT_MS 10
#define MOTION_THRESHOLD_MG 75

static const char *TAG = "box2_motion";
static i2c_master_dev_handle_t sensor;
static bool configured, primed, candidate;
static int baseline[3];

esp_err_t box2_motion_init(void)
{
    configured = primed = candidate = false;
    if (!sensor)
    {
        i2c_master_bus_handle_t bus;
        ESP_RETURN_ON_ERROR(i2c_master_get_bus_handle(I2C_NUM_0, &bus), TAG, "get board I2C bus");
        const i2c_device_config_t config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = SC7A20_ADDR,
            .scl_speed_hz = 400000,
        };
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &sensor), TAG, "add SC7A20");
    }

    const uint8_t reg = SC7A20_WHO_AM_I;
    uint8_t id;
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(sensor, &reg, 1, &id, 1, I2C_TIMEOUT_MS),
                        TAG, "read SC7A20 ID");
    ESP_RETURN_ON_FALSE(id == SC7A20_ID, ESP_ERR_NOT_FOUND, TAG, "unexpected SC7A20 ID 0x%02x", id);
    // BOX2 SC7A20 setup: 50 Hz XYZ, +/-2 g, high resolution and block data update.
    static const uint8_t setup[][2] = {
        {0x20, 0x47}, {0x21, 0x07}, {0x22, 0x00}, {0x23, 0x88}, {0x57, 0x08},
    };
    for (size_t i = 0; i < sizeof(setup) / sizeof(setup[0]); ++i)
        ESP_RETURN_ON_ERROR(i2c_master_transmit(sensor, setup[i], sizeof(setup[i]), I2C_TIMEOUT_MS),
                            TAG, "configure SC7A20");
    configured = true;
    return ESP_OK;
}

esp_err_t box2_motion_poll(bool *moving)
{
    if (!moving)
        return ESP_ERR_INVALID_ARG;
    *moving = false;
    if (!configured)
        return ESP_ERR_INVALID_STATE;

    const uint8_t reg = SC7A20_OUT_X_L | 0x80; // Auto-increment for a coherent XYZ sample.
    uint8_t data[6];
    esp_err_t err = i2c_master_transmit_receive(sensor, &reg, 1, data, sizeof(data), I2C_TIMEOUT_MS);
    if (err != ESP_OK)
    {
        candidate = false;
        return err;
    }

    int sample[3], distance_sq = 0;
    for (int i = 0; i < 3; ++i)
    {
        int16_t raw = (int16_t)(data[2 * i] | (data[2 * i + 1] << 8));
        sample[i] = (int)raw * 2000 / 32768;
        int delta = sample[i] - baseline[i];
        distance_sq += delta * delta;
    }
    // Compare to the last confirmed pose so even a slow tilt accumulates.
    // Require two consecutive excursions to reject a single tap or noisy sample.
    bool changed = primed && distance_sq >= MOTION_THRESHOLD_MG * MOTION_THRESHOLD_MG;
    *moving = changed && candidate;
    if (!primed || *moving)
    {
        memcpy(baseline, sample, sizeof(baseline));
        primed = true;
    }
    candidate = changed && !*moving;
    return ESP_OK;
}
