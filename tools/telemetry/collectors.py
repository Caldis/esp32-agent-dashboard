"""Native cross-cutting collectors for Claude Code, Codex, Antigravity, and United Memory."""

from __future__ import annotations

import json
import os
import re
import time
from collections import Counter
from dataclasses import dataclass, field
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any


def short_model_name(raw: str) -> str:
    """Compact human-readable model label for the 480x480 panel (<= 14 chars)."""
    if not raw:
        return ""
    s = raw.strip()
    # Strip provider prefixes like "auto/", "yylx/", "openrouter/google/"
    if "/" in s:
        s = s.rsplit("/", 1)[-1]
    s = re.sub(r"\[[^\]]*\]$", "", s)       # strip "[1m]"
    s = re.sub(r":free$", "", s)
    s = re.sub(r"-20\d{6}$", "", s)          # strip date suffixes
    s = re.sub(r"-(high|medium|low|xhigh)$", "", s)
    s = s.replace("claude-", "").replace("gemini-", "g")
    if len(s) > 14:
        s = s[:14]
    return s


def _infer_context_window(model: str, explicit_window: int = 0) -> int:
    if explicit_window and explicit_window > 0:
        return explicit_window
    m = (model or "").lower()
    if "[1m]" in m or "gemini-4" in m or "gemini-3" in m or "opus-5" in m or "sonnet-5" in m or "fable-5" in m:
        return 1_000_000
    if "gpt-6" in m or "gpt-5" in m:
        return 258_400
    return 200_000


def _parse_iso_ts(raw: str) -> float:
    if not raw:
        return 0.0
    try:
        s = raw.strip()
        if s.endswith("Z"):
            s = s[:-1] + "+00:00"
        return datetime.fromisoformat(s).timestamp()
    except ValueError:
        return 0.0


def _local_day_start_ts(now_ts: float | None = None) -> tuple[str, float]:
    now = datetime.fromtimestamp(now_ts or time.time()).astimezone()
    start = now.replace(hour=0, minute=0, second=0, microsecond=0)
    return now.strftime("%Y-%m-%d"), start.timestamp()


@dataclass
class AssetStat:
    kind: str   # "skill" | "mcp" | "tool"
    name: str
    count: int


@dataclass
class SessionProfile:
    agent_kind: str        # "claude-code" | "codex" | "antigravity"
    short_kind: str        # "cc" | "cx" | "ag"
    session_id: str
    cwd: str = ""
    model: str = ""
    ctx_tokens: int = 0
    ctx_window: int = 200_000
    ctx_pct: int = 0
    subagents: int = 0
    last_asset: str = ""   # e.g. "skill:united-memory" / "mcp:fusion" / "Bash"
    last_active_ts: float = 0.0
    today_in: int = 0
    today_cache: int = 0
    today_out: int = 0


@dataclass
class _ParsedFile:
    mtime: float
    size: int
    day: str
    profile: SessionProfile
    assets: Counter
    hour_tokens: dict[int, int]  # local hour (0..23) -> tokens


@dataclass
class UsageProfile:
    day: str
    tok_in: int = 0        # fresh input + cache create
    tok_cache: int = 0     # cache read tokens
    tok_out: int = 0       # output tokens
    cache_pct: int = 0     # 0..100
    by_agent: dict[str, int] = field(default_factory=lambda: {"cc": 0, "cx": 0, "ag": 0})
    bars_6h: list[int] = field(default_factory=lambda: [0, 0, 0, 0, 0, 0])
    top_assets: list[AssetStat] = field(default_factory=list)
    active_models: list[str] = field(default_factory=list)
    um_pending: int = 0

    def to_wire_dict(self) -> dict[str, Any]:
        return {
            "day": self.day,
            "tok_in": self.tok_in,
            "tok_cache": self.tok_cache,
            "tok_out": self.tok_out,
            "cache_pct": self.cache_pct,
            "by": self.by_agent,
            "bars": self.bars_6h,
            "assets": [
                {"t": a.kind, "n": a.name[:18], "c": a.count}
                for a in self.top_assets[:4]
            ],
            "models": [m[:14] for m in self.active_models[:3]],
            "um": self.um_pending,
        }


