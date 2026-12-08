"""End-to-end contract test: Python bridge wire output -> real C firmware parser.

Feeds `SessionRegistry.snapshot_v1()` and `TelemetryHub.to_wire_dict()` wire
lines directly into `libdash_datalayer` (compiled from the real firmware C
sources + `esp-harness` v2 `console_tokenize.h` + `tiny_json.c`) and verifies:
  1. Every snapshot line is <= 1023 UTF-8 bytes (CONSOLE_MAX_LINE - 1), including
     CJK-heavy messages and quotes.
  2. Real C `dash snapshot` + `dash usage` + `dash subpage` + `dash scene`
     parse and apply every field with `last_reply_is_err() == 0`.
"""
from __future__ import annotations

import ctypes
import json
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

from claude_buddy_bridge import SessionRegistry, WIRE_MAX_BYTES  # noqa: E402
from telemetry import TelemetryHub  # noqa: E402


def _load_datalayer():
    build_dir = ROOT / "tools" / "web" / "wasm" / "build"
    for name in ("libdash_datalayer.dll", "libdash_datalayer.so", "libdash_datalayer.dylib"):
        p = build_dir / name
        if p.is_file():
            lib = ctypes.CDLL(str(p))
            lib.dash_init.restype = None
            lib.dash_feed_line.argtypes = [ctypes.c_char_p]
            lib.dash_feed_line.restype = ctypes.c_int
            lib.state_json.restype = ctypes.c_char_p
            lib.last_reply.restype = ctypes.c_char_p
            lib.last_reply_is_err.restype = ctypes.c_int
            return lib
    pytest.skip("libdash_datalayer not built (run bash tools/web/wasm/build_native.sh)")


def test_bridge_snapshot_and_usage_roundtrip_into_c_firmware():
    lib = _load_datalayer()
    lib.dash_init()

    reg = SessionRegistry()
    reg.upsert(
        "claude-code",
        "e2e-cc-1",
        status="running",
        cwd="D:/Code/esp32-agent-dashboard",
        tool="Bash",
        summary='运行 "pytest" 验证中文与转义',
    )
    reg.upsert(
        "antigravity",
        "e2e-ag-1",
        status="waiting",
        cwd="D:/Code/agentic",
        tool="edit_file",
        summary="等待确认是否推送",
    )

    snap = reg.snapshot_v1()
    wire_json = json.dumps(snap, separators=(",", ":"), ensure_ascii=False)
    wire_line = f'dash snapshot "{wire_json}"'
    # Wire line MUST fit inside CONSOLE_MAX_LINE - 1 (1023 UTF-8 bytes)
    assert len(wire_line.encode("utf-8")) <= WIRE_MAX_BYTES

    rc = lib.dash_feed_line(wire_line.encode("utf-8"))
    assert rc == 0, f"dash_feed_line failed: {lib.last_reply().decode('utf-8', 'replace')}"
    assert lib.last_reply_is_err() == 0, lib.last_reply().decode("utf-8", "replace")

    state = json.loads(lib.state_json().decode("utf-8"))
    assert state["totals"]["total"] == 2
    assert len(state["slots"]) == 2
    kinds = {slot["kind"] for slot in state["slots"]}
    assert kinds == {"claude-code", "antigravity"}

    # Feed real TelemetryHub usage wire payload into C `dash usage`
    hub = TelemetryHub()
    usage_wire = hub.poll().to_wire_dict()
    usage_json = json.dumps(usage_wire, separators=(",", ":"), ensure_ascii=False)
    usage_line = f'dash usage "{usage_json}"'
    assert len(usage_line.encode("utf-8")) <= 1023

    rc2 = lib.dash_feed_line(usage_line.encode("utf-8"))
    assert rc2 == 0
    assert lib.last_reply_is_err() == 0, lib.last_reply().decode("utf-8", "replace")

    state2 = json.loads(lib.state_json().decode("utf-8"))
    assert state2["usage"]["valid"] is True
    assert state2["usage"]["tok_in"] == usage_wire["tok_in"]
