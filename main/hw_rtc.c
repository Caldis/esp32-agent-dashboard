/*
 * hw_rtc.c — thin app facade over bsp/rtc.h (PCF85063A in esp-harness BSP)
 * plus the `?hw` combined peripheral & persistence diagnostic command.
 */

#include "hw_rtc.h"
#include "agent_state.h"

#include "bsp/esp-bsp.h"
#include "bsp/rtc.h"
#include "driver/i2c_master.h"
#include "harness/console_protocol.h"

bool hw_rtc_init(void)       { return bsp_rtc_init(); }
bool hw_rtc_is_present(void) { return bsp_rtc_is_present(); }

bool hw_rtc_read_epoch(uint32_t *out_epoch, bool *out_os_flag)
{
    return bsp_rtc_read_epoch(out_epoch, out_os_flag);
}

bool hw_rtc_write_epoch(uint32_t epoch_utc)
{
    return bsp_rtc_write_epoch(epoch_utc);
}

static bool probe_addr(i2c_master_bus_handle_t bus, uint8_t addr)
{
    return bus != NULL && i2c_master_probe(bus, addr, 30) == ESP_OK;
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
    bool rtc_valid = bsp_rtc_read_epoch(&rtc_epoch, &rtc_os);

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
        bsp_rtc_is_present() ? "true" : "false",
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
