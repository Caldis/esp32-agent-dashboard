"""Tests for tools.telemetry cross-cutting collectors (CC / Codex / Antigravity / UM)."""

from __future__ import annotations

import json
import sys
import tempfile
import time
from datetime import datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.telemetry import TelemetryHub, short_model_name


def _iso_now() -> str:
    return datetime.now().astimezone().isoformat()


def test_short_model_name():
    assert short_model_name("auto/claude-opus-5-5[1m]") == "opus-5-5"
    assert short_model_name("gemini-4-neon-high") == "g4-neon"
    assert short_model_name("gpt-6.2-astra") == "gpt-6.2-astra"
    assert short_model_name("openrouter/google/gemma-4-31b-it:free") == "gemma-4-31b-it"


def test_telemetry_hub_aggregates_all_three_agents_and_um():
    with tempfile.TemporaryDirectory() as td:
        home = Path(td)
        now_iso = _iso_now()

        # 1. Claude Code project transcript
        cc_dir = home / ".claude" / "projects" / "demo"
        cc_dir.mkdir(parents=True)
        (cc_dir / "cc-sess-1.jsonl").write_text("\n".join([
            json.dumps({
                "type": "assistant", "timestamp": now_iso, "cwd": "D:/Code/demo",
                "message": {
                    "id": "m1", "model": "claude-opus-5-5",
                    "usage": {"input_tokens": 1000, "cache_creation_input_tokens": 500,
                              "cache_read_input_tokens": 8500, "output_tokens": 400},
                    "content": [
                        {"type": "tool_use", "name": "Skill", "input": {"skill": "tdd"}},
                        {"type": "tool_use", "name": "mcp__fusion__read", "input": {}},
                    ],
                },
            }),
            # Duplicate message id (streamed content block) must NOT double-count tokens
            json.dumps({
                "type": "assistant", "timestamp": now_iso,
                "message": {
                    "id": "m1", "model": "claude-opus-5-5",
                    "usage": {"input_tokens": 1000, "cache_creation_input_tokens": 500,
                              "cache_read_input_tokens": 8500, "output_tokens": 400},
                    "content": [{"type": "text", "text": "done"}],
                },
            }),
        ]) + "\n", encoding="utf-8")

        # 2. Codex rollout transcript
        now_dt = datetime.now().astimezone()
        cx_dir = home / ".codex" / "sessions" / f"{now_dt.year:04d}" / f"{now_dt.month:02d}" / f"{now_dt.day:02d}"
        cx_dir.mkdir(parents=True)
        (cx_dir / "rollout-demo.jsonl").write_text("\n".join([
            json.dumps({"type": "session_meta", "timestamp": now_iso,
                        "payload": {"id": "cx-sess-1", "cwd": "D:/Code/demo"}}),
            json.dumps({"type": "turn_context", "timestamp": now_iso,
                        "payload": {"model": "gpt-6.2-astra", "cwd": "D:/Code/demo"}}),
            json.dumps({"type": "response_item", "timestamp": now_iso,
                        "payload": {"type": "function_call", "name": "exec_command", "arguments": "{}"}}),
            json.dumps({"type": "event_msg", "timestamp": now_iso,
                        "payload": {"type": "token_count", "info": {
                            "model_context_window": 258400,
                            "last_token_usage": {"input_tokens": 51680},
                            "total_token_usage": {
                                "input_tokens": 10000, "cached_input_tokens": 7000, "output_tokens": 600,
                            },
                        }}}),
        ]) + "\n", encoding="utf-8")

        # 3. Antigravity transcript (including SKILL.md read + MCP + subagent)
        ag_dir = home / ".gemini" / "antigravity" / "brain" / "agy-sess-1" / ".system_generated" / "logs"
        ag_dir.mkdir(parents=True)
        (ag_dir / "transcript.jsonl").write_text("\n".join([
            json.dumps({
                "type": "PLANNER_RESPONSE", "created_at": now_iso,
                "model": "gemini-4-neon-high",
                "input_tokens": 2000, "cache_read_tokens": 48000, "output_tokens": 1000,
                "tool_calls": [
                    {"name": "read_file", "args": {"Path": "C:/Users/x/.gemini/config/skills/united-memory/SKILL.md"}},
                    {"name": "call_mcp_tool", "args": {"ServerName": "blender", "ToolName": "get_scene_info"}},
                    {"name": "invoke_subagent", "args": {"TypeName": "research"}},
                ],
            }),
        ]) + "\n", encoding="utf-8")

        # 4. United Memory pending proposals
        um_cap = home / ".united-memory" / ".local" / "capture"
        um_cap.mkdir(parents=True)
        (um_cap / "pending.jsonl").write_text('{"title":"a"}\n{"title":"b"}\n', encoding="utf-8")

        hub = TelemetryHub(home=home)
        u = hub.poll(now_ts=time.time())
        wire = u.to_wire_dict()

        # Verify totals:
        # CC: in=1500, cache=8500, out=400 -> by['cc']=1900
        # CX: fresh=3000, cache=7000, out=600 -> by['cx']=3600
        # AG: in=2000, cache=48000, out=1000 -> by['ag']=3000
        assert wire["tok_in"] == 6500
        assert wire["tok_cache"] == 63500
        assert wire["tok_out"] == 2000
        assert wire["cache_pct"] == 91  # 63500 / 70000 = 90.7%
        assert wire["by"] == {"cc": 1900, "cx": 3600, "ag": 3000}
        assert wire["um"] == 2

        # Verify session enrichment
        cx_p = hub.session_profile("codex", "cx-sess-1")
        assert cx_p is not None and cx_p.ctx_pct == 20 and cx_p.model == "gpt-6.2-astra"
        ag_p = hub.session_profile("antigravity", "agy-sess-1")
        assert ag_p is not None and ag_p.ctx_pct == 5 and ag_p.subagents == 1

        # Verify skills & MCPs extracted into assets
        asset_pairs = {(a["t"], a["n"]) for a in wire["assets"]}
        assert ("skill", "tdd") in asset_pairs or ("skill", "united-memory") in asset_pairs
        assert any(a["t"] == "mcp" for a in wire["assets"])


