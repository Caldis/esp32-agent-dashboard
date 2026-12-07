/*
 * touch_input — CST9217 capacitive touch gesture & tap router (v8.0).
 *
 * Uses the LVGL pointer input device already initialized by bsp_display_start().
 *   - Swipe Left / Right (|dx| >= 60, |dx| > 1.5*|dy|): cycle 4 scenes
 *       dashboard -> telemetry -> clock -> weather -> dashboard
 *   - Short Tap (|dx| < 28, |dy| < 28, dt < 600ms):
 *       on telemetry -> cycle subpages (0: Usage, 1: Assets, 2: System)
 *       on dashboard -> cycle focused agent slot (-1 -> 0 -> 1 -> ... -> -1)
 *       on clock/weather -> subtle feedback glow
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Attach LVGL indev event callback. Call once under bsp_display_lock(). */
void touch_input_init(void);

/* Programmatic tap & swipe triggers (safe from any task; used by `dash tap`). */
void touch_input_trigger_tap(void);
void touch_input_trigger_swipe(int dir); /* +1 = next scene, -1 = prev scene */

#ifdef __cplusplus
}
#endif
