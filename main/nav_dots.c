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
#define DOT_N          4
#define DOT_D          8      /* 暗态直径 */
#define DOT_D_ON      10      /* 亮态略大一点，颜色之外再给一个形状线索 */
#define DOT_Y         20

#define OPA_OFF       70
#define OPA_ON       255

static const char *DOT_SCENE[DOT_N] = { "dashboard", "telemetry", "clock", "weather" };
static const int   DOT_DX[DOT_N]    = { -108, -36, 36, 108 };

static lv_obj_t *s_dot[DOT_N];
static int       s_active = -1;

static void style_dot(int i, bool on)
{
    const theme_palette_t *pal = theme_current();
    int d = on ? DOT_D_ON : DOT_D;
    lv_obj_set_size(s_dot[i], d, d);
    /* TOP_MID 锚的是上边缘，所以尺寸一变圆心就会下移。把差值的一半补回
     * y，让点【原地】长大——一排点里 1px 的上下错位是看得见的。 */
    lv_obj_align(s_dot[i], LV_ALIGN_TOP_MID, DOT_DX[i],
                 DOT_Y + (DOT_D_ON - d) / 2);
    lv_obj_set_style_bg_color(s_dot[i],
        lv_color_hex(on ? (pal ? pal->accent_claude : 0x2BB3B1)
                        : (pal ? pal->text_dim : 0x8A807A)), 0);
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
        style_dot(i, false);   /* 位置也在这里设（尺寸变化要补 y） */
    }
    s_active = -1;
}

void nav_dots_set_scene(const char *scene_id)
{
    if (!s_dot[0]) return;

    int want = -1;
    for (int i = 0; i < DOT_N; ++i) {
        if (scene_id && strcmp(scene_id, DOT_SCENE[i]) == 0) { want = i; break; }
    }
    if (want == s_active) return;      /* 去重：不重绘没变的东西 */

    if (s_active >= 0) style_dot(s_active, false);
    if (want    >= 0) style_dot(want, true);
    s_active = want;
}