def _record_asset(counter: Counter, tool_name: str, tool_args: dict | None = None) -> str:
    """Classify a tool call into skill/mcp/tool and increment counter.
    Returns a compact display label like 'skill:united-memory' or 'mcp:fusion'."""
    name = (tool_name or "").strip()
    args = tool_args if isinstance(tool_args, dict) else {}
    if not name:
        return ""

    # 1. Explicit Skill tool (Claude Code)
    if name == "Skill":
        sk = str(args.get("skill") or args.get("name") or "").strip()
        if sk:
            counter[("skill", sk)] += 1
            return f"skill:{sk}"

    # 2. Reading a SKILL.md (Antigravity / Codex skill activation)
    if name in ("read_file", "Read"):
        p = str(args.get("Path") or args.get("file_path") or args.get("path") or "")
        if p.replace("\\", "/").endswith("/SKILL.md"):
            parts = p.replace("\\", "/").split("/")
            if len(parts) >= 2 and parts[-2]:
                sk = parts[-2]
                counter[("skill", sk)] += 1
                return f"skill:{sk}"

    # 3. MCP tool calls
    if name == "call_mcp_tool":
        srv = str(args.get("ServerName") or "").strip()
        if srv:
            counter[("mcp", srv)] += 1
            return f"mcp:{srv}"
    if name.startswith("mcp__"):
        parts = name.split("__")
        srv = parts[1] if len(parts) >= 2 and parts[1] else "mcp"
        counter[("mcp", srv)] += 1
        return f"mcp:{srv}"
    if name.startswith("fusion_mcp_"):
        counter[("mcp", "fusion")] += 1
        return "mcp:fusion"

    # 4. Canonical built-in tool mapping
    canon = {
        "run_command": "Bash",
        "exec_command": "Bash",
        "shell_command": "Bash",
        "read_file": "Read",
        "edit_file": "Edit",
        "write_file": "Write",
        "apply_patch": "Edit",
        "search_web": "Web",
        "WebSearch": "Web",
        "WebFetch": "Web",
        "invoke_subagent": "Subagent",
        "Agent": "Subagent",
        "Task": "Subagent",
    }.get(name, name)
    # Skip purely meta UI tools from cluttering top_assets
    if canon in ("update_focus", "update_steps", "manage_task", "send_message"):
        return ""
    counter[("tool", canon)] += 1
    return canon


def _parse_claude_file(path: Path, day: str, day_start: float) -> _ParsedFile:
    st = path.stat()
    sid = path.stem
    prof = SessionProfile(agent_kind="claude-code", short_kind="cc", session_id=sid,
                          last_active_ts=st.st_mtime)
    assets: Counter = Counter()
    hour_tok: dict[int, int] = {}
    seen_msg_ids: set[str] = set()

    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return _ParsedFile(st.st_mtime, st.st_size, day, prof, assets, hour_tok)

    for ln in lines:
        if not ln.strip():
            continue
        try:
            rec = json.loads(ln)
        except json.JSONDecodeError:
            continue
        if not isinstance(rec, dict):
            continue
        if not prof.cwd and isinstance(rec.get("cwd"), str):
            prof.cwd = rec["cwd"]
        ts = _parse_iso_ts(str(rec.get("timestamp") or "")) or st.st_mtime
        if ts > prof.last_active_ts:
            prof.last_active_ts = ts
        if rec.get("type") != "assistant":
            continue
        msg = rec.get("message")
        if not isinstance(msg, dict):
            continue
        model = str(msg.get("model") or "")
        if model:
            prof.model = model
        # Tool / Skill / MCP calls
        content = msg.get("content")
        if isinstance(content, list) and ts >= day_start:
            for b in content:
                if isinstance(b, dict) and b.get("type") == "tool_use":
                    tname = str(b.get("name") or "")
                    if tname in ("Agent", "Task"):
                        prof.subagents += 1
                    lbl = _record_asset(assets, tname, b.get("input"))
                    if lbl:
                        prof.last_asset = lbl
        # Usage (dedup by message id)
        mid = str(msg.get("id") or "")
        if mid and mid in seen_msg_ids:
            continue
        if mid:
            seen_msg_ids.add(mid)
        u = msg.get("usage")
        if isinstance(u, dict):
            inp = int(u.get("input_tokens") or 0) + int(u.get("cache_creation_input_tokens") or 0)
            c_read = int(u.get("cache_read_input_tokens") or 0)
            out = int(u.get("output_tokens") or 0)
            ctx = inp + c_read
            if ctx > 0:
                prof.ctx_tokens = ctx
            if ts >= day_start:
                prof.today_in += inp
                prof.today_cache += c_read
                prof.today_out += out
                hr = datetime.fromtimestamp(ts).astimezone().hour
                hour_tok[hr] = hour_tok.get(hr, 0) + inp + out

    prof.ctx_window = _infer_context_window(prof.model)
    if prof.ctx_tokens > 0 and prof.ctx_window > 0:
        prof.ctx_pct = min(100, int(round(prof.ctx_tokens * 100 / prof.ctx_window)))
    return _ParsedFile(st.st_mtime, st.st_size, day, prof, assets, hour_tok)