def test_usage_poller_and_snapshot_enrichment():
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from claude_buddy_bridge import SessionRegistry, UsagePoller

    class _FakePusher:
        def __init__(self):
            self.pushed: list[tuple[str, dict]] = []

        def push(self, cmd: str, payload: dict) -> bool:
            self.pushed.append((cmd, payload))
            return True

    with tempfile.TemporaryDirectory() as td:
        home = Path(td)
        now_iso = _iso_now()
        ag_dir = home / ".gemini" / "antigravity" / "brain" / "agy-99" / ".system_generated" / "logs"
        ag_dir.mkdir(parents=True)
        (ag_dir / "transcript.jsonl").write_text(json.dumps({
            "type": "PLANNER_RESPONSE", "created_at": now_iso,
            "model": "gemini-4-neon-high",
            "input_tokens": 12000, "cache_read_tokens": 88000, "output_tokens": 3000,
            "tool_calls": [
                {"name": "read_file", "args": {"Path": "C:/x/skills/tdd/SKILL.md"}},
                {"name": "invoke_subagent", "args": {"TypeName": "research"}},
            ],
        }) + "\n", encoding="utf-8")

        hub = TelemetryHub(home=home)
        reg = SessionRegistry()
        reg.upsert("antigravity", "agy-99", status="running", msg="build v8")
        pusher = _FakePusher()
        poller = UsagePoller(pusher=pusher, registry=reg, hub=hub, period_s=60.0)

        wire = poller.poll_once()
        assert wire is not None
        assert pusher.pushed and pusher.pushed[-1][0] == "usage"
        assert wire["tok_in"] == 12000 and wire["tok_out"] == 3000

        snap = reg.snapshot_v1()
        assert snap["totals"]["tokens_today"] == 15000
        slot = snap["agents"][0]
        assert slot["model"] == "g4-neon"
        assert slot["ctx"] == 10
        assert slot["sub"] == 1
        assert slot["asset"] == "Subagent"
        assert any(a["t"] == "skill" and a["n"] == "tdd" for a in wire["assets"])
