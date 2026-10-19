"""Regression coverage for the AppX container pinning failure."""

import os
from pathlib import Path
import subprocess
import sys

import pytest

sys.path.insert(0, str(Path(__file__).parent))
from bridge_lifetime import desktop_owner


def test_desktop_owner_walks_past_cli_and_renderers():
    table = {1: (2, "python.exe"), 2: (3, "cmd.exe"),
             3: (4, "claude.exe"), 4: (5, "claude.exe"),
             5: (6, "claude.exe"), 6: (0, "explorer.exe")}
    app = r"C:\Program Files\WindowsApps\Claude_1.0_x64__test\app\Claude.exe"
    paths = {3: r"C:\Users\test\.local\bin\claude.exe", 4: app, 5: app}
    assert desktop_owner(table, 1, paths.get) == 5


def test_cli_only_and_cyclic_ancestry():
    table = {1: (2, "python.exe"), 2: (1, "claude.exe")}
    assert desktop_owner(table, 1, lambda _: r"C:\bin\claude.exe") == 0


def test_unreadable_claude_ancestor_fails_closed():
    with pytest.raises(OSError):
        desktop_owner({1: (0, "claude.exe")}, 1, lambda _: "")


@pytest.mark.skipif(os.name != "nt", reason="Windows launcher")
def test_autostart_passes_desktop_owner(monkeypatch, tmp_path):
    import bridge_lifetime
    import hook_dispatch
    calls = []
    monkeypatch.setattr(hook_dispatch, "_win_process_table",
                        lambda: {os.getpid(): (42, "python.exe")})
    monkeypatch.setattr(bridge_lifetime, "desktop_owner", lambda *_: 42)
    monkeypatch.setattr(hook_dispatch, "_AUTOSTART_LOG", str(tmp_path / "spawn.log"))
    monkeypatch.setattr(hook_dispatch.subprocess, "Popen",
                        lambda cmd, **kw: calls.append(cmd))
    assert hook_dispatch._spawn_bridge()
    assert calls[0][-2:] == ["--desktop-owner-pid", "42"]


@pytest.mark.skipif(os.name != "nt", reason="Windows launcher")
def test_autostart_does_not_spawn_when_ownership_cannot_be_read(monkeypatch):
    import hook_dispatch
    calls = []
    monkeypatch.setattr(hook_dispatch, "_win_process_table", lambda: {})
    monkeypatch.setattr(hook_dispatch.subprocess, "Popen",
                        lambda *args, **kw: calls.append(args))
    assert not hook_dispatch._spawn_bridge()
    assert calls == []


@pytest.mark.skipif(os.name != "nt", reason="Windows process handle lifetime")
def test_bridge_worker_exits_after_owner_but_not_before():
    owner = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
    worker = None
    try:
        code = ("from bridge_lifetime import watch_owner; import time; "
                f"watch_owner({owner.pid}); print('ready', flush=True); time.sleep(30)")
        worker = subprocess.Popen([sys.executable, "-c", code],
                                  cwd=str(Path(__file__).parent),
                                  stdout=subprocess.PIPE, text=True)
        assert worker.stdout.readline().strip() == "ready"
        assert worker.poll() is None
        owner.terminate()
        owner.wait(timeout=5)
        assert worker.wait(timeout=5) == 0
    finally:
        for process in (worker, owner):
            if process is not None and process.poll() is None:
                process.kill()
                process.wait(timeout=5)


@pytest.mark.skipif(os.name != "nt", reason="Windows process handle lifetime")
def test_missing_owner_refuses_to_start():
    from bridge_lifetime import watch_owner
    with pytest.raises(RuntimeError):
        watch_owner(0xFFFFFFFC)
