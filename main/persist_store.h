/*
 * persist_store — NVS persistence for standalone/offline desk operation.
 *
 * Persists across cold power-off:
 *   1. Timezone offset + fallback last-known epoch (backs up PCF85063 RTC)
 *   2. Last 5-day weather snapshot (Weather & Clock render immediately at boot)
 *   3. Today's cumulative token baseline (date-keyed, resets at local midnight)
 *
 * Flash-wear guarded: writes are deduplicated and rate-limited.
 */

#pragma once

#include "agent_state.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Restore time (PCF85063 -> ESP32 sys RTC -> NVS fallback), timezone,
 * persisted weather, and today's token baseline into agent_state.
 * Call once at boot after nvs_flash_init(), hw_rtc_init(), agent_state_init(). */
void persist_store_load_all(void);

/* Apply host-synced time: updates agent_state, ESP32 settimeofday(),
 * PCF85063 hardware RTC, and NVS tz_offset/last_epoch. */
void persist_store_on_host_time(uint32_t epoch_utc, int32_t tz_offset_s, bool has_tz);

/* Persist latest weather snapshot to NVS (deduped + rate-limited). */
void persist_store_save_weather(const weather_state_t *w);

/* Persist today's per-agent token breakdown from `dash usage` (rate-limited). */
void persist_store_save_usage(const usage_state_t *u);

/* Periodically checkpoint current epoch & today's tokens to NVS (safe to call
 * from a 5s timer; internally throttled to >=15min for clock, >=60s/+5k for tokens). */
void persist_store_tick(void);

/* Compute current local YYYYMMDD (e.g. 20261207), or 0 if clock unknown. */
uint32_t persist_store_local_ymd(const agent_state_t *st);

#ifdef __cplusplus
}
#endif
