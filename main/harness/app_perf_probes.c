/*
 * app_perf_probes.c — dashboard-specific A/B render probes.
 */

#include "app_perf_probes.h"

#include <inttypes.h>
#include <stdlib.h>

#include "harness/console_protocol.h"
#include "scene_trans.h"
#include "scenes/scenes.h"

static int cmd_bake(const console_args_t *args)
{
    if (args->argc >= 2) scene_trans_set_bake(args->argv[1][0] != '0');
    console_reply_ok("{\"bake\":%d}", scene_trans_get_bake() ? 1 : 0);
    return 0;
}

static int cmd_refr(const console_args_t *args)
{
    if (args->argc >= 2) scene_trans_set_idle_refr((uint32_t)atoi(args->argv[1]));
    console_reply_ok("{\"idle_refr_ms\":%" PRIu32 "}", scene_trans_get_idle_refr());
    return 0;
}

static int cmd_wxbreath(const console_args_t *args)
{
    if (args->argc >= 2) scene_weather_set_breath(args->argv[1][0] != '0');
    console_reply_ok("{\"breath\":%d}", scene_weather_get_breath() ? 1 : 0);
    return 0;
}

static int cmd_wxcomp(const console_args_t *args)
{
    if (args->argc >= 2) scene_weather_set_compose(args->argv[1][0] != '0');
    console_reply_ok("{\"compose\":%d}", scene_weather_get_compose() ? 1 : 0);
    return 0;
}

static int cmd_dashprobe(const console_args_t *args)
{
    if (args->argc >= 2) {
        scene_dashboard_set_probe((uint32_t)strtoul(args->argv[1], NULL, 0));
    }
    console_reply_ok("{\"probe\":%" PRIu32 "}", scene_dashboard_get_probe());
    return 0;
}

static int cmd_ghost(const console_args_t *args)
{
    (void)args;
    uint32_t made = 0, bad = 0;
    char last[128];
    scene_trans_ghost_stats(&made, &bad, last, sizeof(last));
    console_reply_ok("{\"baked\":%" PRIu32 ",\"mismatched\":%" PRIu32 ",\"last\":\"%s\"}",
                     made, bad, last);
    return 0;
}

static const console_cmd_t s_probes[] = {
    { "?bake",      cmd_bake,      "toggle transition sprite baking (A/B): ?bake 0|1" },
    { "?refr",      cmd_refr,      "idle-tier refresh period ms: ?refr 66" },
    { "?wxbreath",  cmd_wxbreath,  "toggle weather illustration breath (A/B): ?wxbreath 0|1" },
    { "?wxcomp",    cmd_wxcomp,    "toggle weather icon pre-compositing (A/B): ?wxcomp 0|1" },
    { "?dashprobe", cmd_dashprobe, "ambient cluster cost probe: ?dashprobe <mask>" },
    { "?ghost",     cmd_ghost,     "transition sprite geometry self-check" },
};

void app_perf_probes_register(void)
{
    for (unsigned i = 0; i < sizeof(s_probes) / sizeof(s_probes[0]); ++i) {
        console_protocol_register(&s_probes[i]);
    }
}
