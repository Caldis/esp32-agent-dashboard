"""Exercise real process contention and the original device/host protocol."""

import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import threading
import time
from types import SimpleNamespace

import pytest

import claude_buddy_bridge as bridge
from bridge_instance import instance_lock
from mock_device_v1 import MockDeviceV1

TOOLS = Path(__file__).parent


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def request(port, payload):
    with socket.create_connection(("127.0.0.1", port), timeout=1) as sock:
        sock.settimeout(2)
        sock.sendall((json.dumps(payload) + "\n").encode())
        return json.loads(sock.makefile("rb").readline())


def until(predicate, timeout=10):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            if predicate():
                return
        except (OSError, ValueError):
            pass
        time.sleep(0.05)
    raise AssertionError("condition did not become true")


def stop(process):
    if process.poll() is None:
        process.kill()
    process.wait(timeout=5)


def spawn_bridge(port, logfile, *extra, startup_delay=0):
    # Deliberately widen the old race inside _build_stack. Only the lock owner
    # may reach it; with the old ping-only guard all concurrent starts did.
    code = (
        "import claude_buddy_bridge as b, time; original=b._build_stack; "
        f"b._build_stack=lambda s: (print('INITIALIZING',flush=True),time.sleep({startup_delay}),original(s))[-1]; "
        "raise SystemExit(b.main())"
    )
    with open(logfile, "wb") as log:
        return subprocess.Popen(
            [sys.executable, "-c", code, "serve", "--listen", f"127.0.0.1:{port}",
             "--no-weather", *map(str, extra)], cwd=str(TOOLS),
            stdout=log, stderr=subprocess.STDOUT,
        )


def test_lock_alias_and_release(tmp_path):
    with instance_lock("127.0.0.1:12345", tmp_path) as first:
        assert first
        with instance_lock("localhost:12345", tmp_path) as second:
            assert not second
        with instance_lock("127.0.0.1:12346", tmp_path) as other:
            assert other
    with instance_lock("127.0.0.1:12345", tmp_path) as replacement:
        assert replacement


def test_eight_concurrent_starts_and_restart_after_kill(tmp_path):
    port = free_port()
    processes = []
    try:
        for i in range(8):
            processes.append(spawn_bridge(port, tmp_path / f"bridge-{i}.log",
                                          "--dry-run", startup_delay=1))
        until(lambda: request(port, {"type": "__ping__"}).get("ok"))
        until(lambda: sum(p.poll() is None for p in processes) == 1)
        assert all(p.returncode in (None, 0) for p in processes)
        assert sum((tmp_path / f"bridge-{i}.log").read_text().count("INITIALIZING")
                   for i in range(8)) == 1
        winner = next(p for p in processes if p.poll() is None)
        winner_pid = request(port, {"type": "__ping__"}).get("pid")
        stop(winner)
        replacement = spawn_bridge(port, tmp_path / "replacement.log", "--dry-run")
        processes.append(replacement)
        until(lambda: (
            request(port, {"type": "__ping__"}).get("ok") is True
            and request(port, {"type": "__ping__"}).get("pid") != winner_pid
        ))
    finally:
        for process in processes:
            stop(process)


def test_busy_listener_never_initializes_device(monkeypatch):
    with socket.socket() as occupied:
        if os.name == "nt":
            occupied.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        occupied.bind(("127.0.0.1", 0))
        occupied.listen()
        calls = []
        monkeypatch.setattr(bridge, "_build_stack", lambda _: calls.append(1))
        settings = SimpleNamespace(listen=f"127.0.0.1:{occupied.getsockname()[1]}")
        with pytest.raises(OSError):
            bridge._serve_instance(SimpleNamespace(), settings)
        assert not calls


def test_startup_exception_closes_device_and_releases_port(monkeypatch):
    port = free_port()
    stopped = []
    pusher = SimpleNamespace(close=lambda: stopped.append("device"))

    def broken_open(**kwargs):
        raise RuntimeError("simulated initialization failure")

    pusher.open_with_retry = broken_open
    publisher = SimpleNamespace(stop=lambda: stopped.append("publisher"))
    weather = SimpleNamespace(stop=lambda: stopped.append("weather"))
    monkeypatch.setattr(bridge, "_build_stack",
                        lambda _: (None, pusher, publisher, None, None, None, weather))
    settings = SimpleNamespace(listen=f"127.0.0.1:{port}", dry_run=False, health_poll_s=1)
    with pytest.raises(RuntimeError, match="simulated initialization failure"):
        bridge._serve_instance(SimpleNamespace(), settings)
    assert set(stopped) == {"device", "publisher", "weather"}
    with socket.socket() as check:
        check.bind(("127.0.0.1", port))


