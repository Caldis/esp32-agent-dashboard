/* wasm_api.c — JS/ctypes ↔ 数据层的契约。第 1 步先建最小入口;
 * state_json / dash_feed_line / drain_signals 在后续任务补全。 */
#include <stdio.h>
#include <string.h>
#include "agent_state.h"
#include "agent_commands.h"
#include "harness/console_protocol.h"
#include "harness/console_tokenize.h"
#include "harness/scene_framework.h"

extern const char *shim_last_reply(void);
extern int         shim_last_reply_is_err(void);
extern const console_cmd_t *shim_find_cmd(const char *name);
extern const char *shim_current_scene_id(void);
extern const char *shim_drain_signals_json(void);
extern void        shim_reset(void);

const char *last_reply(void)        { return shim_last_reply(); }
int         last_reply_is_err(void) { return shim_last_reply_is_err(); }
const char *current_scene(void)     { return shim_current_scene_id(); }
const char *drain_signals(void)     { return shim_drain_signals_json(); }

int dash_feed_line(const char *line) {
    if (!line) return -1;
    char buf[CONSOLE_MAX_LINE];
    size_t len = strlen(line);
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    memcpy(buf, line, len);
    buf[len] = '\0';

    console_args_t args;
    const char *err = console_tokenize(buf, &args);
    if (err != NULL || args.argc < 1) return -1;
    const console_cmd_t *cmd = shim_find_cmd(args.argv[0]);
    if (!cmd) return -1;
    cmd->fn(&args);
    return 0;
}

/* Host-test helper: tokenize `line` via esp-harness's single-source
 * `console_tokenize()` and join argv with 0x1f into `out[0..out_cap-1]`. */
int g7_tokenise_join(const char *line, char *out, size_t out_cap) {
    if (!line || !out || out_cap == 0) return 0;
    out[0] = '\0';
    char buf[CONSOLE_MAX_LINE];
    size_t len = strlen(line);
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    memcpy(buf, line, len);
    buf[len] = '\0';

    console_args_t args;
    const char *err = console_tokenize(buf, &args);
    if (err != NULL || args.argc <= 0) return 0;

    size_t pos = 0;
    for (int i = 0; i < args.argc; ++i) {
        if (i > 0 && pos + 1 < out_cap) out[pos++] = '\x1f';
        const char *s = args.argv[i];
        while (*s && pos + 1 < out_cap) out[pos++] = *s++;
    }
    out[pos] = '\0';
    return args.argc;
}

void dash_init(void) {
    shim_reset();
    agent_state_init();
    /* Re-zero agent_state on repeated calls within the same host process (Linux CI). */
    agent_state_lock();
    agent_state_t *st = agent_state_get();
    memset(st, 0, sizeof(*st));
    st->focused_slot = -1;
    st->screensaver_min = 10;
    st->offline_clock_min = 1;
    st->host_tz_offset_seconds = 28800;
    st->batt_pct = -1;
    agent_state_unlock();
    agent_commands_register();     /* 经 shim 捕获命令表 */
    agent_commands_load_config();  /* 设默认 device_name="DASHBOARD", default_scene="clock" */
    int _idx = scene_fw_find_by_id(agent_state_get()->default_scene);
    if (_idx >= 0) scene_fw_show(_idx);
    (void)shim_drain_signals_json(); /* 初始落地不污染后续测试的信号队列 */
}

static char s_state[4096];

static const char *status_str(agent_status_t st) {
    switch (st) {
        case AGENT_STATUS_RUNNING: return "running";
        case AGENT_STATUS_WAITING: return "waiting";
        default:                   return "idle";
    }
}
static const char *awaiting_str(awaiting_kind_t k) {
    switch (k) {
        case AWAITING_CONTINUE: return "continue";
        case AWAITING_APPROVE:  return "approve";
        case AWAITING_PICK:     return "pick";
        case AWAITING_TYPE:     return "type";
        case AWAITING_CLARIFY:  return "clarify";
        default:                return "none";
    }
}

/* json_str: 把 src 作为 JSON 字符串值(含转义)写入 dst[0..cap-1]。
 * 返回"实际写入字节数"(已写入 dst 的真实字节数,不含 NUL)。
 * 注意:与 snprintf 语义不同 — snprintf 返回"应写入字节数"(可超出 cap);
 * json_str 保证返回值 ≤ cap,且 dst[return_value] == '\0'。
 * cap < 3 时只能写空字符串 "" 或更少,始终保证 NUL 终止。 */
static size_t json_str(char *dst, size_t cap, const char *src) {
    size_t n = 0;
    /* 开头引号:需要位置留给:开头 " + 闭合 " + NUL,共 3 字节;
     * cap==2 时写 dst[0]='"' 后 n==1,闭合引号写 dst[1],NUL 写 dst[2]
     * 即已越界,故 cap<3 时走空字符串路径。 */
    if (cap < 3) { if (cap) dst[0] = '\0'; return 0; }
    dst[n++] = '"';
    /* 转义 "、\ 与所有控制字符(< 0x20)。控制字符若原样输出会产生非法 JSON
     * (浏览器 JSON.parse 报 "Bad control character"),例如多行 msg 里的换行。
     * \n\r\t 用短转义(2 字节),其余控制字符用 \u00XX(6 字节)。退出时需留
     * 闭合"(1) + NUL(1) = 2 字节。 */
    static const char HEX[] = "0123456789abcdef";
    for (const char *p = src; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        int need;
        if (c == '"' || c == '\\' || c == '\n' || c == '\r' || c == '\t') need = 2;
        else if (c < 0x20) need = 6;
        else need = 1;
        if (n + need + 2 > cap) break; /* 确保退出后还有闭合"和NUL的位置 */
        if (c == '"' || c == '\\') { dst[n++] = '\\'; dst[n++] = (char)c; }
        else if (c == '\n') { dst[n++] = '\\'; dst[n++] = 'n'; }
        else if (c == '\r') { dst[n++] = '\\'; dst[n++] = 'r'; }
        else if (c == '\t') { dst[n++] = '\\'; dst[n++] = 't'; }
        else if (c < 0x20) {
            dst[n++] = '\\'; dst[n++] = 'u'; dst[n++] = '0'; dst[n++] = '0';
            dst[n++] = HEX[(c >> 4) & 0xf]; dst[n++] = HEX[c & 0xf];
        } else {
            dst[n++] = (char)c;
        }
    }
    dst[n++] = '"';  /* 闭合引号,此时 n <= cap-1 */
    dst[n]   = '\0'; /* NUL 终止,此时 n <= cap-1,所以 dst[n] 合法 */
    return n;
}

