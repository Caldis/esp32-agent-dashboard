/*
 * nav_dots — 见 nav_dots.h。
 */

#include "nav_dots.h"
#include "theme.h"

#include <string.h>

#include "ui_screen.h"
#include "lvgl.h"

/* 屏宽 = 坐标空间。v7.4 之前这里硬写 466，而 466 从来不是面板宽度
 * （见 CLAUDE.md 的 Panel geometry）——凡是靠它【算】出来的居中都会
 * 左偏 7px。用 LV_ALIGN_*_MID 对齐的元素不受影响，那是相对父容器的。 */
#define SCREEN_W     UI_LV_W
#define DOT_N          3
#define DOT_D          8      /* 暗态直径 */
#define DOT_D_ON      10      /* 亮态主圆点直径 */
#define DOT_PILL_W    18      /* 亮态子页胶囊宽（提示位于该 Tab 的扩展子页） */
#define DOT_PILL_H     8
#define DOT_GAP      ((SCREEN_W * 27) / 100)
#define DOT_Y         20

#define OPA_OFF       70
#define OPA_ON       255

/* 3 主 Tab 与物理三键 (BOOT / PWR / USER) 严格 1:1 对齐；
 * telemetry 归属 Tab 0 (Agent 域) 的子页，激活时左点变为胶囊形。 */
static lv_obj_t *s_dot[DOT_N];
static int       s_active = -1;
static bool      s_subpage_mode = false;

static void style_dot(int i, bool on, bool subpage)
{
    const theme_palette_t *pal = theme_current();
    int w = on ? (subpage ? DOT_PILL_W : DOT_D_ON) : DOT_D;
    int h = on ? (subpage ? DOT_PILL_H : DOT_D_ON) : DOT_D;
    lv_obj_set_size(s_dot[i], w, h);
    lv_obj_align(s_dot[i], LV_ALIGN_TOP_MID, (i - 1) * DOT_GAP,
                 DOT_Y + (DOT_D_ON - h) / 2);
    uint32_t col = on
        ? (subpage ? 0x2BB3B1u : (pal ? pal->accent_claude : 0x2BB3B1u))
        : (pal ? pal->text_dim : 0x8A807Au);
    lv_obj_set_style_bg_color(s_dot[i], lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(s_dot[i], on ? OPA_ON : OPA_OFF, 0);
}

void nav_dots_init(void)
{
    if (s_dot[0]) return;

    for (int i = 0; i < DOT_N; ++i) {
        s_dot[i] = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(s_dot[i]);
        lv_obj_set_style_radius(s_dot[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(s_dot[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(s_dot[i], LV_OBJ_FLAG_SCROLLABLE);
        style_dot(i, false, false);
    }
    s_active = -1;
    s_subpage_mode = false;
}

void nav_dots_set_scene(const char *scene_id)
{
    if (!s_dot[0] || !scene_id) return;

    int want = -1;
    bool sub = false;
    if (strcmp(scene_id, "dashboard") == 0)      { want = 0; sub = false; }
    else if (strcmp(scene_id, "telemetry") == 0) { want = 0; sub = true;  }
    else if (strcmp(scene_id, "clock") == 0)     { want = 1; sub = false; }
    else if (strcmp(scene_id, "weather") == 0)   { want = 2; sub = false; }

    if (want == s_active && sub == s_subpage_mode) return;

    if (s_active >= 0 && s_active != want) style_dot(s_active, false, false);
    if (want >= 0) style_dot(want, true, sub);
    s_active = want;
    s_subpage_mode = sub;
}
