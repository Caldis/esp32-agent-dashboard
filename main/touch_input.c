/*
 * touch_input — CST9217 gesture & tap router. See touch_input.h.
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

/* 4-scene horizontal carousel order */
static const char *const k_scene_ring[] = {
    "dashboard",
    "telemetry",
    "clock",
    "weather",
};
#define SCENE_RING_N ((int)(sizeof(k_scene_ring) / sizeof(k_scene_ring[0])))

static bool     s_down = false;
static int32_t  s_down_x = 0;
static int32_t  s_down_y = 0;
static uint32_t s_down_ms = 0;

static void swipe_async_cb(void *arg)
{
    int dir = (int)(intptr_t)arg;
    int cur_idx = scene_trans_target();
    if (cur_idx < 0) cur_idx = scene_fw_current_index();

    int cur_ring = 0;
    for (int i = 0; i < SCENE_RING_N; ++i) {
        if (scene_fw_find_by_id(k_scene_ring[i]) == cur_idx) {
            cur_ring = i;
            break;
        }
    }
    int next_ring = (cur_ring + (dir >= 0 ? 1 : -1) + SCENE_RING_N) % SCENE_RING_N;
    int target_idx = scene_fw_find_by_id(k_scene_ring[next_ring]);
    if (target_idx >= 0 && target_idx != cur_idx) {
        scene_trans_switch(target_idx);
    } else {
        ui_glow_ping(&UI_GLOW_KEY);
    }
}

static void tap_async_cb(void *arg)
{
    (void)arg;
    const scene_t *cur = scene_fw_current();
    if (!cur || !cur->id) return;

    if (strcmp(cur->id, "telemetry") == 0) {
        agent_state_next_subpage();
        ui_glow_ping(&UI_GLOW_KEY);
    } else if (strcmp(cur->id, "dashboard") == 0) {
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
            /* Swipe left (dx < 0) advances forward; swipe right goes back. */
            int dir = (dx < 0) ? 1 : -1;
            lv_async_call(swipe_async_cb, (void *)(intptr_t)dir);
        } else if (adx < 28 && ady < 28 && dt < 600) {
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
    ESP_LOGI(TAG, "CST9217 touch gesture router attached");
}