/* SAPP: 钳位追加宏,替代 n += snprintf(...)。
 * snprintf 返回"应写入字节数"(截断时可超出剩余空间),直接累加 n 会导致
 * cap-n 下溢为巨大 size_t 并使后续 snprintf 越界写。
 * 本宏将实际追加量钳位到剩余空间,确保 n 始终 ≤ cap-1。 */
#define SAPP(...)  do {                                         \
    if (n + 1 < cap) {                                          \
        int _r = snprintf(o + n, cap - n, __VA_ARGS__);        \
        if (_r > 0) {                                           \
            size_t _w = (size_t)_r;                             \
            n += (_w < cap - n) ? _w : (cap - n - 1);          \
        }                                                       \
    }                                                           \
} while (0)

const char *state_json(void) {
    agent_state_lock();
    agent_state_t *s = agent_state_get();
    char *o = s_state; size_t cap = sizeof(s_state); size_t n = 0;

    /* SAPP 使用 snprintf 语义:返回"应写入字节数",由宏钳位后安全追加。
     * json_str 使用实际写入语义:返回值 ≤ cap-n,直接追加 n 安全。 */
    SAPP("{\"scene\":");
    n += json_str(o + n, cap - n, shim_current_scene_id()); /* json_str: 实际写入 */
    SAPP(",\"device_name\":");
    n += json_str(o + n, cap - n, s->device_name);
    SAPP(",\"owner\":");
    n += json_str(o + n, cap - n, s->owner);
    SAPP(",\"totals\":{\"total\":%d,\"running\":%d,\"waiting\":%d,"
         "\"tokens\":%llu,\"tokens_today\":%llu}",
         s->total, s->running, s->waiting,
         (unsigned long long)s->tokens_cumulative,
         (unsigned long long)s->tokens_today);
    SAPP(",\"prompt\":{\"active\":%s,\"id\":",
         s->prompt_active ? "true" : "false");
    n += json_str(o + n, cap - n, s->prompt_id);
    SAPP("}");

    SAPP(",\"slots\":[");
    int first = 1;
    for (int i = 0; i < AGENT_SLOT_MAX; ++i) {
        agent_slot_t *sl = &s->slots[i];
        if (!sl->in_use) continue;
        if (!first) SAPP(",");
        first = 0;
        SAPP("{\"kind\":");
        n += json_str(o + n, cap - n, sl->kind);
        SAPP(",\"session_id\":");
        n += json_str(o + n, cap - n, sl->session_id);
        SAPP(",\"status\":\"%s\"", status_str(sl->status));
        SAPP(",\"msg\":");
        n += json_str(o + n, cap - n, sl->msg);
        SAPP(",\"cwd\":");
        n += json_str(o + n, cap - n, sl->cwd);
        SAPP(",\"tokens\":%llu,\"tokens_today\":%llu,\"awaiting\":\"%s\"",
             (unsigned long long)sl->tokens_cumulative,
             (unsigned long long)sl->tokens_today,
             awaiting_str(sl->awaiting_kind));
        SAPP(",\"model\":");
        n += json_str(o + n, cap - n, sl->model);
        SAPP(",\"ctx\":%u,\"sub\":%u,\"asset\":",
             (unsigned)sl->ctx_pct, (unsigned)sl->subagents);
        n += json_str(o + n, cap - n, sl->asset);
        SAPP("}");
    }
    SAPP("],\"subpage\":%u,\"usage\":{\"valid\":%s,\"tok_in\":%llu,\"tok_cache\":%llu,"
         "\"tok_out\":%llu,\"cache_pct\":%u,\"by\":{\"cc\":%llu,\"cx\":%llu,\"ag\":%llu},"
         "\"assets\":%d,\"models\":%d,\"um\":%u}}",
         (unsigned)s->telemetry_subpage,
         s->usage.valid ? "true" : "false",
         (unsigned long long)s->usage.tok_in,
         (unsigned long long)s->usage.tok_cache,
         (unsigned long long)s->usage.tok_out,
         (unsigned)s->usage.cache_pct,
         (unsigned long long)s->usage.by_cc,
         (unsigned long long)s->usage.by_cx,
         (unsigned long long)s->usage.by_ag,
         s->usage.asset_count,
         s->usage.model_count,
         (unsigned)s->usage.um_pending);

    /* 确保末尾 NUL(SAPP 已维护 n <= cap-1,此处为防御性保障) */
    o[n < cap ? n : cap - 1] = '\0';

    #undef SAPP
    agent_state_unlock();
    return s_state;
}
