// BME680 or BME690 with Bosch BSEC3 (README "BSEC (IAQ)"). The Bosch SensorAPIs (BSD-3) drive
// the chip, BSEC sets the heater and the timing and calculates IAQ, CO2 and VOC equivalents.
// Same procedure as hub/components/sensors/drivers/bsec_glue.c (BSEC3 calls, inputs, outputs).
#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "bme68x.h"
#include "bme69x.h"
#include "bsec_datatypes.h"
#include "bsec_interface.h"
#include "iaq.h"
#include "nodelogic.h"
#include "nvm.h"

LOG_MODULE_REGISTER(bsec, LOG_LEVEL_INF);

#define SAVE_MS (4LL * 3600 * 1000)   // BSEC learns over days: keep its state over a restart
#define INST_MAX 8192                 // bytes for the BSEC instance (bsec_get_instance_size())
#define STACK 4096
#define CHIP_ID 0x61                  // register 0xD0: BME680, BME688, BME690
#define VARIANT_BME680 0x00           // register 0xF0 (bme68x_defs.h BME68X_VARIANT_GAS_LOW)
#define VARIANT_BME690 0x02           // (bme69x_defs.h, hub drivers/bme69x.c)

// Bosch configs, renamed by CMakeLists.txt: chip, sample period (3.3 V, 4 days)
extern const uint8_t rk_bsec_config_680_300s[BSEC_MAX_PROPERTY_BLOB_SIZE];
extern const uint8_t rk_bsec_config_680_3s[BSEC_MAX_PROPERTY_BLOB_SIZE];
extern const uint8_t rk_bsec_config_690_300s[BSEC_MAX_PROPERTY_BLOB_SIZE];
extern const uint8_t rk_bsec_config_690_3s[BSEC_MAX_PROPERTY_BLOB_SIZE];

typedef struct {
    const struct device *bus;
    uint8_t addr;
} intf_t;

typedef struct {
    float t, rh, p, gas;
    bool gas_valid;
} sample_t;

static intf_t intf;
static iaq_chip_t chip;
static struct bme68x_dev dev680;
static struct bme69x_dev dev690;
static uint8_t inst[INST_MAX] __aligned(8);
static uint8_t work[BSEC_MAX_WORKBUFFER_SIZE];
static K_MUTEX_DEFINE(lock);   // BSEC calls and the work buffer: BSEC thread and shell
static iaq_values_t vals = {.at_ms = -1};
static bool running, lp_mode;
static char info[56] = "not started";
static int64_t saved_ms;
static int saved_acc = -1;   // IAQ accuracy at the last save, -1: no result yet

// states from the settings ("bsec/s680", "bsec/s690"): a state is for one chip type only
static uint8_t state_in[2][BSEC_MAX_STATE_BLOB_SIZE];
static size_t state_in_len[2];

