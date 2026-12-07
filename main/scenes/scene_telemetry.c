/*
 * scene_telemetry — cross-cutting Agent Telemetry & Asset Profile (v8.0).
 *
 * Magpie-inspired 3-subpage overview driven by host `dash usage` + live
 * hardware/state telemetry (AXP2101 battery, PCF85063 RTC, United Memory):
 *   Subpage 0 (用量): Today's total token burn, cache hit %, CC/CX/AG
 *                     proportional bar + legend, 6-hour activity bars.
 *   Subpage 1 (资产): Top 4 Skill / MCP / Tool calls with color-coded bars
 *                     + active models strip.
 *   Subpage 2 (系统): Battery/USB power, RTC time source, United Memory
 *                     pending proposals, active sessions + uptime/heap.
 *
 * Tap screen (or `dash tap` / `dash subpage`) cycles subpages; swipe
 * left/right or BOOT key switches scenes. Uses only ui_type() tiers
 * (>=20px), zero per-frame big-label anims, and dirty-checked updates
 * so idle refresh stays at 66ms with zero dropped frames.
 */

#include "scenes.h"
#include "agent_state.h"
#include "status_bar.h"
#include "theme.h"
#include "cjk_font.h"
#include "ui_type.h"
#include "ui_screen.h"
#include "scene_trans.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lvgl.h"

#define SCREEN_W        UI_LV_W
#define COL_BG          0x0B0A09
#define COL_SURFACE     0x1C1814
#define COL_TRACK       0x26211D
#define COL_TEXT        0xF3EEE2
#define COL_DIM         0x8A807A
#define COL_MUTE        0x5A514A
#define COL_TEAL        0x2BB3B1
#define COL_TEAL_HI     0x48D4D2
#define COL_TEAL_BG     0x112B2B
#define COL_GOLD        0xE0B43C
#define COL_CC          0xE08A4B   /* Claude Code warm terracotta */
#define COL_CX          0x2BB3B1   /* Codex teal */
#define COL_AG          0x9B7BEA   /* Antigravity violet */
#define COL_DANGER      0xD95B5B

#define TAB_BAR_Y       122
#define TAB_BAR_H        36
#define PAGE_Y          166
#define PAGE_H          282

#define TEL_A_TABS        0
#define TEL_A_PAGE        1
#define TEL_ACTOR_N       2
#define TEL_OUT_DIST    380

static const char *const k_tab_names[TELEMETRY_SUBPAGES] = {
    "用量", "资产", "系统"
};

typedef struct {
    lv_obj_t *card;
    lv_obj_t *stripe;
    lv_obj_t *tag_lbl;
    lv_obj_t *name_lbl;
    lv_obj_t *cnt_lbl;
    lv_obj_t *bar_fill;
} asset_row_ui_t;

typedef struct {
    lv_obj_t *card;
    lv_obj_t *title_lbl;
    lv_obj_t *val_lbl;
    lv_obj_t *sub_lbl;
} sys_card_ui_t;

typedef struct {
    status_bar_t sb;
    lv_timer_t  *timer;

    /* Tab strip */
    lv_obj_t *tab_bar;
    lv_obj_t *tab_lbl[TELEMETRY_SUBPAGES];
    lv_obj_t *tab_ind;

    /* Shared page wrapper (transition actor) */
    lv_obj_t *page_wrap;
    lv_obj_t *pages[TELEMETRY_SUBPAGES];

    /* Subpage 0: Usage */
    lv_obj_t *hero_tok;
    lv_obj_t *cache_pill;
    lv_obj_t *cache_lbl;
    lv_obj_t *bar_cc;
    lv_obj_t *bar_cx;
    lv_obj_t *bar_ag;
    lv_obj_t *leg_cc;
    lv_obj_t *leg_cx;
    lv_obj_t *leg_ag;
    lv_obj_t *out_lbl;
    lv_obj_t *hist_fill[USAGE_BARS_COUNT];
    lv_obj_t *hint_lbl;

    /* Subpage 1: Assets */
    asset_row_ui_t asset_rows[USAGE_ASSETS_MAX];
    lv_obj_t      *asset_empty;
    lv_obj_t      *models_lbl;

    /* Subpage 2: System */
    sys_card_ui_t sys_cards[4];
    lv_obj_t     *sys_foot;

    /* Dirty tracking to prevent needless tiny_ttf re-rasterisation */
    int      last_subpage;
    uint32_t last_usage_digest;
    uint32_t last_sys_digest;
} tel_t;

