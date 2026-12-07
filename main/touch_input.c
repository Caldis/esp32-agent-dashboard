/*
 * touch_input — CST9217 gesture & tap router (v8.0, 3-Tab x Subpages).
 *
 * 3 top-level tabs matching the 3 physical keys (BOOT / PWR / USER):
 *   Tab 0 (Agent):   dashboard <-> telemetry (subpages 0: 用量, 1: 资产, 2: 系统)
 *   Tab 1 (Clock):   clock
 *   Tab 2 (Weather): weather
 *
 * Gestures:
 *   - Swipe Left / Right: cycle the 3 top-level tabs (Agent <-> Clock <-> Weather)
 *   - Swipe Up / Down (inside Tab 0): dashboard <-> telemetry
 *   - Short Tap:
 *       on telemetry -> tap top tab strip (y 110..165) jumps directly to 用量/资产/系统;
 *                       tap body cycles subpages 0->1->2->0
 *       on dashboard -> tap bottom tokens area (y>=370, x>=220) opens telemetry;
 *                       tap elsewhere cycles focused agent slot
 *       on clock     -> tap bottom tokens area (y>=370, x>=220) opens telemetry;
 *                       else feedback glow
 *       on weather   -> feedback glow
 */

#include "touch_input.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"
#include "bsp/esp-bsp.h"

#include "agent_state.h"
#include "harness/scene_framework.h"
#include "scene_trans.h"
#include "scenes/scenes.h"
#include "ui_glow.h"

static const char *TAG = "touch_in";

/* 3 top-level tabs matching physical BOOT / PWR / USER */
static const char *const k_tab_home[] = {
    "dashboard",   /* Tab 0: Agent */
    "clock",       /* Tab 1: Clock */
    "weather",     /* Tab 2: Weather */
};
#define TAB_RING_N 3

static bool     s_down = false;
static int32_t  s_down_x = 0;
static int32_t  s_down_y = 0;
static uint32_t s_down_ms = 0;

static int scene_idx_to_tab(int idx)
{
    if (idx == scene_fw_find_by_id("dashboard") ||
        idx == scene_fw_find_by_id("telemetry")) return 0;
    if (idx == scene_fw_find_by_id("clock"))     return 1;
    if (idx == scene_fw_find_by_id("weather"))   return 2;
    return 0;
}

static void swipe_async_cb(void *arg)
{
    int dir = (int)(intptr_t)arg;
    int cur_idx = scene_trans_target();
    if (cur_idx < 0) cur_idx = scene_fw_current_index();

    int cur_tab = scene_idx_to_tab(cur_idx);
    int next_tab = (cur_tab + (dir >= 0 ? 1 : -1) + TAB_RING_N) % TAB_RING_N;
    int target_idx = scene_fw_find_by_id(k_tab_home[next_tab]);
    if (target_idx >= 0 && target_idx != cur_idx) {
        scene_trans_switch(target_idx);
    } else {
        ui_glow_ping(&UI_GLOW_KEY);
    }
}

static void vswipe_async_cb(void *arg)
{
    int up = (int)(intptr_t)arg;
    int cur_idx = scene_trans_target();
    if (cur_idx < 0) cur_idx = scene_fw_current_index();
    int dash_idx = scene_fw_find_by_id("dashboard");
    int tel_idx  = scene_fw_find_by_id("telemetry");

    if (up && cur_idx == dash_idx && tel_idx >= 0) {
        agent_state_set_subpage(0);
        scene_trans_switch(tel_idx);
    } else if (!up && cur_idx == tel_idx && dash_idx >= 0) {
        scene_trans_switch(dash_idx);
    } else {
        ui_glow_ping(&UI_GLOW_KEY);
    }
}

typedef struct {
    int32_t x;
    int32_t y;
    bool    has_pt;
} tap_req_t;

static tap_req_t s_tap_req;