def _parse_codex_file(path: Path, day: str, day_start: float) -> _ParsedFile:
    st = path.stat()
    sid = path.stem[-16:]
    prof = SessionProfile(agent_kind="codex", short_kind="cx", session_id=sid,
                          last_active_ts=st.st_mtime)
    assets: Counter = Counter()
    hour_tok: dict[int, int] = {}
    explicit_win = 0
    prev_total_in = 0
    prev_total_cache = 0
    prev_total_out = 0

    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return _ParsedFile(st.st_mtime, st.st_size, day, prof, assets, hour_tok)

    for ln in lines:
        if not ln.strip():
            continue
        try:
            rec = json.loads(ln)
        except json.JSONDecodeError:
            continue
        if not isinstance(rec, dict):
            continue
        ts = _parse_iso_ts(str(rec.get("timestamp") or "")) or st.st_mtime
        if ts > prof.last_active_ts:
            prof.last_active_ts = ts
        rtype = rec.get("type")
        p = rec.get("payload")
        if not isinstance(p, dict):
            continue
        if rtype == "session_meta" and p.get("id"):
            prof.session_id = str(p["id"])
            if p.get("cwd"):
                prof.cwd = str(p["cwd"])
        elif rtype == "turn_context":
            if p.get("model"):
                prof.model = str(p["model"])
            if p.get("cwd"):
                prof.cwd = str(p["cwd"])
        elif rtype == "response_item" and p.get("type") in ("function_call", "custom_tool_call"):
            if ts >= day_start:
                tname = str(p.get("name") or "")
                targs: dict = {}
                raw_args = p.get("arguments")
                if isinstance(raw_args, str):
                    try:
                        parsed = json.loads(raw_args)
                        if isinstance(parsed, dict):
                            targs = parsed
                    except json.JSONDecodeError:
                        pass
                elif isinstance(raw_args, dict):
                    targs = raw_args
                lbl = _record_asset(assets, tname, targs)
                if lbl:
                    prof.last_asset = lbl
        elif rtype == "event_msg" and p.get("type") == "token_count":
            info = p.get("info")
            if not isinstance(info, dict):
                continue
            win = int(info.get("model_context_window") or 0)
            if win > 0:
                explicit_win = win
            last_u = info.get("last_token_usage")
            if isinstance(last_u, dict):
                ctx = int(last_u.get("input_tokens") or 0)
                if ctx > 0:
                    prof.ctx_tokens = ctx
            tot_u = info.get("total_token_usage")
            if isinstance(tot_u, dict):
                t_in_all = int(tot_u.get("input_tokens") or 0)
                t_cache = int(tot_u.get("cached_input_tokens") or 0)
                t_fresh = max(0, t_in_all - t_cache)
                t_out = int(tot_u.get("output_tokens") or 0)
                d_fresh = max(0, t_fresh - prev_total_fresh) if prev_total_in else t_fresh
                d_cache = max(0, t_cache - prev_total_cache) if prev_total_in else t_cache
                d_out = max(0, t_out - prev_total_out) if prev_total_in else t_out
                prev_total_in = t_in_all or 1
                prev_total_fresh = t_fresh
                prev_total_cache = t_cache
                prev_total_out = t_out
                if ts >= day_start:
                    prof.today_in += d_fresh
                    prof.today_cache += d_cache
                    prof.today_out += d_out
                    hr = datetime.fromtimestamp(ts).astimezone().hour
                    hour_tok[hr] = hour_tok.get(hr, 0) + d_fresh + d_out

    prof.ctx_window = _infer_context_window(prof.model, explicit_win)
    if prof.ctx_tokens > 0 and prof.ctx_window > 0:
        prof.ctx_pct = min(100, int(round(prof.ctx_tokens * 100 / prof.ctx_window)))
    return _ParsedFile(st.st_mtime, st.st_size, day, prof, assets, hour_tok)


