# AGENTS.md — esp32-agent-dashboard

Waveshare ESP32-S3-Touch-AMOLED-2.16 (480×480 CO5300 + CST9217 touch + PCF85063A RTC + AXP2101 PMU) desktop agent dashboard built on **`esp-harness` v2**.

## Architecture & Foundation Boundary

- **Foundation (`../esp-harness` v2)**: provides `esp-harness-console` (queued `ESP_LOG`, checked TX, single-source G-7 tokenizer), `esp-harness-ui` (`scene_framework`, `toast`, `progress`, `?stat`/`?dump`/`tap`/`swipe`, `apple_ease`, `spring`, `ui_motion`, `?perf`), `esp-harness-util` (`tiny_json`), and `boards/esp32_s3_touch_amoled_2_16` (PCF85063A RTC, AXP2101 PMU, `board.json`).
- **This repository (`main/`)**: owns ONLY dashboard domain state (`main/agent_state.c`, `main/persist_store.c`), 3-Tab × Subpage scenes (`main/scenes/scene_dashboard.c`, `main/scenes/scene_telemetry.c`, `main/scenes/scene_clock.c`, `main/scenes/scene_weather.c`), visual layers (`main/scene_trans.c`, `main/ui_deco.c`, `main/ui_glow.c`, `main/nav_dots.c`, `main/status_bar.c`, `main/ui_calib.c`), input routing (`main/button_router.c`, `main/buttons.c`, `main/touch_input.c`), and `dash *` console commands (`main/harness/agent_commands.c`, `main/harness/agent_snapshot_apply.c`, `main/harness/app_perf_probes.c`).
- **Host bridge & telemetry (`tools/`)**: `claude_buddy_bridge.py` + `hook_dispatch.py` + `tools/telemetry/` (`TelemetryHub` for Claude Code / Codex / Antigravity) + Web dev preview (`tools/web/`).

## UI v8 Interaction Contract

- **3 top-level tabs**: Tab 0 = `dashboard` (Agent) ⇄ `telemetry` (3 subpages: `0` 用量 / `1` 资产 / `2` 系统), Tab 1 = `clock` (default boot & offline screen, `offline_clock_min=1`), Tab 2 = `weather`.
- **Top 3 hardware buttons**: `BOOT` = Tab 0 (pressing again while on Tab 0 cycles `dashboard → telemetry(0) → telemetry(1) → telemetry(2) → dashboard`), `PWR` = Tab 1 (`clock`), `USER` = Tab 2 (`weather`).
- **Touch**: CST9217 horizontal swipe switches top-level tabs; tap inside `telemetry` advances subpages.
- **Console commands**: `dash snapshot|usage|time|config|scene|subpage|tap|btn|weather|prompt|idle|health`, `?stat`, `?hw`, `?perf`, `?dump w=480`.

## Hardware & Serial Port Rules

1. **Port resolution**: Never hardcode a machine COM port in tracked files. Put your machine's port in gitignored `hardware.local.json` (`esp_harness.core.ports.resolve_port()` resolves CLI `--port` → `hardware.local.json` → `harness.json` → auto).
2. **Exclusive serial ownership**: The background `claude_buddy_bridge.py` daemon holds the serial port and `hook_dispatch.py` auto-starts it on tool calls. Always wrap flashing, screenshots, or perf benchmarks in `pwsh tools/dev_flash.ps1` or `pwsh tools/with_port.ps1 { ... }`.
3. **No-reset serial open**: Always open the port through `esp_harness.core.serial_io.open_serial()` or `ConsoleSession` (`dtr=False, rts=False` before `open()`).
4. **LVGL 9 locking**: Every LVGL call from non-LVGL tasks (including `lv_async_call`) must hold `bsp_display_lock((uint32_t)-1)`.
5. **Screenshots & artifacts**: Write throwaway captures under `.harness/` (gitignored). Only curated reference images belong in `docs/img/`.

## Verification Commands

```powershell
# Host unit + native C data-layer + E2E bridge contract tests
bash tools/web/wasm/build_native.sh
python -m pytest tools/ -v

# Build + flash + quick ?stat/?hw probe (handles bridge stop/restart)
pwsh tools/dev_flash.ps1 -Fast

# Full v8 hardware verification + 480x480 screenshots
pwsh tools/verify_v8.ps1
```

Historical v4–v7 render optimization notes and A/B measurements are archived in `docs/perf-history.md`.