static void fmt_tok(char *buf, size_t cap, uint64_t n)
{
    if (n >= 1000000ULL) {
        snprintf(buf, cap, "%.1fM", (double)n / 1000000.0);
    } else if (n >= 100000ULL) {
        snprintf(buf, cap, "%uk", (unsigned)(n / 1000ULL));
    } else if (n >= 1000ULL) {
        snprintf(buf, cap, "%.1fk", (double)n / 1000.0);
    } else {
        snprintf(buf, cap, "%u", (unsigned)n);
    }
}

static uint32_t usage_digest(const usage_state_t *u, uint64_t tokens_today)
{
    uint32_t h = (uint32_t)(u->valid ? 1u : 0u) ^ (u->persisted ? 2u : 0u);
    h = h * 33u + (uint32_t)(u->tok_in + u->tok_out + tokens_today);
    h = h * 33u + (uint32_t)u->cache_pct;
    h = h * 33u + (uint32_t)u->by_cc + (uint32_t)u->by_cx * 3u + (uint32_t)u->by_ag * 7u;
    h = h * 33u + (uint32_t)u->asset_count * 13u + (uint32_t)u->model_count * 17u;
    h = h * 33u + (uint32_t)u->um_pending * 19u;
    for (int i = 0; i < USAGE_BARS_COUNT; ++i) h = h * 33u + u->bars_6h[i];
    for (int i = 0; i < u->asset_count && i < USAGE_ASSETS_MAX; ++i) {
        h = h * 33u + u->assets[i].count + u->assets[i].kind * 97u;
    }
    return h;
}

