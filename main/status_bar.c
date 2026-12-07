#include "status_bar.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"
#include "cjk_font.h"   /* clock_font — the rounded digits face */
#include "ui_type.h"
#include "ui_glow.h"
#include "harness/scene_framework.h"

#define COL_TEXT       0xF3EEE2
#define COL_TEXT_DIM   0x8A807A
#define COL_TEAL       0x2BB3B1
#define COL_WARN       0xE0A030   /* amber — "waiting for host" */
#define COL_DANGER     0xE0503C   /* red   — "host disconnected" */

/* Connection health: snapshots (with the bridge's 10s keepalive) should always
 * be recent. If none has arrived for STALE_MS, the host/bridge link is down —
 * say so on-screen instead of freezing on stale data. 12s = one keepalive
 * period + 2s slack: one missed keepalive means the link IS down (the bridge
 * detects port loss in <1s and reconnect-pushes immediately, so a healthy
 * link never goes this quiet); the old 25s made an unplugged device lie
 * about live agents for close to half a minute. */
#define CONN_STALE_MS  12000u
enum { CONN_OK = 0, CONN_WAITING, CONN_STALE };

/* Geometry (v4.4 type-scale pass): footer numbers moved to BODY(36)
 * and captions to CAPTION(20) — the 28/12 originals measured 9'/4' of
 * visual angle at 0.6 m, below every legibility floor. The columns sit
 * lower and wider apart to make room.
 *
 * v4.5: numbers now align TOP_MID over their caption (a number and its
 * caption share the column's dx, so the number centres over the
 * caption instead of left-hanging off it).
 *
 * v6.1: the column pair is SYMMETRIC about the screen mid (dx = ±77,
 * same 154px separation). The old -92/+62 was v4.5 drift ("don't move
 * the captions") — its midpoint sat at x218, 15px left of centre,
 * which read as the whole footer leaning left (user call), worst in
 * idle where both numbers are a lone "0". */
#define HEADER_Y        56   /* time, top-center */
#define CONN_DOT_D      16   /* connection dot diameter (~1.3 mm @305 ppi) */
#define CONN_DOT_Y      24   /* sits in the band the old text pill used,
                              * clear of the 48 px clock at HEADER_Y */
/* v6.6: shifted off centre. The nav_dots key indicators now own the
 * top-centre slot, and the middle one sits exactly where this used to
 * be. v6.6 final: the dots moved UP to y 8..18 instead, so this stays
 * where it has always been (top-centre, y 24..40) with 6px of clearance
 * below them. Separating by ROW beats separating by column — the conn
 * dot is health, the nav dots are position, and stacking them keeps each
 * row meaning one thing. */
#define CONN_DOT_DX      0
#define FOOTER_Y       392   /* numbers row (36 px line ends ≈435) */
#define FOOTER_CAP_Y   438   /* captions row (20 px line ends ≈462) */
#define FOOTER_LEFT_DX  (-77)   /* active column centre (x156) */
#define FOOTER_RIGHT_DX  (77)   /* tokens column centre (x310) */

void status_bar_format_date(char *buf, size_t cap, const agent_state_t *st)
{
    static const char *const WDAY_ZH[7] = {
        "周日", "周一", "周二", "周三", "周四", "周五", "周六"
    };
    if (st->host_epoch_unix > 0) {
        uint32_t now = st->host_epoch_unix
                     + (lv_tick_get() - st->host_clock_received_ms) / 1000;
        int64_t tz_now = (int64_t)now + (int64_t)st->host_tz_offset_seconds;
        time_t tt = (time_t)tz_now;
        struct tm tmv;
        gmtime_r(&tt, &tmv);
        int wd = (tmv.tm_wday >= 0 && tmv.tm_wday < 7) ? tmv.tm_wday : 0;
        snprintf(buf, cap, "%d/%d %s", tmv.tm_mon + 1, tmv.tm_mday, WDAY_ZH[wd]);
    } else {
        buf[0] = '\0';
    }
}

void status_bar_format_time(char *buf, size_t cap, const agent_state_t *st)
{
    if (st->host_epoch_unix > 0) {
        uint32_t now = st->host_epoch_unix
                     + (lv_tick_get() - st->host_clock_received_ms) / 1000;
        int64_t tz_now = (int64_t)now + (int64_t)st->host_tz_offset_seconds;
        time_t tt = (time_t)tz_now;
        struct tm tmv;
        gmtime_r(&tt, &tmv);
        snprintf(buf, cap, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
    } else {
        snprintf(buf, cap, "--:--");
    }
}

static void fmt_tokens(char *buf, size_t cap, uint64_t tok)
{
    if (tok < 1000) {
        snprintf(buf, cap, "%u", (unsigned)tok);
    } else if (tok < 100000) {
        snprintf(buf, cap, "%.1fk", (double)tok / 1000.0);
    } else {
        snprintf(buf, cap, "%uk", (unsigned)(tok / 1000));
    }
}

/* dx = horizontal offset from screen mid. TOP_MID alignment persists
 * across lv_label_set_text, so a number stays centred over its caption
 * as its digit count changes (same idiom as the top clock). */
static lv_obj_t *mk(lv_obj_t *parent, const lv_font_t *font, uint32_t color,
                    int dx, int y, const char *init)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(l, font, 0);
    lv_label_set_text(l, init);
    lv_obj_align(l, LV_ALIGN_TOP_MID, dx, y);
    return l;
}

