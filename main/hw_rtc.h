/*
 * hw_rtc — PCF85063A/TP hardware RTC driver (I2C 0x51) + `?hw` diagnostics.
 *
 * Waveshare ESP32-S3-Touch-AMOLED-2.16 shares GPIO14/15 I2C across AXP2101
 * (0x34), PCF85063 (0x51), CST9217/9220 touch (0x5A), and QMI8658 IMU (0x6B).
 * Best-effort: if the RTC doesn't answer I2C probe, every call degrades
 * cleanly to false so the firmware falls back to ESP32 internal RTC / NVS.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Probe 0x51 on the BSP I2C bus and create a device handle. Idempotent. */
bool hw_rtc_init(void);

bool hw_rtc_is_present(void);

/* Read UTC Unix epoch from PCF85063. Returns true iff the chip answered,
 * the Oscillator-Stop (OS) flag is clear, and the decoded calendar date is
 * in [2024, 2099]. If out_os_flag != NULL, reports the raw OS bit. */
bool hw_rtc_read_epoch(uint32_t *out_epoch, bool *out_os_flag);

/* Write UTC Unix epoch to PCF85063 and clear the OS flag. */
bool hw_rtc_write_epoch(uint32_t epoch_utc);

/* Register the `?hw` console diagnostic command (call before console listen). */
void hw_rtc_register_cmds(void);

#ifdef __cplusplus
}
#endif