def _parse_antigravity_file(path: Path, day: str, day_start: float) -> _ParsedFile:
    st = path.stat()
    # Path shape: ~/.gemini/antigravity*/brain/<conv-id>/.system_generated/logs/transcript.jsonl
    sid = path.parent.parent.parent.name
    prof = SessionProfile(agent_kind="antigravity", short_kind="ag", session_id=sid,
                          last_active_ts=st.st_mtime)
    assets: Counter = Counter()
    hour_tok: dict[int, int] = {}

    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return _ParsedFile(st.st_mtime, st.st_size, day, prof, assets, hour_tok)

    for ln in lines:
        if not ln.strip():
            continue
        try:
            rec = json.loads(ln)
        except json.JSONDecodeError:
            continue
        if not isinstance(rec, dict) or rec.get("type") != "PLANNER_RESPONSE":
            continue
        ts = _parse_iso_ts(str(rec.get("created_at") or "")) or st.st_mtime
        if ts > prof.last_active_ts:
            prof.last_active_ts = ts
        model = str(rec.get("model") or "")
        if model:
            prof.model = model
        inp = int(rec.get("input_tokens") or 0)
        c_read = int(rec.get("cache_read_tokens") or 0)
        out = int(rec.get("output_tokens") or 0)
        ctx = inp + c_read
        if ctx > 0:
            prof.ctx_tokens = ctx
        if ts >= day_start:
            prof.today_in += inp
            prof.today_cache += c_read
            prof.today_out += out
            hr = datetime.fromtimestamp(ts).astimezone().hour
            hour_tok[hr] = hour_tok.get(hr, 0) + inp + out
            for tc in rec.get("tool_calls") or []:
                if not isinstance(tc, dict):
                    continue
                tname = str(tc.get("name") or "")
                targs = tc.get("args") if isinstance(tc.get("args"), dict) else {}
                if tname == "invoke_subagent":
                    prof.subagents += 1
                lbl = _record_asset(assets, tname, targs)
                if lbl:
                    prof.last_asset = lbl

    prof.ctx_window = _infer_context_window(prof.model)
    if prof.ctx_tokens > 0 and prof.ctx_window > 0:
        prof.ctx_pct = min(100, int(round(prof.ctx_tokens * 100 / prof.ctx_window)))
    return _ParsedFile(st.st_mtime, st.st_size, day, prof, assets, hour_tok)


