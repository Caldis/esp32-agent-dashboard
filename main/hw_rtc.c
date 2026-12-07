/*
 * hw_rtc — PCF85063A/TP driver + `?hw` board peripheral diagnostics.
 */

#include "hw_rtc.h"
#include "agent_state.h"

#include <stdio.h>
#include <time.h>

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "bsp/esp-bsp.h"
#include "harness/console_protocol.h"

static const char *TAG = "hw_rtc";

#define PCF85063_ADDR       0x51
#define PCF85063_REG_SEC    0x04
#define RTC_I2C_TIMEOUT_MS  50

#define MIN_VALID_EPOCH     1704067200u  /* 2024-01-01 00:00:00 UTC */

static i2c_master_dev_handle_t s_rtc_dev = NULL;
static bool                    s_present = false;

static uint8_t bcd_to_bin(uint8_t v)
{
    return (uint8_t)(((v >> 4) * 10u) + (v & 0x0Fu));
}

static uint8_t bin_to_bcd(uint8_t v)
{
    return (uint8_t)(((v / 10u) << 4) | (v % 10u));
}

/* Howard Hinnant's civil-from-days inverse: pure-C UTC calendar → Unix epoch,
 * independent of process TZ environment variable. */
static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= (m <= 2) ? 1 : 0;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

bool hw_rtc_init(void)
{
    if (s_rtc_dev != NULL) return s_present;
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == NULL) {
        ESP_LOGW(TAG, "no I2C bus — PCF85063 disabled");
        return false;
    }
    if (i2c_master_probe(bus, PCF85063_ADDR, RTC_I2C_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGW(TAG, "PCF85063 not found at 0x%02X", PCF85063_ADDR);
        return false;
    }
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = PCF85063_ADDR,
        .scl_speed_hz    = 100000,
    };
    if (i2c_master_bus_add_device(bus, &cfg, &s_rtc_dev) != ESP_OK) {
        ESP_LOGW(TAG, "failed to attach PCF85063 I2C device");
        s_rtc_dev = NULL;
        return false;
    }
    s_present = true;
    ESP_LOGI(TAG, "PCF85063 RTC online at 0x%02X", PCF85063_ADDR);
    return true;
}

bool hw_rtc_is_present(void)
{
    return s_present;
}

bool hw_rtc_read_epoch(uint32_t *out_epoch, bool *out_os_flag)
{
    if (out_os_flag) *out_os_flag = true;
    if (!s_present || s_rtc_dev == NULL) return false;

    uint8_t reg = PCF85063_REG_SEC;
    uint8_t raw[7] = {0};
    if (i2c_master_transmit_receive(s_rtc_dev, &reg, 1, raw, sizeof(raw),
                                    RTC_I2C_TIMEOUT_MS) != ESP_OK) {
        return false;
    }

    bool os_stop = (raw[0] & 0x80u) != 0;
    if (out_os_flag) *out_os_flag = os_stop;
    if (os_stop) return false;

    unsigned sec  = bcd_to_bin(raw[0] & 0x7Fu);
    unsigned min  = bcd_to_bin(raw[1] & 0x7Fu);
    unsigned hour = bcd_to_bin(raw[2] & 0x3Fu);
    unsigned day  = bcd_to_bin(raw[3] & 0x3Fu);
    unsigned mon  = bcd_to_bin(raw[5] & 0x1Fu);
    unsigned year = 2000u + bcd_to_bin(raw[6]);

    if (year < 2024u || year > 2099u || mon < 1u || mon > 12u ||
        day < 1u || day > 31u || hour > 23u || min > 59u || sec > 59u) {
        return false;
    }

    int64_t days = days_from_civil((int)year, mon, day);
    int64_t epoch = days * 86400 + (int64_t)hour * 3600 + (int64_t)min * 60 + (int64_t)sec;
    if (epoch < (int64_t)MIN_VALID_EPOCH) return false;

    if (out_epoch) *out_epoch = (uint32_t)epoch;
    return true;
}

