#pragma once

/* App-specific A/B performance probe console commands (?bake, ?refr,
 * ?wxbreath, ?wxcomp, ?dashprobe, ?ghost). Generic ?perf now lives in
 * esp-harness-ui (harness/perf_mon.h). */
void app_perf_probes_register(void);
