// Battery voltage: AIN7 (P1.14) through the 1:2 divider of the XIAO board. The divider is
// switched by the regulator "vbat-pwr" (P1.15) of the board devicetree (README "Battery").
#include "battery.h"

#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(battery, LOG_LEVEL_INF);

#define DIVIDER 2   // Seeed schematic V1.2: "Battery voltage = ADC sampling voltage * 2.0"
#define SETTLE_MS 2 // ASSUMPTION: the divider settles in less than 2 ms

static const struct adc_dt_spec ch = ADC_DT_SPEC_GET_BY_IDX(DT_PATH(zephyr_user), 0);
static const struct device *const sw = DEVICE_DT_GET(DT_NODELABEL(vbat_pwr));
static bool ready;

int battery_init(void)
{
    if (!adc_is_ready_dt(&ch) || !device_is_ready(sw)) {
        LOG_ERR("event=not_ready adc=%d switch=%d", adc_is_ready_dt(&ch), device_is_ready(sw));
        return -ENODEV;
    }
    int r = adc_channel_setup_dt(&ch);
    if (r) {
        LOG_ERR("event=adc_setup_failed result=%d", r);
        return r;
    }
    // the board switches the divider on at boot (regulator-boot-on, reference count 1, see
    // zephyr/drivers/regulator/regulator_common.c): one disable switches it off until the
    // next measurement
    regulator_disable(sw);
    ready = true;
    return 0;
}

int battery_read_mv(void)
{
    if (!ready) {
        return -ENODEV;
    }
    int16_t raw;
    struct adc_sequence seq = {.buffer = &raw, .buffer_size = sizeof(raw)};
    adc_sequence_init_dt(&ch, &seq);
    regulator_enable(sw);
    k_msleep(SETTLE_MS);
    int r = adc_read_dt(&ch, &seq);
    regulator_disable(sw);
    if (r) {
        LOG_ERR("event=adc_read_failed result=%d", r);
        return r;
    }
    int32_t mv = raw;
    r = adc_raw_to_millivolts_dt(&ch, &mv);
    return r ? r : (int)(mv * DIVIDER);
}
