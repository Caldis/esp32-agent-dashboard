/*
 * persist_store — see persist_store.h.
 */

#include "persist_store.h"
#include "hw_rtc.h"

#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "lvgl.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "persist";

#define NVS_PERSIST_NS      "dashpers"
#define DEFAULT_TZ_OFFSET   28800   /* UTC+8 default until host overrides */
#define MIN_VALID_EPOCH     1704067200u  /* 2024-01-01 UTC */

#define WX_BLOB_MAGIC       0x57583201u
#define TOK_BLOB_MAGIC      0x544B3201u

#define EPOCH_SAVE_STEP_S   900u    /* NVS epoch checkpoint every 15 min */
#define TOK_SAVE_MIN_MS     60000u  /* NVS tokens write at most every 60s */
#define TOK_SAVE_MIN_DELTA  5000u

typedef struct {
    uint32_t      magic;
    uint32_t      saved_epoch;
    char          loc[WEATHER_LOC_MAX];
    int16_t       cur_temp;
    int16_t       cur_code;
    weather_day_t days[WEATHER_DAYS];
} persist_wx_blob_t;

typedef struct {
    uint32_t magic;
    uint32_t ymd;
    uint64_t tokens_today;
    uint64_t tokens_cc;
    uint64_t tokens_cx;
    uint64_t tokens_ag;
} persist_tok_blob_t;

static int32_t           s_saved_tz         = DEFAULT_TZ_OFFSET;
static bool              s_has_saved_tz     = false;
static uint32_t          s_saved_epoch      = 0;
static persist_wx_blob_t s_last_wx_blob;
static bool              s_has_wx_blob      = false;
static uint32_t          s_last_tok_save_ms = 0;
static uint64_t          s_last_tok_saved   = 0;
static uint32_t          s_last_tok_ymd     = 0;

static uint32_t current_epoch_locked(const agent_state_t *st)
{
    if (!st || st->host_epoch_unix < MIN_VALID_EPOCH) return 0;
    return st->host_epoch_unix + (lv_tick_get() - st->host_clock_received_ms) / 1000u;
}

uint32_t persist_store_local_ymd(const agent_state_t *st)
{
    uint32_t ep = current_epoch_locked(st);
    if (ep < MIN_VALID_EPOCH) return 0;
    int64_t local_ep = (int64_t)ep + (int64_t)st->host_tz_offset_seconds;
    time_t tt = (time_t)local_ep;
    struct tm tmv;
    gmtime_r(&tt, &tmv);
    return (uint32_t)(tmv.tm_year + 1900) * 10000u
         + (uint32_t)(tmv.tm_mon + 1) * 100u
         + (uint32_t)tmv.tm_mday;
}

static void set_sys_time_utc(uint32_t epoch_utc)
{
    if (epoch_utc < MIN_VALID_EPOCH) return;
    struct timeval tv = { .tv_sec = (time_t)epoch_utc, .tv_usec = 0 };
    settimeofday(&tv, NULL);
}

