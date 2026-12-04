// Bosch BME280 (temperature, humidity, pressure) with the BME280 SensorAPI (BSD-3-Clause).
// Settings: the datasheet's "weather monitoring" (BST-BME280-DS002 rev 1.23, 3.5.1, table 7):
// forced mode, oversampling x1 for T, P and RH, IIR filter off. One forced measurement per read
// cycle: 9.3 ms typ (datasheet formula for the measurement time: 1.25 + 2.3 + 2.875 + 2.875 ms).
// The BME680/688/690 at the same addresses have chip ID 0x61 and are not taken here.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bme280.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sensor_driver.h"

static const char *TAG = "bme280";

static const uint8_t k_addrs[] = {0x76, 0x77};

typedef struct {
    struct bme280_dev dev;
    struct bme280_settings st;
    uint32_t meas_us;
    bool started;   // a forced measurement runs; the next poll reads it
} ctx_t;

static BME280_INTF_RET_TYPE api_read(uint8_t reg, uint8_t *data, uint32_t len, void *intf)
{
    return sensor_read_reg((sensor_inst_t *)intf, reg, data, len) == ESP_OK ? BME280_OK : BME280_E_COMM_FAIL;
}

static BME280_INTF_RET_TYPE api_write(uint8_t reg, const uint8_t *data, uint32_t len, void *intf)
{
    // the API writes register/value pairs: reg, d0, r1, d1 ... in one transaction
    return sensor_write_reg((sensor_inst_t *)intf, reg, data, len) == ESP_OK ? BME280_OK : BME280_E_COMM_FAIL;
}

static void api_delay(uint32_t us, void *intf)
{
    if (us >= 2000) {
        vTaskDelay(pdMS_TO_TICKS((us + 999) / 1000));
    } else {
        esp_rom_delay_us(us);
    }
}

static esp_err_t probe(sensor_inst_t *s)
{
    uint8_t id = 0;
    if (sensor_read_reg(s, BME280_REG_CHIP_ID, &id, 1) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    if (id != BME280_CHIP_ID) {
        if (id == 0x58) {   // BMP280: no humidity, other API - not supported
            ESP_LOGW(TAG, "event=unsupported model=BMP280 bus=%u addr=0x%02x", s->bus + 1, s->addr);
        }
        return ESP_ERR_NOT_FOUND;
    }
    strlcpy(s->model, "BME280", sizeof(s->model));
    strlcpy(s->name, s->addr == 0x76 ? "bme280" : "bme280_b", sizeof(s->name));
    ctx_t *c = calloc(1, sizeof(ctx_t));
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    s->ctx = c;
    c->dev.intf = BME280_I2C_INTF;
    c->dev.intf_ptr = s;
    c->dev.read = api_read;
    c->dev.write = api_write;
    c->dev.delay_us = api_delay;
    int8_t r = bme280_init(&c->dev);   // soft reset, reads the calibration data
    if (r == BME280_OK) {
        r = bme280_get_sensor_settings(&c->st, &c->dev);
    }
    if (r == BME280_OK) {
        c->st.osr_t = BME280_OVERSAMPLING_1X;
        c->st.osr_p = BME280_OVERSAMPLING_1X;
        c->st.osr_h = BME280_OVERSAMPLING_1X;
        c->st.filter = BME280_FILTER_COEFF_OFF;
        r = bme280_set_sensor_settings(BME280_SEL_OSR_PRESS | BME280_SEL_OSR_TEMP | BME280_SEL_OSR_HUM |
                                           BME280_SEL_FILTER,
                                       &c->st, &c->dev);
    }
    if (r == BME280_OK) {
        r = bme280_cal_meas_delay(&c->meas_us, &c->st);   // maximum time, not typical
    }
    if (r != BME280_OK) {
        ESP_LOGE(TAG, "event=init_failed result=%d", r);
        return ESP_FAIL;
    }
    snprintf(s->info, sizeof(s->info), "forced, osr 1x, %lu us", (unsigned long)c->meas_us);
    s->supported = true;
    return ESP_OK;
}

static int64_t poll(sensor_inst_t *s, int64_t now_us)
{
    ctx_t *c = s->ctx;
    if (!c->started) {
        if (bme280_set_sensor_mode(BME280_POWERMODE_FORCED, &c->dev) != BME280_OK) {
            return sensor_fail(s, ESP_FAIL);
        }
        c->started = true;
        return now_us + c->meas_us + 1000;   // read in the next step of this cycle
    }
    c->started = false;
    struct bme280_data d;
    if (bme280_get_sensor_data(BME280_ALL, &d, &c->dev) != BME280_OK) {
        return sensor_fail(s, ESP_FAIL);
    }
    sensor_publish(s, "temperature_c", (float)d.temperature);
    sensor_publish(s, "humidity_pct", (float)d.humidity);
    sensor_publish(s, "pressure_hpa", (float)(d.pressure / 100.0));   // the API gives Pa
    return SENSOR_DONE;
}

const sensor_driver_t sensor_drv_bme280 = {
    .driver = "bme280",
    .addrs = k_addrs,
    .n_addrs = sizeof(k_addrs),
    .probe = probe,
    .poll = poll,
};