void status_bar_create(lv_obj_t *parent, status_bar_t *sb)
{
    /* Top clock: the rounded digits font (same family as scene_clock's
     * big face — "the small clock becomes the big clock"). */
    sb->time_lbl = lv_label_create(parent);
    lv_obj_set_style_text_color(sb->time_lbl, lv_color_hex(COL_TEXT), 0);
    { const lv_font_t *tf = clock_font(48);
      lv_obj_set_style_text_font(sb->time_lbl,
                                 tf ? tf : &lv_font_montserrat_48, 0); }
    lv_label_set_text(sb->time_lbl, "--:--");
    lv_obj_align(sb->time_lbl, LV_ALIGN_TOP_MID, 0, HEADER_Y);

    sb->active_num = mk(parent, ui_type_bold(UI_T_BODY),
                        COL_TEAL, FOOTER_LEFT_DX, FOOTER_Y, "0");
    sb->active_cap = mk(parent, ui_type(UI_T_CAPTION),
                        COL_TEXT_DIM, FOOTER_LEFT_DX, FOOTER_CAP_Y, "active");
    sb->token_num  = mk(parent, ui_type_bold(UI_T_BODY),
                        COL_TEXT, FOOTER_RIGHT_DX, FOOTER_Y, "0");
    sb->token_cap  = mk(parent, ui_type(UI_T_CAPTION),
                        COL_TEXT_DIM, FOOTER_RIGHT_DX, FOOTER_CAP_Y, "tokens");

    /* v6.9: 链路状态的小圆点已移除，改用整圈边缘辉光（见
     * status_bar_update）。conn_state 仍然缓存，避免每 tick 重复调用。 */
    sb->conn_state = -1;   /* force first update to apply */
}

/* 两列从底部屏幕外进/出，token 列晚一拍（70ms）。out_dist 150 足够让
 * 20px 的 caption 行（底墨 ~462）整体退出 466 的屏幕。 */
int status_bar_trans_actors(const status_bar_t *sb, trans_actor_t *out)
{
    static const struct { const char *key; uint16_t delay; } SPEC[] = {
        { TRANS_KEY_SB_ACTIVE_NUM,  0 },
        { TRANS_KEY_SB_ACTIVE_CAP,  0 },
        { TRANS_KEY_SB_TOKEN_NUM,  70 },
        { TRANS_KEY_SB_TOKEN_CAP,  70 },
    };
    lv_obj_t *objs[STATUS_BAR_TRANS_ACTORS] = {
        sb->active_num, sb->active_cap, sb->token_num, sb->token_cap,
    };
    for (int i = 0; i < STATUS_BAR_TRANS_ACTORS; ++i) {
        out[i] = (trans_actor_t){
            .obj = objs[i], .dir = TRANS_FROM_BOTTOM, .ch = TROPA_TEXT,
            .base_opa = 255, .out_dist = 150,
            .delay_ms = SPEC[i].delay, .key = SPEC[i].key,
        };
    }
    return STATUS_BAR_TRANS_ACTORS;
}

/* lv_label_set_text 不比较内容，同文重设也会 realloc + 全域失效。这三个
 * 标签每 tick 都被推一次，内容却一分钟才变一次——转场窗口里这就是每帧
 * 白挨的三块脏矩形。先比后写。 */
static void label_set_if_changed(lv_obj_t *l, const char *txt)
{
    const char *cur = lv_label_get_text(l);
    if (cur && strcmp(cur, txt) == 0) return;
    lv_label_set_text(l, txt);
}

void status_bar_update(status_bar_t *sb, const agent_state_t *st)
{
    char buf[16];
    status_bar_format_time(buf, sizeof(buf), st);
    label_set_if_changed(sb->time_lbl, buf);

    char left[16];
    snprintf(left, sizeof(left), "%d", st->running + st->waiting);
    label_set_if_changed(sb->active_num, left);

    fmt_tokens(buf, sizeof(buf), st->tokens_today);
    label_set_if_changed(sb->token_num, buf);

    /* Connection health. On standalone ambient scenes (clock / weather),
     * stay calm when offline instead of holding a harsh full-ring red alarm
     * (the board is now autonomous with PCF85063 RTC + NVS weather). Keep
     * the link-loss glow on agent scenes where stale slots would mislead. */
    const scene_t *cur = scene_fw_current();
    bool standalone_scene = (cur != NULL &&
        (strcmp(cur->id, "clock") == 0 || strcmp(cur->id, "weather") == 0));

    int conn;
    if (standalone_scene) {
        conn = CONN_OK;
    } else if (!st->ever_received) {
        conn = CONN_WAITING;
    } else if ((lv_tick_get() - st->last_snapshot_ms) > CONN_STALE_MS) {
        conn = CONN_STALE;
    } else {
        conn = CONN_OK;
    }
    /* Shared across all scenes: switching from a stale agent scene to a
     * standalone clock/weather scene must always clear the global glow. */
    static int s_glow_conn = -1;
    sb->conn_state = conn;
    if (conn != s_glow_conn) {
        s_glow_conn = conn;
        if (conn == CONN_OK)           ui_glow_sustain_clear();
        else if (conn == CONN_WAITING) ui_glow_sustain(&UI_GLOW_WAITING);
        else                           ui_glow_sustain(&UI_GLOW_LOST);
    }
}