class TelemetryHub:
    """Aggregates cross-cutting telemetry across CC / Codex / Antigravity + United Memory."""

    def __init__(self, home: Path | None = None) -> None:
        self.home = home or Path.home()
        self._cache: dict[Path, _ParsedFile] = {}
        self._sessions: dict[tuple[str, str], SessionProfile] = {}
        self._last_usage: UsageProfile | None = None
        self._last_poll_ts: float = 0.0

    def _iter_candidate_files(self, cutoff_ts: float) -> list[tuple[str, Path]]:
        out: list[tuple[str, Path]] = []
        # 1. Claude Code
        cc_dir = self.home / ".claude" / "projects"
        if cc_dir.is_dir():
            for f in cc_dir.rglob("*.jsonl"):
                try:
                    if f.stat().st_mtime >= cutoff_ts:
                        out.append(("claude-code", f))
                except OSError:
                    continue
        # 2. Codex (today & yesterday folders for fast bounded scan)
        cx_base = self.home / ".codex" / "sessions"
        if cx_base.is_dir():
            now_dt = datetime.now().astimezone()
            for delta in (0, 1):
                d = now_dt - timedelta(days=delta)
                sub = cx_base / f"{d.year:04d}" / f"{d.month:02d}" / f"{d.day:02d}"
                if sub.is_dir():
                    for f in sub.glob("*.jsonl"):
                        try:
                            if f.stat().st_mtime >= cutoff_ts:
                                out.append(("codex", f))
                        except OSError:
                            continue
        # 3. Antigravity App + CLI
        for brain_root in (
            self.home / ".gemini" / "antigravity" / "brain",
            self.home / ".gemini" / "antigravity-cli" / "brain",
        ):
            if brain_root.is_dir():
                for f in brain_root.glob("*/.system_generated/logs/transcript.jsonl"):
                    try:
                        if f.stat().st_mtime >= cutoff_ts:
                            out.append(("antigravity", f))
                    except OSError:
                        continue
        return out

    def _count_um_pending(self) -> int:
        p = self.home / ".united-memory" / ".local" / "capture" / "pending.jsonl"
        if not p.is_file():
            return 0
        try:
            return sum(1 for ln in p.read_text(encoding="utf-8", errors="replace").splitlines()
                       if ln.strip())
        except OSError:
            return 0

    def poll(self, *, now_ts: float | None = None, min_interval_s: float = 0.0) -> UsageProfile:
        now = now_ts or time.time()
        if min_interval_s > 0 and self._last_usage is not None and (now - self._last_poll_ts) < min_interval_s:
            return self._last_usage

        day, day_start = _local_day_start_ts(now)
        cutoff = day_start - 3600  # small slack around midnight

        parsers = {
            "claude-code": _parse_claude_file,
            "codex": _parse_codex_file,
            "antigravity": _parse_antigravity_file,
        }

        active_paths: set[Path] = set()
        for kind, fpath in self._iter_candidate_files(cutoff):
            active_paths.add(fpath)
            try:
                st = fpath.stat()
            except OSError:
                continue
            cached = self._cache.get(fpath)
            if cached and cached.day == day and cached.mtime == st.st_mtime and cached.size == st.st_size:
                continue
            self._cache[fpath] = parsers[kind](fpath, day, day_start)

        # Prune stale cache entries from previous days
        for old_p in list(self._cache.keys()):
            if old_p not in active_paths:
                self._cache.pop(old_p, None)

        usage = UsageProfile(day=day)
        all_assets: Counter = Counter()
        hour_totals: dict[int, int] = {}
        model_recency: dict[str, float] = {}
        sessions: dict[tuple[str, str], SessionProfile] = {}

        for pf in self._cache.values():
            p = pf.profile
            sessions[(p.agent_kind, p.session_id)] = p
            usage.tok_in += p.today_in
            usage.tok_cache += p.today_cache
            usage.tok_out += p.today_out
            usage.by_agent[p.short_kind] = usage.by_agent.get(p.short_kind, 0) + p.today_in + p.today_out
            all_assets.update(pf.assets)
            for hr, val in pf.hour_tokens.items():
                hour_totals[hr] = hour_totals.get(hr, 0) + val
            if p.model and p.last_active_ts >= day_start:
                sm = short_model_name(p.model)
                if sm:
                    model_recency[sm] = max(model_recency.get(sm, 0.0), p.last_active_ts)

        denom = usage.tok_in + usage.tok_cache
        usage.cache_pct = int(round(usage.tok_cache * 100 / denom)) if denom > 0 else 0

        # Build 6-hour trailing activity bars normalized to 0..100
        cur_hr = datetime.fromtimestamp(now).astimezone().hour
        raw_6h = [hour_totals.get((cur_hr - 5 + i) % 24, 0) for i in range(6)]
        mx = max(raw_6h) if raw_6h else 0
        usage.bars_6h = [int(round(v * 100 / mx)) if mx > 0 else 0 for v in raw_6h]

        # Magpie-style balanced cross-cutting top assets: surface top skills & MCPs
        # alongside top tools so high-volume Read/Bash calls don't crowd them out.
        skills = sorted(
            [(k, c) for k, c in all_assets.items() if k[0] == "skill"],
            key=lambda kv: kv[1], reverse=True,
        )
        mcps = sorted(
            [(k, c) for k, c in all_assets.items() if k[0] == "mcp"],
            key=lambda kv: kv[1], reverse=True,
        )
        tools = sorted(
            [(k, c) for k, c in all_assets.items() if k[0] == "tool"],
            key=lambda kv: kv[1], reverse=True,
        )
        picked: list[tuple[tuple[str, str], int]] = []
        picked.extend(skills[:2])
        picked.extend(mcps[:2])
        picked_keys = {k for k, _ in picked}
        for item in sorted(all_assets.items(), key=lambda kv: kv[1], reverse=True):
            if len(picked) >= 6:
                break
            if item[0] not in picked_keys:
                picked.append(item)
                picked_keys.add(item[0])
        usage.top_assets = [
            AssetStat(kind=k, name=n, count=c) for (k, n), c in picked[:6]
        ]
        usage.active_models = [
            m for m, _ in sorted(model_recency.items(), key=lambda kv: kv[1], reverse=True)[:3]
        ]
        usage.um_pending = self._count_um_pending()

        self._sessions = sessions
        self._last_usage = usage
        self._last_poll_ts = now
        return usage

    @property
    def last_usage(self) -> UsageProfile | None:
        return self._last_usage

    def session_profile(self, agent_kind: str, session_id: str) -> SessionProfile | None:
        direct = self._sessions.get((agent_kind, session_id))
        if direct:
            return direct
        # Prefix match fallback (e.g. truncated session_id)
        if session_id:
            for (k, sid), prof in self._sessions.items():
                if k == agent_kind and (sid.startswith(session_id) or session_id.startswith(sid)):
                    return prof
        return None
