// BME680 with Bosch BSEC3 (README "BME680 with BSEC"). The BME68x SensorAPI (BSD-3) drives the
// chip, BSEC sets the heater and the timing and calculates IAQ, CO2 and breath VOC equivalents.
// Same procedure as hub/components/sensors/drivers/bsec_glue.c (BSEC3 calls, inputs, outputs).
#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "bme68x.h"
#include "bsec_datatypes.h"
#include "bsec_interface.h"
#include "iaq.h"

LOG_MODULE_REGISTER(bsec, LOG_LEVEL_INF);

#define SAVE_MS (4LL * 3600 * 1000)   // BSEC learns over days: keep its state over a restart
#define INST_MAX 8192                 // bytes for the BSEC instance (bsec_get_instance_size())
#define STACK 4096

extern const uint8_t rk_bsec_config_300s[BSEC_MAX_PROPERTY_BLOB_SIZE];
extern const uint8_t rk_bsec_config_3s[BSEC_MAX_PROPERTY_BLOB_SIZE];

typedef struct {
    const struct device *bus;
    uint8_t addr;
} intf_t;

static intf_t intf;
static struct bme68x_dev dev;
static uint8_t inst[INST_MAX] __aligned(8);
static uint8_t work[BSEC_MAX_WORKBUFFER_SIZE];
static K_MUTEX_DEFINE(lock);   // BSEC calls and the work buffer: BSEC thread and shell
static iaq_values_t vals = {.at_ms = -1};
static bool running, lp_mode;
static char info[48] = "not started";
static int64_t saved_ms;

// state from the settings ("bsec/state"), applied at start
static uint8_t state_in[BSEC_MAX_STATE_BLOB_SIZE];
static size_t state_in_len;