static void tap_async_cb(void *arg)
{
    (void)arg;
    const scene_t *cur = scene_fw_current();
    if (!cur || !cur->id) return;

    if (strcmp(cur->id, "telemetry") == 0) {
        if (s_tap_req.has_pt && s_tap_req.y >= 110 && s_tap_req.y <= 168) {
            uint8_t sp = (s_tap_req.x < 160) ? 0 : ((s_tap_req.x < 320) ? 1 : 2);
            agent_state_set_subpage(sp);
        } else {
            agent_state_next_subpage();
        }
        ui_glow_ping(&UI_GLOW_KEY);
        return;
    }

    /* Tapping bottom-right tokens footer on dashboard or clock opens telemetry directly */
    if (s_tap_req.has_pt && s_tap_req.y >= 370 && s_tap_req.x >= 220 &&
        (strcmp(cur->id, "dashboard") == 0 || strcmp(cur->id, "clock") == 0)) {
        int tel_idx = scene_fw_find_by_id("telemetry");
        if (tel_idx >= 0) {
            agent_state_set_subpage(0);
            scene_trans_switch(tel_idx);
            return;
        }
    }

    if (strcmp(cur->id, "dashboard") == 0) {
        agent_state_cycle_focus();
        ui_glow_ping(&UI_GLOW_KEY);
    } else {
        ui_glow_ping(&UI_GLOW_KEY);
    }
}

void touch_input_trigger_swipe(int dir)
{
    agent_state_touch_activity();
    (void)scene_saver_consume();
    bsp_display_lock(-1);
    lv_async_call(swipe_async_cb, (void *)(intptr_t)(dir >= 0 ? 1 : -1));
    bsp_display_unlock();
}

void touch_input_trigger_tap(void)
{
    agent_state_touch_activity();
    (void)scene_saver_consume();
    bsp_display_lock(-1);
    s_tap_req.has_pt = false;
    lv_async_call(tap_async_cb, NULL);
    bsp_display_unlock();
}

static void on_indev_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = (lv_indev_t *)lv_event_get_target(e);
    if (!indev) return;

    if (code == LV_EVENT_PRESSED) {
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);
        s_down = true;
        s_down_x = pt.x;
        s_down_y = pt.y;
        s_down_ms = lv_tick_get();
        return;
    }

    if (code == LV_EVENT_RELEASED && s_down) {
        s_down = false;
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);
        int32_t dx = pt.x - s_down_x;
        int32_t dy = pt.y - s_down_y;
        int32_t adx = dx < 0 ? -dx : dx;
        int32_t ady = dy < 0 ? -dy : dy;
        uint32_t dt = lv_tick_get() - s_down_ms;

        agent_state_touch_activity();
        (void)scene_saver_consume();

        if (adx >= 60 && adx * 2 > ady * 3) {
            int dir = (dx < 0) ? 1 : -1;
            lv_async_call(swipe_async_cb, (void *)(intptr_t)dir);
        } else if (ady >= 60 && ady * 2 > adx * 3) {
            int up = (dy < 0) ? 1 : 0;
            lv_async_call(vswipe_async_cb, (void *)(intptr_t)up);
        } else if (adx < 28 && ady < 28 && dt < 600) {
            s_tap_req.x = pt.x;
            s_tap_req.y = pt.y;
            s_tap_req.has_pt = true;
            lv_async_call(tap_async_cb, NULL);
        }
    }
}

void touch_input_init(void)
{
    lv_indev_t *indev = bsp_display_get_input_dev();
    if (!indev) {
        ESP_LOGW(TAG, "no LVGL touch indev available");
        return;
    }
    lv_indev_add_event_cb(indev, on_indev_event, LV_EVENT_PRESSED, NULL);
    lv_indev_add_event_cb(indev, on_indev_event, LV_EVENT_RELEASED, NULL);
    ESP_LOGI(TAG, "CST9217 touch router attached (3-Tab x Subpages)");
}