bool hw_rtc_write_epoch(uint32_t epoch_utc)
{
    if (!s_present || s_rtc_dev == NULL || epoch_utc < MIN_VALID_EPOCH) return false;

    time_t tt = (time_t)epoch_utc;
    struct tm tmv;
    gmtime_r(&tt, &tmv);

    int yr = tmv.tm_year + 1900;
    if (yr < 2000 || yr > 2099) return false;

    uint8_t buf[8];
    buf[0] = PCF85063_REG_SEC;
    buf[1] = bin_to_bcd((uint8_t)tmv.tm_sec) & 0x7Fu;  /* bit7=0 clears OS */
    buf[2] = bin_to_bcd((uint8_t)tmv.tm_min);
    buf[3] = bin_to_bcd((uint8_t)tmv.tm_hour);
    buf[4] = bin_to_bcd((uint8_t)tmv.tm_mday);
    buf[5] = (uint8_t)(tmv.tm_wday & 0x07);
    buf[6] = bin_to_bcd((uint8_t)(tmv.tm_mon + 1));
    buf[7] = bin_to_bcd((uint8_t)(yr - 2000));

    esp_err_t err = i2c_master_transmit(s_rtc_dev, buf, sizeof(buf), RTC_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PCF85063 write failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

static bool probe_addr(i2c_master_bus_handle_t bus, uint8_t addr)
{
    if (!bus) return false;
    return i2c_master_probe(bus, addr, 30) == ESP_OK;
}

static int cmd_hw(const console_args_t *a)
{
    (void)a;
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    bool has_pmu   = probe_addr(bus, 0x34);
    bool has_rtc   = probe_addr(bus, 0x51);
    bool has_touch = probe_addr(bus, 0x5A);
    bool has_imu   = probe_addr(bus, 0x6B);

    uint32_t rtc_epoch = 0;
    bool rtc_os = true;
    bool rtc_valid = hw_rtc_read_epoch(&rtc_epoch, &rtc_os);

    agent_state_lock();
    agent_state_t *s = agent_state_get();
    int time_src = (int)s->time_source;
    uint32_t host_ep = s->host_epoch_unix;
    int32_t tz = s->host_tz_offset_seconds;
    int batt = s->batt_pct;
    bool chg = s->batt_charging;
    bool vbus = s->vbus_present;
    bool wx_valid = s->weather.valid;
    bool wx_pers = s->weather.persisted;
    uint64_t tok_today = s->tokens_today;
    agent_state_unlock();

    console_reply_ok(
        "{\"i2c\":{\"pmu_0x34\":%s,\"rtc_0x51\":%s,\"touch_0x5a\":%s,\"imu_0x6b\":%s},"
        "\"rtc\":{\"present\":%s,\"valid\":%s,\"os_stop\":%s,\"epoch\":%u},"
        "\"time\":{\"src\":%d,\"epoch\":%u,\"tz\":%d},"
        "\"pmu\":{\"batt_pct\":%d,\"charging\":%s,\"vbus\":%s},"
        "\"persist\":{\"weather_valid\":%s,\"weather_from_nvs\":%s,\"tokens_today\":%u}}",
        has_pmu ? "true" : "false",
        has_rtc ? "true" : "false",
        has_touch ? "true" : "false",
        has_imu ? "true" : "false",
        s_present ? "true" : "false",
        rtc_valid ? "true" : "false",
        rtc_os ? "true" : "false",
        (unsigned)rtc_epoch,
        time_src, (unsigned)host_ep, (int)tz,
        batt, chg ? "true" : "false", vbus ? "true" : "false",
        wx_valid ? "true" : "false", wx_pers ? "true" : "false",
        (unsigned)tok_today);
    return 0;
}

static const console_cmd_t s_cmd_hw = {
    "?hw",
    cmd_hw,
    "Probe I2C peripherals (PCF85063 RTC, AXP2101 PMU, touch, IMU) and persistence state"
};

void hw_rtc_register_cmds(void)
{
    console_protocol_register(&s_cmd_hw);
}