@pytest.mark.skipif(os.name != "nt", reason="Desktop process owner uses Windows handles")
def test_owner_exit_releases_real_bridge_lock_and_listener(tmp_path):
    owner = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
    processes = []
    port = free_port()
    try:
        child = spawn_bridge(port, tmp_path / "owned.log", "--dry-run",
                             "--desktop-owner-pid", owner.pid)
        processes.append(child)
        until(lambda: request(port, {"type": "__ping__"}).get("ok") is True)
        child_reported_pid = request(port, {"type": "__ping__"}).get("pid")
        stop(owner)
        assert child.wait(timeout=5) == 0
        replacement = spawn_bridge(port, tmp_path / "new-owner.log", "--dry-run")
        processes.append(replacement)
        until(lambda: (
            request(port, {"type": "__ping__"}).get("ok") is True
            and request(port, {"type": "__ping__"}).get("pid") != child_reported_pid
        ))
    finally:
        stop(owner)
        for process in processes:
            stop(process)


@pytest.mark.skipif(os.name != "nt", reason="Desktop process owner uses Windows handles")
def test_owner_exit_during_device_initialization(tmp_path):
    owner = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
    log = tmp_path / "initializing.log"
    child = spawn_bridge(free_port(), log, "--dry-run", "--desktop-owner-pid", owner.pid,
                         startup_delay=20)
    try:
        until(lambda: "INITIALIZING" in log.read_text())
        stop(owner)
        assert child.wait(timeout=5) == 0
    finally:
        stop(child)
        stop(owner)


def test_manual_start_also_watches_desktop_owner(monkeypatch):
    import bridge_lifetime
    calls = []
    monkeypatch.setattr(bridge_lifetime, "current_desktop_owner", lambda: 123)
    monkeypatch.setattr(bridge_lifetime, "watch_owner", lambda pid: calls.append(pid))
    # Stop before any real device initialization; only test entry-point wiring.
    monkeypatch.setattr(bridge, "build_settings", lambda _: (_ for _ in ()).throw(ValueError("stop")))
    with pytest.raises(ValueError, match="stop"):
        bridge.cmd_serve(SimpleNamespace())
    assert calls == [123]


def test_events_time_config_and_reconnect_roundtrip(tmp_path):
    """Real bridge subprocess + TCP mock: startup, hook events, cable loss."""
    mock = MockDeviceV1(decision_delay_ms=0, auto_deny=False, verbose=False)
    lines = []
    connections = []
    stopped = threading.Event()
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen()
    listener.settimeout(0.2)
    device_port = listener.getsockname()[1]

    def serve():
        while not stopped.is_set():
            try:
                conn, _ = listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            connections.append(conn)
            try:
                with conn, conn.makefile("rb") as stream:
                    for raw in stream:
                        line = raw.decode("utf-8").strip()
                        lines.append(line)
                        mock.handle_line(line, lambda text: conn.sendall(text.encode()))
            except OSError:
                pass

    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    port = free_port()
    process = spawn_bridge(port, tmp_path / "roundtrip.log", "--port-kind", "tcp",
                           "--port", f"127.0.0.1:{device_port}", "--health-poll-s", "0.2",
                           "--throttle-ms", "10", "--keepalive-ms", "200")
    try:
        until(lambda: request(port, {"type": "__ping__"}).get("ok"))
        until(lambda: any(line.startswith("dash config ") for line in lines)
              and any(line.startswith("dash time ") for line in lines))
        base = {"agent": "claude-code", "session_id": "regression", "cwd": "C:/test/demo"}
        events = [
            {"type": "session_start"},
            {"type": "user_prompt_submit", "prompt": "check feature"},
            {"type": "pre_tool_use", "tool_name": "Read", "tool_input": {"file_path": "a.txt"}},
            {"type": "post_tool_use", "tool_name": "Read", "tokens": 7},
            {"type": "stop", "last_assistant_text": "Done", "tokens": 12},
        ]
        for event in events:
            assert request(port, {**base, **event}).get("continue") is True
        try:
            until(lambda: mock.state.agent_count == 1
                  and mock.state.last_snapshot.get("agents", [{}])[0].get("status") == "waiting")
        except AssertionError:
            pytest.fail(f"No waiting snapshot: {mock.state.last_snapshot}; recent wire: {lines[-3:]}")
        before = sum(line.startswith("dash config ") for line in lines)
        connections[-1].shutdown(socket.SHUT_RDWR)
        until(lambda: len(connections) >= 2, timeout=8)
        until(lambda: sum(line.startswith("dash config ") for line in lines) > before)
        until(lambda: mock.state.agent_count == 1)
        assert request(port, {**base, "type": "session_end"}).get("continue") is True
    finally:
        stop(process)
        stopped.set()
        for conn in connections:
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        listener.close()
        thread.join(timeout=3)