void persist_store_load_all(void)
{
    int32_t tz = DEFAULT_TZ_OFFSET;
    uint32_t nvs_epoch = 0;
    persist_wx_blob_t wx_blob;
    bool have_wx = false;
    persist_tok_blob_t tok_blob;
    bool have_tok = false;

    nvs_handle_t h;
    if (nvs_open(NVS_PERSIST_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_i32(h, "tz_off", &tz) == ESP_OK) {
            s_saved_tz = tz;
            s_has_saved_tz = true;
        }
        if (nvs_get_u32(h, "last_ep", &nvs_epoch) == ESP_OK) {
            s_saved_epoch = nvs_epoch;
        }
        size_t sz = sizeof(wx_blob);
        if (nvs_get_blob(h, "wx_v1", &wx_blob, &sz) == ESP_OK &&
            sz == sizeof(wx_blob) && wx_blob.magic == WX_BLOB_MAGIC) {
            have_wx = true;
            s_last_wx_blob = wx_blob;
            s_has_wx_blob = true;
        }
        sz = sizeof(tok_blob);
        if (nvs_get_blob(h, "tok_v1", &tok_blob, &sz) == ESP_OK &&
            sz == sizeof(tok_blob) && tok_blob.magic == TOK_BLOB_MAGIC) {
            have_tok = true;
        }
        nvs_close(h);
    }

    /* Priority 1: Hardware PCF85063 RTC */
    uint32_t boot_epoch = 0;
    time_source_t src = TIME_SRC_NONE;
    bool rtc_os = true;
    if (hw_rtc_read_epoch(&boot_epoch, &rtc_os)) {
        src = TIME_SRC_RTC;
        set_sys_time_utc(boot_epoch);
        ESP_LOGI(TAG, "boot clock from PCF85063 RTC: %u (tz=%d)",
                 (unsigned)boot_epoch, (int)tz);
    } else {
        /* Priority 2: ESP32 internal RTC (survives soft reset) */
        struct timeval tv;
        if (gettimeofday(&tv, NULL) == 0 && (uint32_t)tv.tv_sec >= MIN_VALID_EPOCH) {
            boot_epoch = (uint32_t)tv.tv_sec;
            src = TIME_SRC_SYS;
            ESP_LOGI(TAG, "boot clock from ESP32 sys RTC: %u", (unsigned)boot_epoch);
        } else if (nvs_epoch >= MIN_VALID_EPOCH) {
            /* Priority 3: NVS last-known epoch fallback */
            boot_epoch = nvs_epoch;
            src = TIME_SRC_NVS;
            set_sys_time_utc(boot_epoch);
            ESP_LOGI(TAG, "boot clock from NVS fallback: %u (rtc_os=%d)",
                     (unsigned)boot_epoch, (int)rtc_os);
        }
    }

    agent_state_lock();
    agent_state_t *st = agent_state_get();
    st->host_tz_offset_seconds = tz;
    if (boot_epoch >= MIN_VALID_EPOCH) {
        st->host_epoch_unix = boot_epoch;
        st->host_clock_received_ms = lv_tick_get();
        st->time_source = src;
    }

    if (have_wx) {
        weather_state_t *w = &st->weather;
        memcpy(w->loc, wx_blob.loc, sizeof(w->loc));
        w->loc[sizeof(w->loc) - 1] = '\0';
        w->cur_temp = wx_blob.cur_temp;
        w->cur_code = wx_blob.cur_code;
        memcpy(w->days, wx_blob.days, sizeof(w->days));
        w->valid = true;
        w->persisted = true;
        w->saved_epoch = wx_blob.saved_epoch;
        w->received_ms = lv_tick_get();
        ESP_LOGI(TAG, "restored weather from NVS: %s %dC", w->loc, (int)w->cur_temp);
    }

    uint32_t today_ymd = persist_store_local_ymd(st);
    if (have_tok && today_ymd > 0 && tok_blob.ymd == today_ymd) {
        st->tokens_today = tok_blob.tokens_today;
        if (tok_blob.tokens_cc > 0 || tok_blob.tokens_cx > 0 || tok_blob.tokens_ag > 0) {
            st->usage.by_cc = tok_blob.tokens_cc;
            st->usage.by_cx = tok_blob.tokens_cx;
            st->usage.by_ag = tok_blob.tokens_ag;
            st->usage.tok_in = tok_blob.tokens_today;
            st->usage.valid = true;
            st->usage.persisted = true;
        }
        s_last_tok_saved = tok_blob.tokens_today;
        s_last_tok_ymd = tok_blob.ymd;
        ESP_LOGI(TAG, "restored today tokens from NVS: %u (ymd=%u)",
                 (unsigned)tok_blob.tokens_today, (unsigned)tok_blob.ymd);
    }
    agent_state_unlock();
}