static int set_cb(const char *name, size_t len, settings_read_cb read_cb, void *arg)
{
    if (!strcmp(name, "state") && len <= sizeof(state_in)) {
        int r = read_cb(arg, state_in, len);
        state_in_len = r > 0 ? (size_t)r : 0;
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(bsec, "bsec", NULL, set_cb, NULL, NULL);

static BME68X_INTF_RET_TYPE api_read(uint8_t reg, uint8_t *data, uint32_t len, void *p)
{
    const intf_t *i = p;
    return i2c_write_read(i->bus, i->addr, &reg, 1, data, len) == 0 ? BME68X_OK : BME68X_E_COM_FAIL;
}

static BME68X_INTF_RET_TYPE api_write(uint8_t reg, const uint8_t *data, uint32_t len, void *p)
{
    // the API gives register/value pairs after the first register: reg, d0, r1, d1 ...
    const intf_t *i = p;
    uint8_t buf[32];
    if (len + 1 > sizeof(buf)) {
        return BME68X_E_COM_FAIL;
    }
    buf[0] = reg;
    memcpy(buf + 1, data, len);
    return i2c_write(i->bus, buf, len + 1, i->addr) == 0 ? BME68X_OK : BME68X_E_COM_FAIL;
}

static void api_delay(uint32_t us, void *p)
{
    ARG_UNUSED(p);
    k_usleep(us);
}

int iaq_period_s(void)
{
    return lp_mode ? 3 : 300;
}

bool iaq_running(void)
{
    return running;
}

const char *iaq_info(void)
{
    return info;
}

void iaq_get(iaq_values_t *v)
{
    k_mutex_lock(&lock, K_FOREVER);
    *v = vals;
    k_mutex_unlock(&lock);
}

static int save_locked(void)
{
    uint8_t st[BSEC_MAX_STATE_BLOB_SIZE];
    uint32_t len = 0;
    bsec_library_return_t r = bsec_get_state(inst, 0, st, sizeof(st), work, sizeof(work), &len);
    if (r != BSEC_OK) {
        LOG_WRN("event=state_save_failed call=bsec_get_state result=%d", r);
        return -EIO;
    }
    int e = settings_save_one("bsec/state", st, len);
    if (e) {
        LOG_ERR("event=state_save_failed result=%d", e);
        return e;
    }
    saved_ms = k_uptime_get();
    LOG_INF("event=state_saved bytes=%u", len);
    return 0;
}

int iaq_save(void)
{
    if (!running) {
        return -ENODEV;
    }
    k_mutex_lock(&lock, K_FOREVER);
    int r = save_locked();
    k_mutex_unlock(&lock);
    return r;
}

// one forced measurement with the settings of BSEC, then bsec_do_steps()
static void step(const bsec_bme_settings_t *st, int64_t ts_ns)
{
    struct bme68x_conf conf = {.os_hum = st->humidity_oversampling,
                               .os_temp = st->temperature_oversampling,
                               .os_pres = st->pressure_oversampling,
                               .filter = BME68X_FILTER_OFF,
                               .odr = BME68X_ODR_NONE};
    struct bme68x_heatr_conf heatr = {.enable = st->run_gas ? BME68X_ENABLE : BME68X_DISABLE,
                                      .heatr_temp = st->heater_temperature,
                                      .heatr_dur = st->heater_duration};
    int8_t r = bme68x_set_conf(&conf, &dev);
    if (r == BME68X_OK) {
        r = bme68x_set_heatr_conf(BME68X_FORCED_MODE, &heatr, &dev);
    }
    if (r == BME68X_OK) {
        r = bme68x_set_op_mode(BME68X_FORCED_MODE, &dev);
    }
    if (r != BME68X_OK) {
        LOG_WRN("event=measure_failed result=%d", r);
        return;
    }
    k_usleep(bme68x_get_meas_dur(BME68X_FORCED_MODE, &conf, &dev) + heatr.heatr_dur * 1000);
    struct bme68x_data d;
    uint8_t n = 0;
    r = bme68x_get_data(BME68X_FORCED_MODE, &d, &n, &dev);
    if (r != BME68X_OK || n == 0 || !(d.status & BME68X_NEW_DATA_MSK)) {
        LOG_WRN("event=measure_failed result=%d fields=%u", r, n);
        return;
    }
    bsec_input_t in[5];
    uint8_t ni = 0;
    const uint32_t pd = st->process_data;
    // heat source: self-heating of the board, 0 (not calibrated, as on the hub)
    if (pd & (1 << (BSEC_INPUT_HEATSOURCE - 1))) {
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_HEATSOURCE, .signal = 0.0f, .time_stamp = ts_ns};
    }
    if (pd & BSEC_PROCESS_TEMPERATURE) {
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_TEMPERATURE, .signal = d.temperature, .time_stamp = ts_ns};
    }
    if (pd & BSEC_PROCESS_HUMIDITY) {
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_HUMIDITY, .signal = d.humidity, .time_stamp = ts_ns};
    }
    if (pd & BSEC_PROCESS_PRESSURE) {
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_PRESSURE, .signal = d.pressure, .time_stamp = ts_ns};
    }
    if ((pd & BSEC_PROCESS_GAS) && (d.status & BME68X_GASM_VALID_MSK) && (d.status & BME68X_HEAT_STAB_MSK)) {
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_GASRESISTOR, .signal = d.gas_resistance, .time_stamp = ts_ns};
    }
    for (int i = 0; i < ni; i++) {
        in[i].signal_dimensions = 1;
    }
    bsec_output_t out[BSEC_NUMBER_OUTPUTS];
    uint8_t no = BSEC_NUMBER_OUTPUTS;
    bsec_library_return_t br = bsec_do_steps(inst, in, ni, out, &no);
    if (br < 0) {
        LOG_WRN("event=bsec_failed call=bsec_do_steps result=%d", br);
        return;
    }
    iaq_values_t v = vals;
    for (int i = 0; i < no; i++) {
        float s = out[i].signal;
        switch (out[i].sensor_id) {
        case BSEC_OUTPUT_IAQ:
            v.iaq = s;
            v.accuracy = out[i].accuracy;
            break;
        case BSEC_OUTPUT_STATIC_IAQ: v.static_iaq = s; break;
        case BSEC_OUTPUT_CO2_EQUIVALENT: v.co2eq_ppm = s; break;
        case BSEC_OUTPUT_BREATH_VOC_EQUIVALENT: v.bvoc_ppm = s; break;
        case BSEC_OUTPUT_RAW_PRESSURE: v.p_hpa = s / 100.0f; break;
        case BSEC_OUTPUT_RAW_GAS: v.gas_ohm = s; break;
        case BSEC_OUTPUT_STABILIZATION_STATUS: v.stabilized = s > 0.5f; break;
        case BSEC_OUTPUT_RUN_IN_STATUS: v.run_in_done = s > 0.5f; break;
        case BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_TEMPERATURE: v.t = s; break;
        case BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_HUMIDITY: v.rh = s; break;
        default: break;
        }
    }
    if (no > 0) {
        v.at_ms = k_uptime_get();
        vals = v;
    }
}