static int set_cb(const char *name, size_t len, settings_read_cb read_cb, void *arg)
{
    int k = !strcmp(name, "s680") ? 0 : !strcmp(name, "s690") ? 1 : -1;
    if (k >= 0 && len <= sizeof(state_in[k])) {
        int r = read_cb(arg, state_in[k], len);
        state_in_len[k] = r > 0 ? (size_t)r : 0;
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(bsec, "bsec", NULL, set_cb, NULL, NULL);

// I2C for both SensorAPIs (same signatures; BME68X_OK and BME69X_OK are 0)
static int8_t api_read(uint8_t reg, uint8_t *data, uint32_t len, void *p)
{
    const intf_t *i = p;
    return i2c_write_read(i->bus, i->addr, &reg, 1, data, len) == 0 ? 0 : BME68X_E_COM_FAIL;
}

static int8_t api_write(uint8_t reg, const uint8_t *data, uint32_t len, void *p)
{
    // the APIs give register/value pairs after the first register: reg, d0, r1, d1 ...
    const intf_t *i = p;
    uint8_t buf[32];
    if (len + 1 > sizeof(buf)) {
        return BME68X_E_COM_FAIL;
    }
    buf[0] = reg;
    memcpy(buf + 1, data, len);
    return i2c_write(i->bus, buf, len + 1, i->addr) == 0 ? 0 : BME68X_E_COM_FAIL;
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

iaq_chip_t iaq_chip(void)
{
    return chip;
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
    int e = nvm_save(chip == IAQ_BME690 ? "bsec/s690" : "bsec/s680", st, len);
    if (e) {
        LOG_ERR("event=state_save_failed result=%d", e);
        return e;
    }
    saved_ms = k_uptime_get();
    if (vals.at_ms >= 0) {
        saved_acc = vals.accuracy;
    }
    LOG_INF("event=state_saved bytes=%u accuracy=%d", len, saved_acc);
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

// one forced measurement with the settings of BSEC (BME680)
static int measure680(const bsec_bme_settings_t *st, sample_t *s)
{
    struct bme68x_conf conf = {.os_hum = st->humidity_oversampling,
                               .os_temp = st->temperature_oversampling,
                               .os_pres = st->pressure_oversampling,
                               .filter = BME68X_FILTER_OFF,
                               .odr = BME68X_ODR_NONE};
    struct bme68x_heatr_conf heatr = {.enable = st->run_gas ? BME68X_ENABLE : BME68X_DISABLE,
                                      .heatr_temp = st->heater_temperature,
                                      .heatr_dur = st->heater_duration};
    int8_t r = bme68x_set_conf(&conf, &dev680);
    if (r == BME68X_OK) {
        r = bme68x_set_heatr_conf(BME68X_FORCED_MODE, &heatr, &dev680);
    }
    if (r == BME68X_OK) {
        r = bme68x_set_op_mode(BME68X_FORCED_MODE, &dev680);
    }
    if (r != BME68X_OK) {
        return r;
    }
    k_usleep(bme68x_get_meas_dur(BME68X_FORCED_MODE, &conf, &dev680) + heatr.heatr_dur * 1000);
    struct bme68x_data d;
    uint8_t n = 0;
    r = bme68x_get_data(BME68X_FORCED_MODE, &d, &n, &dev680);
    if (r != BME68X_OK || n == 0 || !(d.status & BME68X_NEW_DATA_MSK)) {
        return r ? r : -1;
    }
    *s = (sample_t){d.temperature, d.humidity, d.pressure, d.gas_resistance,
                    (d.status & BME68X_GASM_VALID_MSK) && (d.status & BME68X_HEAT_STAB_MSK)};
    return 0;
}

// the same for the BME690 (BME690 SensorAPI)
static int measure690(const bsec_bme_settings_t *st, sample_t *s)
{
    struct bme69x_conf conf = {.os_hum = st->humidity_oversampling,
                               .os_temp = st->temperature_oversampling,
                               .os_pres = st->pressure_oversampling,
                               .filter = BME69X_FILTER_OFF,
                               .odr = BME69X_ODR_NONE};
    struct bme69x_heatr_conf heatr = {.enable = st->run_gas ? BME69X_ENABLE : BME69X_DISABLE,
                                      .heatr_temp = st->heater_temperature,
                                      .heatr_dur = st->heater_duration};
    int8_t r = bme69x_set_conf(&conf, &dev690);
    if (r == BME69X_OK) {
        r = bme69x_set_heatr_conf(BME69X_FORCED_MODE, &heatr, &dev690);
    }
    if (r == BME69X_OK) {
        r = bme69x_set_op_mode(BME69X_FORCED_MODE, &dev690);
    }
    if (r != BME69X_OK) {
        return r;
    }
    k_usleep(bme69x_get_meas_dur(BME69X_FORCED_MODE, &conf, &dev690) + heatr.heatr_dur * 1000);
    struct bme69x_data d;
    uint8_t n = 0;
    r = bme69x_get_data(BME69X_FORCED_MODE, &d, &n, &dev690);
    if (r != BME69X_OK || n == 0 || !(d.status & BME69X_NEW_DATA_MSK)) {
        return r ? r : -1;
    }
    *s = (sample_t){d.temperature, d.humidity, d.pressure, d.gas_resistance,
                    (d.status & BME69X_GASM_VALID_MSK) && (d.status & BME69X_HEAT_STAB_MSK)};
    return 0;
}

// one measurement, then bsec_do_steps()
static void step(const bsec_bme_settings_t *st, int64_t ts_ns)
{
    sample_t d;
    int r = chip == IAQ_BME690 ? measure690(st, &d) : measure680(st, &d);
    if (r) {
        LOG_WRN("event=measure_failed result=%d", r);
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
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_TEMPERATURE, .signal = d.t, .time_stamp = ts_ns};
    }
    if (pd & BSEC_PROCESS_HUMIDITY) {
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_HUMIDITY, .signal = d.rh, .time_stamp = ts_ns};
    }
    if (pd & BSEC_PROCESS_PRESSURE) {
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_PRESSURE, .signal = d.p, .time_stamp = ts_ns};
    }
    if ((pd & BSEC_PROCESS_GAS) && d.gas_valid) {
        in[ni++] = (bsec_input_t){.sensor_id = BSEC_INPUT_GASRESISTOR, .signal = d.gas, .time_stamp = ts_ns};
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
        case BSEC_OUTPUT_BREATH_VOC_EQUIVALENT: v.voc = s; v.has_voc = true; break;
        case BSEC_OUTPUT_TVOC_EQUIVALENT: v.voc = s; v.has_voc = true; break;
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
        // each 4 h, and when the accuracy goes up (README "BSEC"); the first result after the
        // start only sets the reference
        if (vals.at_ms >= 0 && saved_acc < 0) {
            saved_acc = vals.accuracy;
        }
        if (nl_bsec_save_due(vals.at_ms >= 0 ? vals.accuracy : 255, saved_acc, k_uptime_get() - saved_ms, SAVE_MS)) {
            save_locked();
        }
        k_mutex_unlock(&lock);
        k_sleep(K_TIMEOUT_ABS_MS(next_ms));
    }
}

K_THREAD_STACK_DEFINE(bsec_stack, STACK);
static struct k_thread bsec_t;

// chip ID and variant only: a BME280 (chip ID 0x60) at the same address stays untouched
static int variant_at(const struct device *bus, uint8_t addr)
{
    uint8_t reg = 0xD0, id = 0, var = 0xFF;
    if (!device_is_ready(bus) || i2c_write_read(bus, addr, &reg, 1, &id, 1) != 0 || id != CHIP_ID) {
        return -1;
    }
    reg = 0xF0;
    return i2c_write_read(bus, addr, &reg, 1, &var, 1) == 0 ? var : -1;
}

// init through the SensorAPI (soft reset, calibration data)
static bool chip_init(iaq_chip_t c)
{
    int8_t r;
    if (c == IAQ_BME690) {
        memset(&dev690, 0, sizeof(dev690));
        dev690.intf = BME69X_I2C_INTF;
        dev690.intf_ptr = &intf;
        dev690.read = api_read;
        dev690.write = api_write;
        dev690.delay_us = api_delay;
        dev690.amb_temp = 22;
        r = bme69x_init(&dev690);
    } else {
        memset(&dev680, 0, sizeof(dev680));
        dev680.intf = BME68X_I2C_INTF;
        dev680.intf_ptr = &intf;
        dev680.read = api_read;
        dev680.write = api_write;
        dev680.delay_us = api_delay;
        dev680.amb_temp = 22;
        r = bme68x_init(&dev680);
    }
    if (r) {
        LOG_WRN("event=init_failed chip=%s bus=%s addr=0x%02x result=%d", c == IAQ_BME690 ? "BME690" : "BME680",
                intf.bus->name, intf.addr, r);
    }
    return r == 0;
}

iaq_chip_t iaq_find(void)
{
    static const struct device *const buses[] = {DEVICE_DT_GET(DT_NODELABEL(i2c22)), DEVICE_DT_GET(DT_NODELABEL(i2c30))};
    static const uint8_t addrs[] = {0x76, 0x77};
    // the BME690 first (README "BSEC (IAQ)"): bus i2c22, then i2c30; 0x76, then 0x77
    for (int want = VARIANT_BME690;; want = VARIANT_BME680) {
        for (size_t b = 0; b < ARRAY_SIZE(buses); b++) {
            for (size_t a = 0; a < ARRAY_SIZE(addrs); a++) {
                if (variant_at(buses[b], addrs[a]) == want) {
                    intf = (intf_t){buses[b], addrs[a]};
                    chip = want == VARIANT_BME690 ? IAQ_BME690 : IAQ_BME680;
                    return chip;
                }
            }
        }
        if (want == VARIANT_BME680) {
            return IAQ_NONE;
        }
    }
}

int iaq_start(bool lp)
{
    if (iaq_find() == IAQ_NONE) {
        snprintf(info, sizeof(info), "no BME680 or BME690");
        return -ENODEV;
    }
    bool b690 = chip == IAQ_BME690;
    lp_mode = lp;
    // BSEC first: the chip init resets the chip, and after that the Zephyr BME680 driver gives
    // wrong values (2026-12-20: humidity 100 %). Thus a BSEC error must come before the init.
    if (bsec_get_instance_size() > sizeof(inst)) {
        LOG_ERR("event=init_failed reason=instance_size need=%u", (unsigned)bsec_get_instance_size());
        snprintf(info, sizeof(info), "BSEC instance too large");
        return -ENOMEM;
    }
    const uint8_t *cfg = b690 ? (lp ? rk_bsec_config_690_3s : rk_bsec_config_690_300s)
                              : (lp ? rk_bsec_config_680_3s : rk_bsec_config_680_300s);
    bsec_library_return_t r = bsec_init(inst);
    if (r == BSEC_OK) {
        r = bsec_set_configuration(inst, cfg, BSEC_MAX_PROPERTY_BLOB_SIZE, work, sizeof(work));
    }
    if (r != BSEC_OK) {
        LOG_ERR("event=init_failed call=bsec_set_configuration result=%d", r);
        snprintf(info, sizeof(info), "BSEC init failed (%d)", r);
        return -EIO;
    }
    if (state_in_len[b690]) {
        r = bsec_set_state(inst, state_in[b690], state_in_len[b690], work, sizeof(work));
        LOG_INF("event=state_restored bytes=%u result=%d", (unsigned)state_in_len[b690], r);
    }
    uint8_t outs[11] = {
        BSEC_OUTPUT_IAQ,
        BSEC_OUTPUT_STATIC_IAQ,
        BSEC_OUTPUT_CO2_EQUIVALENT,
        BSEC_OUTPUT_RAW_PRESSURE,
        BSEC_OUTPUT_RAW_GAS,
        BSEC_OUTPUT_STABILIZATION_STATUS,
        BSEC_OUTPUT_RUN_IN_STATUS,
        BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_TEMPERATURE,
        BSEC_OUTPUT_SENSOR_HEAT_COMPENSATED_HUMIDITY,
    };
    size_t n = 9;
    // VOC (Integration Guide AN011-3301-00, p. 9-10): breath VOC for the BME680; TVOC for the
    // BME690 in LP only; none for the BME690 in ULP. A wrong one gives -35.
    if (!b690) {
        outs[n++] = BSEC_OUTPUT_BREATH_VOC_EQUIVALENT;
    } else if (lp) {
        outs[n++] = BSEC_OUTPUT_TVOC_EQUIVALENT;
    }
    bsec_sensor_configuration_t req[ARRAY_SIZE(outs)];
    for (size_t i = 0; i < n; i++) {
        req[i].sensor_id = outs[i];
        req[i].sample_rate = lp ? BSEC_SAMPLE_RATE_LP : BSEC_SAMPLE_RATE_ULP;   // must match the config
    }
    bsec_sensor_configuration_t required[BSEC_MAX_PHYSICAL_SENSOR];
    uint8_t n_required = BSEC_MAX_PHYSICAL_SENSOR;
    r = bsec_update_subscription(inst, req, n, required, &n_required);
    if (r < 0) {
        LOG_ERR("event=init_failed call=bsec_update_subscription result=%d", r);
        snprintf(info, sizeof(info), "BSEC subscription failed (%d)", r);
        return -EIO;
    }
    if (r > 0) {
        LOG_WRN("event=bsec_warning call=bsec_update_subscription result=%d", r);
    }
    if (!chip_init(chip)) {
        snprintf(info, sizeof(info), "%s init failed", b690 ? "BME690" : "BME680");
        return -EIO;
    }
    bsec_version_t v;
    bsec_get_version(inst, &v);
    snprintf(info, sizeof(info), "%s, BSEC %d.%d.%d.%d, %s, %s 0x%02x", b690 ? "BME690" : "BME680", v.major, v.minor,
             v.major_bugfix, v.minor_bugfix, lp ? "LP 3 s" : "ULP 300 s",
             intf.bus == DEVICE_DT_GET(DT_NODELABEL(i2c30)) ? "i2c30" : "i2c22", intf.addr);
    saved_ms = k_uptime_get();
    running = true;
    k_thread_create(&bsec_t, bsec_stack, K_THREAD_STACK_SIZEOF(bsec_stack), bsec_thread, NULL, NULL, NULL, 7, K_FP_REGS,
                    K_NO_WAIT);
    k_thread_name_set(&bsec_t, "bsec");
    LOG_INF("event=ready info=\"%s\" instance_bytes=%u", info, (unsigned)bsec_get_instance_size());
    return 0;
}
