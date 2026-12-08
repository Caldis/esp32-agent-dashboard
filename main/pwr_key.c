/*
 * pwr_key.c — thin app facade over bsp/pmu.h (AXP2101 in esp-harness BSP).
 * Feeds periodic battery telemetry from bsp_pmu into agent_state.
 */

#include "pwr_key.h"
#include "agent_state.h"
#include "bsp/pmu.h"

static void on_battery_update(const bsp_pmu_battery_t *info, void *usr_data)
{
    (void)usr_data;
    if (!info) return;
    agent_state_lock();
    agent_state_t *s = agent_state_get();
    s->batt_pct      = info->batt_pct;
    s->batt_charging = info->charging;
    s->vbus_present  = info->vbus_present;
    agent_state_unlock();
}

bool pwr_key_init(void)
{
    bsp_pmu_set_battery_handler(on_battery_update, NULL);
    return bsp_pmu_init();
}

void pwr_key_set_handler(pwr_key_cb_t cb, void *usr_data)
{
    bsp_pmu_set_pwr_handler(cb, usr_data);
}
