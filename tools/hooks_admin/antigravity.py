from __future__ import annotations
import json
import sys
from pathlib import Path
from typing import Callable

from . import base
from .state import backup

MARK = "hook_dispatch.py"
HOOK_NAME = "esp32-dashboard"

AGY_EVENTS = ("SessionStart", "PreInvocation", "PreToolUse", "PostToolUse", "Stop")
AGY_EVENT_SNAKE = {
    "SessionStart": "session_start",
    "PreInvocation": "pre_invocation",
    "PreToolUse": "pre_tool_use",
    "PostToolUse": "post_tool_use",
    "Stop": "stop",
}
_TOOL_EVENTS = frozenset({"PreToolUse", "PostToolUse"})


def _agy_command(hook_dispatch: Path, event: str) -> str:
    """Antigravity runs hooks via cmd /c on Windows and sh -c on POSIX.
    Avoid wrapping two separate quoted tokens unless a path contains spaces,
    because cmd /c strips outer quotes when a command starts and ends with '"'."""
    exe = f'"{sys.executable}"' if " " in sys.executable else sys.executable
    hd = f'"{hook_dispatch}"' if " " in str(hook_dispatch) else str(hook_dispatch)
    return f"{exe} {hd} {AGY_EVENT_SNAKE[event]} antigravity"


def _spec_has_ours(spec: dict) -> bool:
    if not isinstance(spec, dict):
        return False
    for ev in AGY_EVENTS:
        arr = spec.get(ev)
        if not isinstance(arr, list):
            continue
        for item in arr:
            if not isinstance(item, dict):
                continue
            if MARK in str(item.get("command") or ""):
                return True
            for h in item.get("hooks") or []:
                if isinstance(h, dict) and MARK in str(h.get("command") or ""):
                    return True
    return False


class AntigravityAdapter:
    kind = "antigravity"
    display_name = "Antigravity"
    supported = True

    def __init__(self, home: Path):
        self.home = home

    def hooks_json_path(self, scope: str) -> Path:
        return self.home / ".gemini" / "config" / "hooks.json"

    def config_paths(self, scope: str) -> list[Path]:
        return [self.hooks_json_path(scope)]

    def _read(self, scope: str) -> dict:
        p = self.hooks_json_path(scope)
        if p.exists():
            try:
                data = json.loads(p.read_text(encoding="utf-8"))
                return data if isinstance(data, dict) else {}
            except (OSError, json.JSONDecodeError):
                return {}
        return {}

    def _write(self, scope: str, data: dict) -> None:
        p = self.hooks_json_path(scope)
        p.parent.mkdir(parents=True, exist_ok=True)
        backup(p)
        p.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    def detect(self, scope: str) -> tuple[bool, dict | None]:
        data = self._read(scope)
        spec = data.get(HOOK_NAME)
        if not isinstance(spec, dict) or not _spec_has_ours(spec):
            return (False, {})
        if spec.get("enabled") is False:
            return (False, {})
        found = {ev: spec[ev] for ev in AGY_EVENTS if ev in spec}
        return (bool(found), found)

    def _build_spec(self) -> dict:
        hd = base.hook_dispatch_path()
        spec: dict = {}
        for ev in AGY_EVENTS:
            cmd = _agy_command(hd, ev)
            timeout = 15 if ev in ("PreToolUse", "Stop") else 10
            handler = {"type": "command", "command": cmd, "timeout": timeout}
            if ev in _TOOL_EVENTS:
                spec[ev] = [{"matcher": "*", "hooks": [handler]}]
            else:
                spec[ev] = [handler]
        return spec

    def install(self, scope: str, command_for: Callable[[str], str]) -> dict:
        data = self._read(scope)
        spec = self._build_spec()
        data[HOOK_NAME] = spec
        self._write(scope, data)
        return spec

    def remove(self, scope: str) -> dict:
        data = self._read(scope)
        spec = data.pop(HOOK_NAME, None)
        self._write(scope, data)
        return spec if isinstance(spec, dict) else {}

    def restore(self, scope: str, entries: dict) -> None:
        data = self._read(scope)
        data[HOOK_NAME] = dict(entries)
        self._write(scope, data)