static void bsec_thread(void *a, void *b, void *c)
{
    int last_warn = 0;
    for (;;) {
        int64_t next_ms;
        k_mutex_lock(&lock, K_FOREVER);
        int64_t ts_ns = k_uptime_get() * 1000000LL;
        bsec_bme_settings_t st;
        bsec_library_return_t r = bsec_sensor_control(inst, ts_ns, &st);
        if (r < 0) {
            LOG_WRN("event=bsec_failed call=bsec_sensor_control result=%d", r);
            next_ms = k_uptime_get() + iaq_period_s() * 1000LL;
        } else {
            if (r > 0 && r != last_warn) {   // timing warning: log each new one once
                LOG_WRN("event=bsec_warning call=bsec_sensor_control result=%d", r);
            }
            last_warn = r;
            if (st.trigger_measurement && st.op_mode == BME68X_FORCED_MODE) {
                step(&st, ts_ns);
            }
            next_ms = st.next_call / 1000000LL;
        }
        if (k_uptime_get() - saved_ms > SAVE_MS) {
            save_locked();
        }
        k_mutex_unlock(&lock);
        k_sleep(K_TIMEOUT_ABS_MS(next_ms));
    }
}

K_THREAD_STACK_DEFINE(bsec_stack, STACK);
static struct k_thread bsec_t;

static bool probe(const struct device *bus, uint8_t addr)
{
    uint8_t reg = 0xD0, id = 0;
    // chip ID 0x61 (BME680/688/690); a BME280 (0x60) at the same address stays untouched
    if (!device_is_ready(bus) || i2c_write_read(bus, addr, &reg, 1, &id, 1) != 0 || id != 0x61) {
        return false;
    }
    intf = (intf_t){bus, addr};
    memset(&dev, 0, sizeof(dev));
    dev.intf = BME68X_I2C_INTF;
    dev.intf_ptr = &intf;
    dev.read = api_read;
    dev.write = api_write;
    dev.delay_us = api_delay;
    dev.amb_temp = 22;
    int8_t r = bme68x_init(&dev);
    if (r != BME68X_OK || dev.variant_id != BME68X_VARIANT_GAS_LOW) {
        LOG_WRN("event=probe_failed bus=%s addr=0x%02x result=%d variant=%u", bus->name, addr, r, dev.variant_id);
        return false;
    }
    return true;
}

