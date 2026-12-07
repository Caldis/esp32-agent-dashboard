"""One-shot real-hardware verification & visual capture for UI v8 on COM9.

Run wrapped in with_port.ps1 (or via `pwsh tools/verify_v8.ps1`):
  1. Warms up COM9 console and queries ?stat, ?hw, ?perf
  2. Pushes calibrated host time + live TelemetryHub `dash usage` + test snapshots
  3. Tests button toggle (`dash btn boot`), touch tap (`dash tap`), swipe (`dash tap left`)
  4. Captures 1:1 480x480 screenshots of ALL v8 views into `.harness/v8_*.png`
  5. Restores clean state in `finally` and prints a concise JSON summary
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

import serial

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))

from tools.telemetry import TelemetryHub


class DeviceConsole:
    def __init__(self, port: str, baud: int = 115200):
        # ESP32-S3 USB-Serial/JTAG resets if DTR/RTS are asserted on open!
        self.ser = serial.Serial()
        self.ser.port = port
        self.ser.baudrate = baud
        self.ser.timeout = 0.15
        self.ser.dtr = False
        self.ser.rts = False
        self.ser.open()
        time.sleep(0.1)
        self.ser.reset_input_buffer()

    def close(self) -> None:
        try:
            self.ser.close()
        except Exception:
            pass

    def send(self, line: str, timeout: float = 4.0) -> str:
        self.ser.write((line + "\n").encode("utf-8"))
        self.ser.flush()
        deadline = time.monotonic() + timeout
        buf = bytearray()
        while time.monotonic() < deadline:
            chunk = self.ser.read(4096)
            if chunk:
                buf.extend(chunk)
                while b"\n" in buf:
                    raw, _, rest = buf.partition(b"\n")
                    buf = bytearray(rest)
                    txt = raw.decode("utf-8", errors="replace").strip()
                    if "OK:" in txt:
                        return txt[txt.index("OK:") + 3:].strip()
                    if "ERR:" in txt:
                        raise RuntimeError(f"device ERR for `{line[:80]}`: {txt}")
        raise TimeoutError(f"no OK/ERR within {timeout}s for `{line[:80]}`")


def _send(sess: DeviceConsole, line: str, timeout: float = 4.0) -> str:
    return sess.send(line, timeout=timeout)


def _push_json(sess: DeviceConsole, subcmd: str, obj: dict) -> str:
    # Matches DevicePusher.push(): outer double-quotes without escaping inner quotes (G-7 mode)
    raw = json.dumps(obj, separators=(",", ":"), ensure_ascii=False)
    return _send(sess, f'dash {subcmd} "{raw}"')


def _capture(port: str, out_path: Path) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        sys.executable, "-m", "esp_harness", "screenshot",
        "--port", port, "--size", "480", "--out", str(out_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    if res.returncode != 0:
        raise RuntimeError(f"screenshot failed ({out_path.name}): {res.stderr or res.stdout}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM9")
    ap.add_argument("--out-dir", type=Path, default=ROOT / ".harness")
    ap.add_argument("--skip-screenshots", action="store_true")
    args = ap.parse_args()

    out_dir: Path = args.out_dir
    out_dir.mkdir(parents=True, exist_ok=True)
    report: dict = {"port": args.port, "checks": {}, "screenshots": []}

    # Collect real host telemetry once
    hub = TelemetryHub()
    usage_wire = hub.poll().to_wire_dict()
    report["live_usage_sample"] = {
        "tok_in": usage_wire["tok_in"],
        "tok_cache": usage_wire["tok_cache"],
        "tok_out": usage_wire["tok_out"],
        "cache_pct": usage_wire["cache_pct"],
        "by": usage_wire["by"],
        "assets_n": len(usage_wire["assets"]),
        "models": usage_wire["models"],
        "um": usage_wire["um"],
    }

    def run_cmd_batch(fn):
        sess = DeviceConsole(args.port)
        try:
            try:
                sess.send("?stat", timeout=1.5)
            except Exception:
                pass
            return fn(sess)
        finally:
            sess.close()
            time.sleep(0.25)

    def snap_and_capture(name: str, setup_fn):
        run_cmd_batch(setup_fn)
        time.sleep(0.8)  # allow transition + tick to settle
        if not args.skip_screenshots:
            p = out_dir / f"v8_{name}.png"
            _capture(args.port, p)
            report["screenshots"].append(str(p))
            print(f"[verify_v8] captured {p.name}", flush=True)

    now_ep = int(time.time())
    tz_off = -time.timezone if (time.daylight == 0) else -time.altzone

    try:
        # 1. Baseline hardware & status probes + push time, v8 defaults, & real usage
        def step_init(sess):
            stat_txt = _send(sess, "?stat")
            hw_txt = _send(sess, "?hw")
            _push_json(sess, "config", {"default_scene": "clock", "offline_clock_min": 1})
            _push_json(sess, "time", {"epoch_unix": now_ep, "tz_offset_seconds": tz_off})
            u_resp = _push_json(sess, "usage", usage_wire)
            return stat_txt, hw_txt, u_resp

        stat_txt, hw_txt, u_resp = run_cmd_batch(step_init)
        report["checks"]["stat"] = stat_txt
        report["checks"]["hw"] = hw_txt
        report["checks"]["usage_reply"] = u_resp
        print(f"[verify_v8] ?hw -> {hw_txt}", flush=True)
        print(f"[verify_v8] dash usage -> {u_resp}", flush=True)

        # 2. Single-agent dashboard (Antigravity running with ctx arc + model + asset)
        single_snap = {
            "agents": [{
                "kind": "antigravity", "session_id": "agy-v8-demo",
                "status": "running", "cwd": "D:/Code/esp32-agent-dashboard",
                "msg": "验证 AMOLED UI v8", "tokens": 42000, "tokens_today": 185000,
                "last_active_unix": now_ep,
                "model": "g4-neon", "ctx": 64, "sub": 2, "asset": "skill:united-memory",
            }],
            "totals": {"total": 1, "running": 1, "waiting": 0,
                       "tokens": 42000, "tokens_today": usage_wire["tok_in"] + usage_wire["tok_out"]},
        }
        snap_and_capture("dash_single", lambda s: (
            _push_json(s, "snapshot", single_snap),
            _send(s, "dash scene dashboard"),
        ))

        # 3. Fleet dashboard (3 concurrent agents: CC awaiting, Codex running, AG running)
        fleet_snap = {
            "agents": [
                {
                    "kind": "claude-code", "session_id": "cc-1",
                    "status": "waiting", "cwd": "D:/Code/esp32-agent-dashboard",
                    "msg": "waiting", "tokens": 18000, "tokens_today": 120000,
                    "last_active_unix": now_ep,
                    "awaiting_kind": "continue", "awaiting_since": now_ep - 45,
                    "awaiting_summary": "UI v8 烧录验收完成，请确认",
                    "model": "opus-5-5", "ctx": 82, "asset": "skill:tdd",
                },
                {
                    "kind": "antigravity", "session_id": "ag-1",
                    "status": "running", "cwd": "D:/Code/agentic",
                    "msg": "编写真机巡检脚本", "tokens": 26000, "tokens_today": 410000,
                    "last_active_unix": now_ep,
                    "model": "g4-neon", "ctx": 58, "asset": "mcp:blender",
                },
                {
                    "kind": "codex", "session_id": "cx-1",
                    "status": "running", "cwd": "D:/Code/united-memory",
                    "msg": "运行测试套件", "tokens": 11000, "tokens_today": 240000,
                    "last_active_unix": now_ep,
                    "model": "gpt-6.2-astra", "ctx": 91, "asset": "Bash",
                },
            ],
            "totals": {"total": 3, "running": 2, "waiting": 1,
                       "tokens": 55000, "tokens_today": usage_wire["tok_in"] + usage_wire["tok_out"]},
        }
        snap_and_capture("dash_fleet", lambda s: (
            _push_json(s, "snapshot", fleet_snap),
            _send(s, "dash scene dashboard"),
        ))

        # 4. Tab 0 subpage cycle via BOOT key:
        #    dashboard -> telemetry(0: 用量) -> telemetry(1: 资产) -> telemetry(2: 系统) -> dashboard
        def step_tel0(sess):
            _send(sess, "dash btn boot")  # dashboard -> telemetry(0)
            time.sleep(0.9)
            return _send(sess, "?stat")

        tel_stat = run_cmd_batch(step_tel0)
        report["checks"]["boot_toggle_stat"] = tel_stat
        if not args.skip_screenshots:
            p = out_dir / "v8_tel_usage.png"
            _capture(args.port, p)
            report["screenshots"].append(str(p))
            print(f"[verify_v8] captured {p.name}", flush=True)

        snap_and_capture("tel_assets", lambda s: _send(s, "dash btn boot"))  # subpage 0 -> 1 via BOOT!
        snap_and_capture("tel_sys", lambda s: _send(s, "dash btn boot"))     # subpage 1 -> 2 via BOOT!

        # 5. Horizontal swipe cycles 3 top-level tabs: Tab 0 (Agent) -> Tab 1 (Clock) -> Tab 2 (Weather)
        snap_and_capture("clock", lambda s: _send(s, "dash tap left"))
        snap_and_capture("weather", lambda s: _send(s, "dash tap left"))

        # 6. Perf check on idle telemetry view (reset window first, then measure pure idle)
        def step_perf(sess):
            _send(sess, "dash scene telemetry")
            _send(sess, "dash subpage 0")
            time.sleep(1.0)
            _send(sess, "?perf")  # reset measurement window after transition
            time.sleep(2.5)
            return _send(sess, "?perf"), _send(sess, "?stat")

        perf_txt, end_stat = run_cmd_batch(step_perf)
        report["checks"]["perf_telemetry"] = perf_txt
        report["checks"]["end_stat"] = end_stat
        print(f"[verify_v8] ?perf (idle) -> {perf_txt}", flush=True)
        # Verify device NEVER rebooted during the entire verification run
        t0 = json.loads(stat_txt)["uptime_ms"]
        t1 = json.loads(end_stat)["uptime_ms"]
        report["checks"]["no_reboot"] = (t1 > t0)
        if t1 <= t0:
            raise RuntimeError(f"device rebooted during verify! uptime {t0} -> {t1}")

    finally:
        # Clean synthetic snapshot so device returns cleanly to dashboard
        try:
            def step_cleanup(sess):
                _push_json(sess, "snapshot", {
                    "agents": [],
                    "totals": {"total": 0, "running": 0, "waiting": 0,
                               "tokens": 0, "tokens_today": usage_wire["tok_in"] + usage_wire["tok_out"]},
                })
                _send(sess, "dash subpage 0")
                _send(sess, "dash scene clock")
            run_cmd_batch(step_cleanup)
        except Exception as e:
            report["cleanup_error"] = str(e)

    print(json.dumps(report, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
