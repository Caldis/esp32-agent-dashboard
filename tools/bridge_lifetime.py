"""Keep a Desktop-launched bridge from outliving its Windows AppX owner."""

import os
import threading


def process_table():
    """pid -> (parent pid, executable name), with 64-bit-safe Win32 handles."""
    import ctypes
    from ctypes import wintypes

    class ProcessEntry(ctypes.Structure):
        _fields_ = [
            ("size", wintypes.DWORD), ("usage", wintypes.DWORD),
            ("pid", wintypes.DWORD), ("heap", ctypes.c_size_t),
            ("module", wintypes.DWORD), ("threads", wintypes.DWORD),
            ("parent", wintypes.DWORD), ("priority", ctypes.c_long),
            ("flags", wintypes.DWORD), ("exe", ctypes.c_wchar * 260),
        ]

    api = _kernel32()
    api.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    api.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    api.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ProcessEntry)]
    api.Process32FirstW.restype = wintypes.BOOL
    api.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(ProcessEntry)]
    api.Process32NextW.restype = wintypes.BOOL
    snapshot = api.CreateToolhelp32Snapshot(2, 0)
    if snapshot in (0, None, ctypes.c_void_p(-1).value):
        return {}
    table = {}
    try:
        entry = ProcessEntry()
        entry.size = ctypes.sizeof(entry)
        found = api.Process32FirstW(snapshot, ctypes.byref(entry))
        while found:
            table[int(entry.pid)] = (int(entry.parent), entry.exe.lower())
            found = api.Process32NextW(snapshot, ctypes.byref(entry))
    finally:
        api.CloseHandle(snapshot)
    return table


def current_desktop_owner():
    if os.name != "nt":
        return 0
    table = process_table()
    if os.getpid() not in table:
        raise RuntimeError("Cannot inspect bridge ancestry; refusing an unowned daemon")
    return desktop_owner(table, os.getpid())


def _kernel32():
    import ctypes
    from ctypes import wintypes

    api = ctypes.WinDLL("kernel32", use_last_error=True)
    api.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    api.OpenProcess.restype = wintypes.HANDLE
    api.CloseHandle.argtypes = [wintypes.HANDLE]
    api.CloseHandle.restype = wintypes.BOOL
    api.QueryFullProcessImageNameW.argtypes = [
        wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
        ctypes.POINTER(wintypes.DWORD),
    ]
    api.QueryFullProcessImageNameW.restype = wintypes.BOOL
    api.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    api.WaitForSingleObject.restype = wintypes.DWORD
    return api


def _image_path(pid):
    import ctypes
    from ctypes import wintypes

    api = _kernel32()
    handle = api.OpenProcess(0x1000, False, pid)
    if not handle:
        return ""
    try:
        size = wintypes.DWORD(32768)
        text = ctypes.create_unicode_buffer(size.value)
        if api.QueryFullProcessImageNameW(handle, 0, text, ctypes.byref(size)):
            return text.value
        return ""
    finally:
        api.CloseHandle(handle)


def desktop_owner(table, start_pid, image_path=None):
    """Find the outermost Claude Desktop ancestor; CLI-only hosts return 0."""
    image_path = image_path or _image_path
    seen = set()
    owner = 0
    pid = start_pid
    while pid in table and pid not in seen:
        seen.add(pid)
        parent, exe = table[pid]
        if exe.lower() == "claude.exe":
            path = image_path(pid)
            if not path:
                raise OSError("Cannot identify Claude ancestor; refusing an unowned bridge")
            path = path.replace("/", "\\").lower()
            if "\\windowsapps\\claude_" in path and path.endswith("\\app\\claude.exe"):
                owner = pid
        pid = parent
    return owner


def watch_owner(pid):
    """Hold an owner handle (safe from PID reuse) and exit when it is signaled.

    This daemon has no interactive work to save. ExitProcess-style teardown
    releases its sockets and serial handles even if a worker is blocked.
    Start this before initializing transports or background workers.
    """
    if not pid:
        return
    if os.name != "nt":
        raise RuntimeError("--desktop-owner-pid requires Windows")
    api = _kernel32()
    handle = api.OpenProcess(0x00100000, False, pid)  # SYNCHRONIZE only
    if not handle:
        raise RuntimeError("Desktop owner is gone or inaccessible; bridge will not start")
    if api.WaitForSingleObject(handle, 0) != 258:  # WAIT_TIMEOUT = still running
        api.CloseHandle(handle)
        raise RuntimeError("Desktop owner has already exited; bridge will not start")

    def wait():
        result = api.WaitForSingleObject(handle, 0xFFFFFFFF)
        api.CloseHandle(handle)
        os._exit(0 if result == 0 else 1)

    threading.Thread(target=wait, daemon=True, name="desktop-owner-watch").start()