int iaq_start(bool lp)
{
    static const struct {
        const struct device *bus;
        const char *name;
    } buses[] = {{DEVICE_DT_GET(DT_NODELABEL(i2c22)), "i2c22"}, {DEVICE_DT_GET(DT_NODELABEL(i2c30)), "i2c30"}};
    static const uint8_t addrs[] = {0x76, 0x77};
    // BSEC first: the probe resets the chip, and after that the Zephyr BME680 driver gives
    // wrong values (2026-12-20: humidity 100 %). Thus a BSEC error must come before the probe.
    lp_mode = lp;
    if (bsec_get_instance_size() > sizeof(inst)) {
        LOG_ERR("event=init_failed reason=instance_size need=%u", (unsigned)bsec_get_instance_size());
        snprintf(info, sizeof(info), "BSEC instance too large");
        return -ENOMEM;
    }
    bsec_library_return_t r = bsec_init(inst);
    if (r == BSEC_OK) {
        r = bsec_set_configuration(inst, lp ? rk_bsec_config_3s : rk_bsec_config_300s, BSEC_MAX_PROPERTY_BLOB_SIZE,
                                   work, sizeof(work));
    }
    if (r != BSEC_OK) {
        LOG_ERR("event=init_failed call=bsec_set_configuration result=%d", r);
        snprintf(info, sizeof(info), "BSEC init failed (%d)", r);
        return -EIO;
    }
    if (state_in_len) {
        r = bsec_set_state(inst, state_in, state_in_len, work, sizeof(work));
        LOG_INF("event=state_restored bytes=%u result=%d", (unsigned)state_in_len, r);
    }
    static const uint8_t outs[] = {
        BSEC_OUTPUT_IAQ,
        BSEC_OUTPUT_STATIC_IAQ,
        BSEC_OUTPUT_CO2_EQUIVALENT,
        BSEC_OUTPUT_BREATH_VOC_EQUIVALENT,   // TVOC equivalent: BME690 only (Integration Guide p. 10)
        BSEC_OUTPUT_RAW_PRESSURE,
        BSEC_OUTPUT_RAW_GAS,
        BSEC_OUTPUT_STABILIZATION_STATUS,
        BSEC_OUTPUT_RUN_IN_STATUS,
        BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_TEMPERATURE,
        BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_HUMIDITY,
    };
    bsec_sensor_configuration_t req[ARRAY_SIZE(outs)];
    for (size_t i = 0; i < ARRAY_SIZE(outs); i++) {
        req[i].sensor_id = outs[i];
        req[i].sample_rate = lp ? BSEC_SAMPLE_RATE_LP : BSEC_SAMPLE_RATE_ULP;   // must match the config
    }
    bsec_sensor_configuration_t required[BSEC_MAX_PHYSICAL_SENSOR];
    uint8_t n_required = BSEC_MAX_PHYSICAL_SENSOR;
    r = bsec_update_subscription(inst, req, ARRAY_SIZE(outs), required, &n_required);
    if (r < 0) {
        LOG_ERR("event=init_failed call=bsec_update_subscription result=%d", r);
        snprintf(info, sizeof(info), "BSEC subscription failed (%d)", r);
        return -EIO;
    }
    if (r > 0) {
        LOG_WRN("event=bsec_warning call=bsec_update_subscription result=%d", r);
    }
    const char *bus_name = NULL;
    uint8_t addr = 0;
    for (size_t b = 0; b < ARRAY_SIZE(buses) && !bus_name; b++) {
        for (size_t a = 0; a < ARRAY_SIZE(addrs) && !bus_name; a++) {
            if (probe(buses[b].bus, addrs[a])) {
                bus_name = buses[b].name;
                addr = addrs[a];
            }
        }
    }
    if (!bus_name) {
        snprintf(info, sizeof(info), "no BME680");
        return -ENODEV;
    }
    bsec_version_t v;
    bsec_get_version(inst, &v);
    snprintf(info, sizeof(info), "BSEC %d.%d.%d.%d, %s, %s 0x%02x", v.major, v.minor, v.major_bugfix, v.minor_bugfix,
             lp ? "LP 3 s" : "ULP 300 s", bus_name, addr);
    saved_ms = k_uptime_get();
    running = true;
    k_thread_create(&bsec_t, bsec_stack, K_THREAD_STACK_SIZEOF(bsec_stack), bsec_thread, NULL, NULL, NULL, 7, K_FP_REGS,
                    K_NO_WAIT);
    k_thread_name_set(&bsec_t, "bsec");
    LOG_INF("event=ready info=\"%s\" instance_bytes=%u", info, (unsigned)bsec_get_instance_size());
    return 0;
}