void persist_store_on_host_time(uint32_t epoch_utc, int32_t tz_offset_s, bool has_tz)
{
    agent_state_lock();
    agent_state_t *st = agent_state_get();
    if (epoch_utc >= MIN_VALID_EPOCH) {
        st->host_epoch_unix = epoch_utc;
        st->host_clock_received_ms = lv_tick_get();
        st->time_source = TIME_SRC_HOST;
    }
    if (has_tz) {
        st->host_tz_offset_seconds = tz_offset_s;
    }
    int32_t eff_tz = st->host_tz_offset_seconds;
    agent_state_unlock();

    if (epoch_utc >= MIN_VALID_EPOCH) {
        set_sys_time_utc(epoch_utc);
        if (hw_rtc_write_epoch(epoch_utc)) {
            ESP_LOGI(TAG, "calibrated PCF85063 RTC -> %u", (unsigned)epoch_utc);
        }
    }

    bool write_tz = has_tz && (!s_has_saved_tz || s_saved_tz != eff_tz);
    bool write_ep = (epoch_utc >= MIN_VALID_EPOCH) &&
                    (s_saved_epoch == 0 ||
                     epoch_utc > s_saved_epoch + 300u ||
                     s_saved_epoch > epoch_utc + 300u);
    if (!write_tz && !write_ep) return;

    nvs_handle_t h;
    if (nvs_open(NVS_PERSIST_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (write_tz) {
        nvs_set_i32(h, "tz_off", eff_tz);
        s_saved_tz = eff_tz;
        s_has_saved_tz = true;
    }
    if (write_ep) {
        nvs_set_u32(h, "last_ep", epoch_utc);
        s_saved_epoch = epoch_utc;
    }
    nvs_commit(h);
    nvs_close(h);
}

void persist_store_save_weather(const weather_state_t *w)
{
    if (!w || !w->valid) return;

    agent_state_lock();
    uint32_t now_ep = current_epoch_locked(agent_state_get());
    agent_state_unlock();

    persist_wx_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    blob.magic = WX_BLOB_MAGIC;
    blob.saved_epoch = now_ep;
    memcpy(blob.loc, w->loc, sizeof(blob.loc));
    blob.cur_temp = w->cur_temp;
    blob.cur_code = w->cur_code;
    memcpy(blob.days, w->days, sizeof(blob.days));

    if (s_has_wx_blob &&
        memcmp(blob.loc, s_last_wx_blob.loc, sizeof(blob.loc)) == 0 &&
        blob.cur_temp == s_last_wx_blob.cur_temp &&
        blob.cur_code == s_last_wx_blob.cur_code &&
        memcmp(blob.days, s_last_wx_blob.days, sizeof(blob.days)) == 0) {
        return;  /* identical weather — skip flash write */
    }

    nvs_handle_t h;
    if (nvs_open(NVS_PERSIST_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_blob(h, "wx_v1", &blob, sizeof(blob)) == ESP_OK) {
        nvs_commit(h);
        s_last_wx_blob = blob;
        s_has_wx_blob = true;
    }
    nvs_close(h);
}

void persist_store_save_usage(const usage_state_t *u)
{
    if (!u || !u->valid) return;
    uint32_t now_ms = lv_tick_get();

    agent_state_lock();
    uint32_t ymd = persist_store_local_ymd(agent_state_get());
    agent_state_unlock();

    uint64_t tok = u->tok_in + u->tok_out;
    if (ymd == 0 || tok == 0) return;

    bool need = (ymd != s_last_tok_ymd) ||
                (s_last_tok_saved == 0) ||
                (tok >= s_last_tok_saved + TOK_SAVE_MIN_DELTA &&
                 (now_ms - s_last_tok_save_ms) >= TOK_SAVE_MIN_MS);
    if (!need) return;

    nvs_handle_t h;
    if (nvs_open(NVS_PERSIST_NS, NVS_READWRITE, &h) != ESP_OK) return;
    persist_tok_blob_t tb;
    memset(&tb, 0, sizeof(tb));
    tb.magic = TOK_BLOB_MAGIC;
    tb.ymd = ymd;
    tb.tokens_today = tok;
    tb.tokens_cc = u->by_cc;
    tb.tokens_cx = u->by_cx;
    tb.tokens_ag = u->by_ag;
    if (nvs_set_blob(h, "tok_v1", &tb, sizeof(tb)) == ESP_OK) {
        nvs_commit(h);
        s_last_tok_saved = tok;
        s_last_tok_ymd = ymd;
        s_last_tok_save_ms = now_ms;
    }
    nvs_close(h);
}

void persist_store_tick(void)
{
    uint32_t now_ms = lv_tick_get();

    agent_state_lock();
    const agent_state_t *st = agent_state_get();
    uint32_t ep = current_epoch_locked(st);
    uint32_t ymd = persist_store_local_ymd(st);
    uint64_t tok = st->tokens_today;
    uint64_t by_cc = st->usage.by_cc;
    uint64_t by_cx = st->usage.by_cx;
    uint64_t by_ag = st->usage.by_ag;
    agent_state_unlock();

    bool need_ep = (ep >= MIN_VALID_EPOCH) &&
                   (s_saved_epoch == 0 || ep >= s_saved_epoch + EPOCH_SAVE_STEP_S);
    bool need_tok = (ymd > 0 && tok > 0) &&
                    (ymd != s_last_tok_ymd ||
                     (tok >= s_last_tok_saved + TOK_SAVE_MIN_DELTA &&
                      (now_ms - s_last_tok_save_ms) >= TOK_SAVE_MIN_MS));

    if (!need_ep && !need_tok) return;

    nvs_handle_t h;
    if (nvs_open(NVS_PERSIST_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (need_ep) {
        nvs_set_u32(h, "last_ep", ep);
        s_saved_epoch = ep;
    }
    if (need_tok) {
        persist_tok_blob_t tb;
        memset(&tb, 0, sizeof(tb));
        tb.magic = TOK_BLOB_MAGIC;
        tb.ymd = ymd;
        tb.tokens_today = tok;
        tb.tokens_cc = by_cc;
        tb.tokens_cx = by_cx;
        tb.tokens_ag = by_ag;
        if (nvs_set_blob(h, "tok_v1", &tb, sizeof(tb)) == ESP_OK) {
            s_last_tok_saved = tok;
            s_last_tok_ymd = ymd;
            s_last_tok_save_ms = now_ms;
        }
    }
    nvs_commit(h);
    nvs_close(h);
}