static void apply_subpage_vis(tel_t *t, int sp)
{
    if (sp < 0 || sp >= TELEMETRY_SUBPAGES) sp = 0;
    for (int i = 0; i < TELEMETRY_SUBPAGES; ++i) {
        bool on = (i == sp);
        if (on) lv_obj_clear_flag(t->pages[i], LV_OBJ_FLAG_HIDDEN);
        else    lv_obj_add_flag(t->pages[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(t->tab_lbl[i],
            lv_color_hex(on ? COL_TEXT : COL_DIM), 0);
    }
    int tab_w = UI_CONTENT_W / TELEMETRY_SUBPAGES;
    int ind_w = 52;
    int ind_x = sp * tab_w + (tab_w - ind_w) / 2;
    lv_obj_set_pos(t->tab_ind, ind_x, TAB_BAR_H - 4);
}

static void render_usage_page(tel_t *t, const usage_state_t *u, uint64_t tokens_today)
{
    uint64_t total_burn = u->valid ? (u->tok_in + u->tok_out) : tokens_today;
    if (total_burn < tokens_today) total_burn = tokens_today;

    char buf[48];
    fmt_tok(buf, sizeof(buf), total_burn);
    lv_label_set_text(t->hero_tok, buf);

    if (u->valid && (u->tok_cache > 0 || u->cache_pct > 0)) {
        snprintf(buf, sizeof(buf), "%u%% 缓存", (unsigned)u->cache_pct);
        lv_label_set_text(t->cache_lbl, buf);
        lv_obj_clear_flag(t->cache_pill, LV_OBJ_FLAG_HIDDEN);
    } else if (u->persisted) {
        lv_label_set_text(t->cache_lbl, "NVS 缓存");
        lv_obj_clear_flag(t->cache_pill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(t->cache_pill, LV_OBJ_FLAG_HIDDEN);
    }

    /* Proportional CC / CX / AG bar */
    uint64_t sum_by = u->by_cc + u->by_cx + u->by_ag;
    int w_cc = 0, w_cx = 0, w_ag = 0;
    if (sum_by > 0) {
        w_cc = (int)((u->by_cc * (uint64_t)UI_CONTENT_W) / sum_by);
        w_cx = (int)((u->by_cx * (uint64_t)UI_CONTENT_W) / sum_by);
        w_ag = UI_CONTENT_W - w_cc - w_cx;
        if (u->by_cc > 0 && w_cc < 6) w_cc = 6;
        if (u->by_cx > 0 && w_cx < 6) w_cx = 6;
        if (u->by_ag > 0 && w_ag < 6) w_ag = 6;
        int over = (w_cc + w_cx + w_ag) - UI_CONTENT_W;
        if (over > 0) {
            if (w_ag >= w_cx && w_ag >= w_cc) w_ag -= over;
            else if (w_cx >= w_cc) w_cx -= over;
            else w_cc -= over;
        }
        if (w_cc < 0) w_cc = 0;
        if (w_cx < 0) w_cx = 0;
        if (w_ag < 0) w_ag = 0;
    }
    lv_obj_set_pos(t->bar_cc, 0, 0);
    lv_obj_set_size(t->bar_cc, w_cc, 14);
    lv_obj_set_pos(t->bar_cx, w_cc, 0);
    lv_obj_set_size(t->bar_cx, w_cx, 14);
    lv_obj_set_pos(t->bar_ag, w_cc + w_cx, 0);
    lv_obj_set_size(t->bar_ag, w_ag, 14);

    char t1[16], t2[16], t3[16];
    fmt_tok(t1, sizeof(t1), u->by_cc);
    fmt_tok(t2, sizeof(t2), u->by_cx);
    fmt_tok(t3, sizeof(t3), u->by_ag);
    snprintf(buf, sizeof(buf), "CC %s", t1); lv_label_set_text(t->leg_cc, buf);
    snprintf(buf, sizeof(buf), "CX %s", t2); lv_label_set_text(t->leg_cx, buf);
    snprintf(buf, sizeof(buf), "AG %s", t3); lv_label_set_text(t->leg_ag, buf);

    char out_s[16];
    fmt_tok(out_s, sizeof(out_s), u->tok_out);
    snprintf(buf, sizeof(buf), "输出 %s", out_s);
    lv_label_set_text(t->out_lbl, buf);

    /* 6-hour activity histogram bars (height 0..84px) */
    for (int i = 0; i < USAGE_BARS_COUNT; ++i) {
        int pct = u->bars_6h[i];
        int bh = (pct > 0) ? (6 + (pct * 78) / 100) : 4;
        if (bh > 84) bh = 84;
        lv_obj_set_size(t->hist_fill[i], 50, bh);
        lv_obj_set_style_bg_color(t->hist_fill[i],
            lv_color_hex(pct == 0 ? COL_TRACK
                         : (i == USAGE_BARS_COUNT - 1 ? COL_TEAL_HI : COL_TEAL)), 0);
    }

    lv_label_set_text(t->hint_lbl,
        u->persisted ? "离线缓存 · 轻触切换子页" : "今日跨端用量 · 轻触切页");
}

static void render_assets_page(tel_t *t, const usage_state_t *u)
{
    int n = u->asset_count;
    if (n > USAGE_ASSETS_MAX) n = USAGE_ASSETS_MAX;

    uint16_t max_c = 1;
    for (int i = 0; i < n; ++i) {
        if (u->assets[i].count > max_c) max_c = u->assets[i].count;
    }

    if (n == 0) {
        lv_obj_clear_flag(t->asset_empty, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(t->asset_empty, LV_OBJ_FLAG_HIDDEN);
    }

    for (int i = 0; i < USAGE_ASSETS_MAX; ++i) {
        asset_row_ui_t *r = &t->asset_rows[i];
        if (i >= n) {
            lv_obj_add_flag(r->card, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(r->card, LV_OBJ_FLAG_HIDDEN);
        const usage_asset_t *a = &u->assets[i];
        uint32_t col = COL_DIM;
        const char *tag = "TL";
        if (a->kind == USAGE_ASSET_KIND_SKILL)      { col = COL_GOLD; tag = "SK"; }
        else if (a->kind == USAGE_ASSET_KIND_MCP)   { col = COL_TEAL; tag = "MCP"; }

        lv_obj_set_style_bg_color(r->stripe, lv_color_hex(col), 0);
        lv_obj_set_style_text_color(r->tag_lbl, lv_color_hex(col), 0);
        lv_label_set_text(r->tag_lbl, tag);
        lv_label_set_text(r->name_lbl, a->name);

        char cbuf[16];
        snprintf(cbuf, sizeof(cbuf), "x%u", (unsigned)a->count);
        lv_obj_set_style_text_color(r->cnt_lbl, lv_color_hex(col), 0);
        lv_label_set_text(r->cnt_lbl, cbuf);

        int bw = (int)((uint32_t)a->count * (UI_CONTENT_W - 24u) / (uint32_t)max_c);
        if (bw < 12) bw = 12;
        lv_obj_set_size(r->bar_fill, bw, 3);
        lv_obj_set_style_bg_color(r->bar_fill, lv_color_hex(col), 0);
    }

    /* Active models strip */
    char mbuf[96] = "模型: ";
    if (u->model_count <= 0) {
        snprintf(mbuf, sizeof(mbuf), "模型: 等待同步");
    } else {
        size_t pos = strlen(mbuf);
        for (int i = 0; i < u->model_count && i < USAGE_MODELS_MAX; ++i) {
            if (i > 0 && pos + 4 < sizeof(mbuf)) {
                pos += (size_t)snprintf(mbuf + pos, sizeof(mbuf) - pos, " \xC2\xB7 ");
            }
            if (pos + 2 < sizeof(mbuf)) {
                pos += (size_t)snprintf(mbuf + pos, sizeof(mbuf) - pos, "%s", u->models[i]);
            }
        }
    }
    lv_label_set_text(t->models_lbl, mbuf);
}

static void render_sys_page(tel_t *t, const agent_state_t *st)
{
    char buf[64];

    /* Card 0: Battery & Power (AXP2101) */
    uint32_t bcol = COL_TEAL;
    if (st->batt_pct >= 0) {
        snprintf(buf, sizeof(buf), "%d%%", (int)st->batt_pct);
        if (!st->vbus_present) {
            if (st->batt_pct <= 15) bcol = COL_DANGER;
            else if (st->batt_pct <= 35) bcol = COL_GOLD;
        }
    } else {
        snprintf(buf, sizeof(buf), "--");
        bcol = COL_DIM;
    }
    lv_label_set_text(t->sys_cards[0].val_lbl, buf);
    lv_obj_set_style_text_color(t->sys_cards[0].val_lbl, lv_color_hex(bcol), 0);
    lv_label_set_text(t->sys_cards[0].sub_lbl,
        st->batt_charging ? "USB 充电中"
        : (st->vbus_present ? "USB 供电" : "电池独立运行"));

    /* Card 1: Hardware RTC & Clock Source */
    const char *tsrc = "未同步";
    const char *tsub = "等待校时";
    uint32_t tcol = COL_DIM;
    switch (st->time_source) {
        case TIME_SRC_HOST: tsrc = "主机校时"; tsub = "PCF85063 已校准"; tcol = COL_TEAL; break;
        case TIME_SRC_RTC:  tsrc = "硬件 RTC"; tsub = "断电保持运行";   tcol = COL_TEXT; break;
        case TIME_SRC_SYS:  tsrc = "内部时钟"; tsub = "软复位保持";     tcol = COL_TEXT; break;
        case TIME_SRC_NVS:  tsrc = "NVS 缓存"; tsub = "离线兜底时间";   tcol = COL_GOLD; break;
        default: break;
    }
    lv_label_set_text(t->sys_cards[1].val_lbl, tsrc);
    lv_obj_set_style_text_color(t->sys_cards[1].val_lbl, lv_color_hex(tcol), 0);
    lv_label_set_text(t->sys_cards[1].sub_lbl, tsub);

    /* Card 2: United Memory pending */
    snprintf(buf, sizeof(buf), "%u", (unsigned)st->usage.um_pending);
    lv_label_set_text(t->sys_cards[2].val_lbl, buf);
    lv_obj_set_style_text_color(t->sys_cards[2].val_lbl,
        lv_color_hex(st->usage.um_pending > 0 ? COL_GOLD : COL_TEAL), 0);
    lv_label_set_text(t->sys_cards[2].sub_lbl, "UM 待审记忆");

    /* Card 3: Active Agent Slots */
    int active = agent_state_active_count();
    snprintf(buf, sizeof(buf), "%d/%d", active, st->slot_count);
    lv_label_set_text(t->sys_cards[3].val_lbl, buf);
    lv_obj_set_style_text_color(t->sys_cards[3].val_lbl,
        lv_color_hex(active > 0 ? COL_TEAL : COL_DIM), 0);
    lv_label_set_text(t->sys_cards[3].sub_lbl,
        st->ever_received ? "活跃 / 在册会话" : "主机未连接");

    /* Bottom date + uptime + heap */
    char dbuf[24];
    status_bar_format_date(dbuf, sizeof(dbuf), st);
    uint32_t up_m = (uint32_t)(esp_timer_get_time() / 60000000ULL);
    size_t heap_kb = esp_get_free_heap_size() / 1024u;
    if (dbuf[0]) {
        snprintf(buf, sizeof(buf), "%s \xC2\xB7 运行 %um \xC2\xB7 内存 %uK",
                 dbuf, (unsigned)up_m, (unsigned)heap_kb);
    } else {
        snprintf(buf, sizeof(buf), "运行 %um \xC2\xB7 内存 %uK",
                 (unsigned)up_m, (unsigned)heap_kb);
    }
    lv_label_set_text(t->sys_foot, buf);
}

static void tick(lv_timer_t *timer)
{
    tel_t *t = (tel_t *)lv_timer_get_user_data(timer);
    if (!t) return;

    usage_state_t u_copy;
    uint64_t tok_today = 0;
    int subpage = 0;
    int n_slots = 0, n_active = 0;
    uint32_t sys_dig = 0;

    agent_state_lock();
    agent_state_t *st = agent_state_get();
    status_bar_update(&t->sb, st);
    u_copy = st->usage;
    tok_today = st->tokens_today;
    subpage = st->telemetry_subpage;
    n_slots = st->slot_count;
    n_active = agent_state_active_count();

    uint32_t up_m = (uint32_t)(esp_timer_get_time() / 60000000ULL);
    sys_dig = (uint32_t)(st->batt_pct + 2) * 131u
            + (uint32_t)(st->batt_charging ? 1 : 0) * 17u
            + (uint32_t)(st->vbus_present ? 1 : 0) * 29u
            + (uint32_t)st->time_source * 37u
            + (uint32_t)st->usage.um_pending * 43u
            + (uint32_t)n_active * 53u + (uint32_t)n_slots * 71u
            + up_m * 97u;

    bool need_sys = (subpage == 2) && (sys_dig != t->last_sys_digest || t->last_subpage != 2);
    if (need_sys) {
        render_sys_page(t, st);
        t->last_sys_digest = sys_dig;
    }
    agent_state_unlock();

    if (subpage != t->last_subpage) {
        t->last_subpage = subpage;
        apply_subpage_vis(t, subpage);
    }

    uint32_t u_dig = usage_digest(&u_copy, tok_today);
    if (u_dig != t->last_usage_digest) {
        t->last_usage_digest = u_dig;
        render_usage_page(t, &u_copy, tok_today);
        render_assets_page(t, &u_copy);
    }
}

/* ── transitions ─────────────────────────────────────────────────── */

static trans_actor_t s_tel_actors[TEL_ACTOR_N];
static trans_profile_t s_tel_profile = {
    .actors   = s_tel_actors,
    .actor_n  = TEL_ACTOR_N,
};

/* ── init ────────────────────────────────────────────────────────── */

static lv_obj_t *mk_box(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static void init_usage_page(tel_t *t, lv_obj_t *p)
{
    /* Row 1: Hero today total + cache hit pill */
    t->hero_tok = lv_label_create(p);
    lv_obj_set_style_text_font(t->hero_tok, ui_type_bold(UI_T_TITLE), 0);
    lv_obj_set_style_text_color(t->hero_tok, lv_color_hex(COL_TEXT), 0);
    lv_label_set_text(t->hero_tok, "0");
    lv_obj_set_pos(t->hero_tok, 0, 0);

    t->cache_pill = lv_obj_create(p);
    lv_obj_remove_style_all(t->cache_pill);
    lv_obj_set_size(t->cache_pill, LV_SIZE_CONTENT, 38);
    lv_obj_set_style_pad_hor(t->cache_pill, 14, 0);
    lv_obj_set_style_pad_ver(t->cache_pill, 5, 0);
    lv_obj_set_style_radius(t->cache_pill, 10, 0);
    lv_obj_set_style_bg_color(t->cache_pill, lv_color_hex(COL_TEAL_BG), 0);
    lv_obj_set_style_bg_opa(t->cache_pill, LV_OPA_COVER, 0);
    lv_obj_clear_flag(t->cache_pill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(t->cache_pill, LV_ALIGN_TOP_RIGHT, 0, 11);

    t->cache_lbl = lv_label_create(t->cache_pill);
    lv_obj_set_style_text_font(t->cache_lbl, ui_type_bold(UI_T_LABEL), 0);
    lv_obj_set_style_text_color(t->cache_lbl, lv_color_hex(COL_TEAL_HI), 0);
    lv_label_set_text(t->cache_lbl, "0% 缓存");
    lv_obj_center(t->cache_lbl);

    /* Row 2: 3-color proportional bar */
    lv_obj_t *track = mk_box(p, UI_CONTENT_W, 14);
    lv_obj_set_pos(track, 0, 68);
    lv_obj_set_style_bg_color(track, lv_color_hex(COL_TRACK), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(track, 7, 0);
    lv_obj_set_style_clip_corner(track, true, 0);

    t->bar_cc = mk_box(track, 0, 14);
    lv_obj_set_style_bg_color(t->bar_cc, lv_color_hex(COL_CC), 0);
    lv_obj_set_style_bg_opa(t->bar_cc, LV_OPA_COVER, 0);

    t->bar_cx = mk_box(track, 0, 14);
    lv_obj_set_style_bg_color(t->bar_cx, lv_color_hex(COL_CX), 0);
    lv_obj_set_style_bg_opa(t->bar_cx, LV_OPA_COVER, 0);

    t->bar_ag = mk_box(track, 0, 14);
    lv_obj_set_style_bg_color(t->bar_ag, lv_color_hex(COL_AG), 0);
    lv_obj_set_style_bg_opa(t->bar_ag, LV_OPA_COVER, 0);

    /* Row 3: Legend */
    t->leg_cc = lv_label_create(p);
    lv_obj_set_style_text_font(t->leg_cc, ui_type(UI_T_CAPTION), 0);
    lv_obj_set_style_text_color(t->leg_cc, lv_color_hex(COL_CC), 0);
    lv_label_set_text(t->leg_cc, "CC 0");
    lv_obj_set_pos(t->leg_cc, 0, 90);

    t->leg_cx = lv_label_create(p);
    lv_obj_set_style_text_font(t->leg_cx, ui_type(UI_T_CAPTION), 0);
    lv_obj_set_style_text_color(t->leg_cx, lv_color_hex(COL_CX), 0);
    lv_label_set_text(t->leg_cx, "CX 0");
    lv_obj_align(t->leg_cx, LV_ALIGN_TOP_MID, 0, 90);

    t->leg_ag = lv_label_create(p);
    lv_obj_set_style_text_font(t->leg_ag, ui_type(UI_T_CAPTION), 0);
    lv_obj_set_style_text_color(t->leg_ag, lv_color_hex(COL_AG), 0);
    lv_label_set_text(t->leg_ag, "AG 0");
    lv_obj_align(t->leg_ag, LV_ALIGN_TOP_RIGHT, 0, 90);

    /* Row 4: Histogram header */
    lv_obj_t *hl = lv_label_create(p);
    lv_obj_set_style_text_font(hl, ui_type(UI_T_CAPTION), 0);
    lv_obj_set_style_text_color(hl, lv_color_hex(COL_DIM), 0);
    lv_label_set_text(hl, "近 6 小时活跃");
    lv_obj_set_pos(hl, 0, 126);

    t->out_lbl = lv_label_create(p);
    lv_obj_set_style_text_font(t->out_lbl, ui_type(UI_T_CAPTION), 0);
    lv_obj_set_style_text_color(t->out_lbl, lv_color_hex(COL_DIM), 0);
    lv_label_set_text(t->out_lbl, "输出 0");
    lv_obj_align(t->out_lbl, LV_ALIGN_TOP_RIGHT, 0, 126);

    /* Row 5: 6 vertical bars */
    int start_x = (UI_CONTENT_W - (USAGE_BARS_COUNT * 50 + (USAGE_BARS_COUNT - 1) * 20)) / 2;
    for (int i = 0; i < USAGE_BARS_COUNT; ++i) {
        int bx = start_x + i * 70;
        lv_obj_t *slot = mk_box(p, 50, 84);
        lv_obj_set_pos(slot, bx, 156);
        lv_obj_set_style_bg_color(slot, lv_color_hex(COL_SURFACE), 0);
        lv_obj_set_style_bg_opa(slot, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(slot, 8, 0);
        lv_obj_set_style_clip_corner(slot, true, 0);

        t->hist_fill[i] = mk_box(slot, 50, 4);
        lv_obj_align(t->hist_fill[i], LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(t->hist_fill[i], lv_color_hex(COL_TRACK), 0);
        lv_obj_set_style_bg_opa(t->hist_fill[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(t->hist_fill[i], 6, 0);
    }

    t->hint_lbl = lv_label_create(p);
    lv_obj_set_style_text_font(t->hint_lbl, ui_type(UI_T_CAPTION), 0);
    lv_obj_set_style_text_color(t->hint_lbl, lv_color_hex(COL_MUTE), 0);
    lv_label_set_text(t->hint_lbl, "今日跨端用量 · 轻触切页");
    lv_obj_align(t->hint_lbl, LV_ALIGN_BOTTOM_MID, 0, -4);
}

static void init_assets_page(tel_t *t, lv_obj_t *p)
{
    t->asset_empty = lv_label_create(p);
    lv_obj_set_style_text_font(t->asset_empty, ui_type(UI_T_LABEL), 0);
    lv_obj_set_style_text_color(t->asset_empty, lv_color_hex(COL_DIM), 0);
    lv_label_set_text(t->asset_empty, "等待采集技能与工具调用");
    lv_obj_align(t->asset_empty, LV_ALIGN_CENTER, 0, -16);

    for (int i = 0; i < USAGE_ASSETS_MAX; ++i) {
        asset_row_ui_t *r = &t->asset_rows[i];
        r->card = mk_box(p, UI_CONTENT_W, 52);
        lv_obj_set_pos(r->card, 0, i * 60);
        lv_obj_set_style_bg_color(r->card, lv_color_hex(COL_SURFACE), 0);
        lv_obj_set_style_bg_opa(r->card, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(r->card, 12, 0);
        lv_obj_add_flag(r->card, LV_OBJ_FLAG_HIDDEN);

        r->stripe = mk_box(r->card, 5, 28);
        lv_obj_set_pos(r->stripe, 12, 11);
        lv_obj_set_style_radius(r->stripe, 3, 0);
        lv_obj_set_style_bg_color(r->stripe, lv_color_hex(COL_TEAL), 0);
        lv_obj_set_style_bg_opa(r->stripe, LV_OPA_COVER, 0);

        r->tag_lbl = lv_label_create(r->card);
        lv_obj_set_style_text_font(r->tag_lbl, ui_type_bold(UI_T_CAPTION), 0);
        lv_obj_set_pos(r->tag_lbl, 26, 13);
        lv_label_set_text(r->tag_lbl, "SK");

        r->name_lbl = lv_label_create(r->card);
        lv_obj_set_style_text_font(r->name_lbl, ui_type(UI_T_LABEL), 0);
        lv_obj_set_style_text_color(r->name_lbl, lv_color_hex(COL_TEXT), 0);
        lv_label_set_long_mode(r->name_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_size(r->name_lbl, UI_CONTENT_W - 76 - 84, 32);
        lv_obj_set_pos(r->name_lbl, 76, 10);
        lv_label_set_text(r->name_lbl, "");

        r->cnt_lbl = lv_label_create(r->card);
        lv_obj_set_style_text_font(r->cnt_lbl, ui_type_bold(UI_T_LABEL), 0);
        lv_obj_align(r->cnt_lbl, LV_ALIGN_TOP_RIGHT, -14, 10);
        lv_label_set_text(r->cnt_lbl, "");

        r->bar_fill = mk_box(r->card, 20, 3);
        lv_obj_set_pos(r->bar_fill, 12, 46);
        lv_obj_set_style_bg_color(r->bar_fill, lv_color_hex(COL_TEAL), 0);
        lv_obj_set_style_bg_opa(r->bar_fill, 160, 0);
        lv_obj_set_style_radius(r->bar_fill, 2, 0);
    }

    t->models_lbl = lv_label_create(p);
    lv_obj_set_style_text_font(t->models_lbl, ui_type(UI_T_CAPTION), 0);
    lv_obj_set_style_text_color(t->models_lbl, lv_color_hex(COL_DIM), 0);
    lv_label_set_long_mode(t->models_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_size(t->models_lbl, UI_CONTENT_W, 26);
    lv_obj_set_style_text_align(t->models_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(t->models_lbl, "模型: 等待同步");
    lv_obj_align(t->models_lbl, LV_ALIGN_BOTTOM_MID, 0, -4);
}

static void init_sys_page(tel_t *t, lv_obj_t *p)
{
    static const char *const k_titles[4] = {
        "电池电源", "时钟源", "跨端记忆", "会话状态"
    };
    int cw = 204, ch = 108, gap = 16;
    for (int i = 0; i < 4; ++i) {
        int col = i % 2;
        int row = i / 2;
        sys_card_ui_t *c = &t->sys_cards[i];
        c->card = mk_box(p, cw, ch);
        lv_obj_set_pos(c->card, col * (cw + gap), row * (ch + gap) + 4);
        lv_obj_set_style_bg_color(c->card, lv_color_hex(COL_SURFACE), 0);
        lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(c->card, 14, 0);

        c->title_lbl = lv_label_create(c->card);
        lv_obj_set_style_text_font(c->title_lbl, ui_type(UI_T_CAPTION), 0);
        lv_obj_set_style_text_color(c->title_lbl, lv_color_hex(COL_DIM), 0);
        lv_label_set_text(c->title_lbl, k_titles[i]);
        lv_obj_set_pos(c->title_lbl, 14, 10);

        c->val_lbl = lv_label_create(c->card);
        lv_obj_set_style_text_font(c->val_lbl, ui_type_bold(UI_T_BODY), 0);
        lv_obj_set_style_text_color(c->val_lbl, lv_color_hex(COL_TEXT), 0);
        lv_label_set_text(c->val_lbl, "--");
        lv_obj_set_pos(c->val_lbl, 14, 36);

        c->sub_lbl = lv_label_create(c->card);
        lv_obj_set_style_text_font(c->sub_lbl, ui_type(UI_T_CAPTION), 0);
        lv_obj_set_style_text_color(c->sub_lbl, lv_color_hex(COL_MUTE), 0);
        lv_label_set_text(c->sub_lbl, "");
        lv_obj_set_pos(c->sub_lbl, 14, 80);
    }

    t->sys_foot = lv_label_create(p);
    lv_obj_set_style_text_font(t->sys_foot, ui_type(UI_T_CAPTION), 0);
    lv_obj_set_style_text_color(t->sys_foot, lv_color_hex(COL_MUTE), 0);
    lv_label_set_text(t->sys_foot, "");
    lv_obj_align(t->sys_foot, LV_ALIGN_BOTTOM_MID, 0, -4);
}

static void init(scene_t *s, lv_obj_t *parent)
{
    s->container = parent;
    tel_t *t = lv_malloc(sizeof(tel_t));
    memset(t, 0, sizeof(tel_t));
    t->last_subpage = -1;
    t->last_usage_digest = 0xFFFFFFFFu;
    t->last_sys_digest = 0xFFFFFFFFu;
    s->user_data = t;

    const theme_palette_t *pal = theme_current();
    lv_obj_set_style_bg_color(parent, lv_color_hex(pal ? pal->bg : COL_BG), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);

    /* Shared top 48px clock; hide footer so telemetry gets clean full band. */
    status_bar_create(parent, &t->sb);
    lv_obj_add_flag(t->sb.active_num, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(t->sb.active_cap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(t->sb.token_num, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(t->sb.token_cap, LV_OBJ_FLAG_HIDDEN);

    /* Subpage tab bar */
    t->tab_bar = mk_box(parent, UI_CONTENT_W, TAB_BAR_H);
    lv_obj_set_pos(t->tab_bar, UI_MARGIN, TAB_BAR_Y);

    int tab_w = UI_CONTENT_W / TELEMETRY_SUBPAGES;
    for (int i = 0; i < TELEMETRY_SUBPAGES; ++i) {
        t->tab_lbl[i] = lv_label_create(t->tab_bar);
        lv_obj_set_style_text_font(t->tab_lbl[i], ui_type_bold(UI_T_LABEL), 0);
        lv_obj_set_style_text_color(t->tab_lbl[i], lv_color_hex(COL_DIM), 0);
        lv_obj_set_style_text_align(t->tab_lbl[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_size(t->tab_lbl[i], tab_w, 30);
        lv_obj_set_pos(t->tab_lbl[i], i * tab_w, 0);
        lv_label_set_text(t->tab_lbl[i], k_tab_names[i]);
    }
    t->tab_ind = mk_box(t->tab_bar, 52, 4);
    lv_obj_set_style_bg_color(t->tab_ind, lv_color_hex(COL_TEAL), 0);
    lv_obj_set_style_bg_opa(t->tab_ind, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(t->tab_ind, 2, 0);

    /* Page container */
    t->page_wrap = mk_box(parent, UI_CONTENT_W, PAGE_H);
    lv_obj_set_pos(t->page_wrap, UI_MARGIN, PAGE_Y);

    for (int i = 0; i < TELEMETRY_SUBPAGES; ++i) {
        t->pages[i] = mk_box(t->page_wrap, UI_CONTENT_W, PAGE_H);
        lv_obj_set_pos(t->pages[i], 0, 0);
        if (i > 0) lv_obj_add_flag(t->pages[i], LV_OBJ_FLAG_HIDDEN);
    }

    init_usage_page(t, t->pages[0]);
    init_assets_page(t, t->pages[1]);
    init_sys_page(t, t->pages[2]);

    t->timer = lv_timer_create(tick, 500, t);
    lv_timer_pause(t->timer);

    s_tel_actors[TEL_A_TABS] = (trans_actor_t){
        .obj = t->tab_bar, .dir = TRANS_FROM_BOTTOM, .ch = TROPA_NONE,
        .out_dist = TEL_OUT_DIST, .delay_ms = 30 };
    s_tel_actors[TEL_A_PAGE] = (trans_actor_t){
        .obj = t->page_wrap, .dir = TRANS_FROM_BOTTOM, .ch = TROPA_NONE,
        .out_dist = TEL_OUT_DIST, .delay_ms = 80 };
    scene_trans_bind("telemetry", &s_tel_profile);
}

static void on_show(scene_t *s)
{
    tel_t *t = (tel_t *)s->user_data;
    if (!t) return;
    t->last_subpage = -1;
    t->last_usage_digest = 0xFFFFFFFFu;
    t->last_sys_digest = 0xFFFFFFFFu;
    if (t->timer) {
        lv_timer_resume(t->timer);
        tick(t->timer);
    }
}

static void on_hide(scene_t *s)
{
    tel_t *t = (tel_t *)s->user_data;
    if (!t) return;
    if (t->timer) lv_timer_pause(t->timer);
}

scene_t scene_telemetry = {
    .id           = "telemetry",
    .display_name = "Telemetry",
    .accent       = LV_COLOR_MAKE(0x9B, 0x7B, 0xEA),
    .description  = "Cross-cutting token usage, cache hit %, asset profile, and hardware telemetry.",
    .tags         = "telemetry,usage,assets,system",
    .init         = init,
    .on_show      = on_show,
    .on_hide      = on_hide,
};
