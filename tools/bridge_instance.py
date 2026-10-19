"""Cross-process bridge ownership, acquired before opening any device.

The lock file stays in place; only the OS lock denotes ownership. Deleting
the file on exit would let contenders lock different files with the same name.
Kernel cleanup releases ownership on a crash, kill, or Desktop owner exit.
"""

from contextlib import contextmanager
import errno
import hashlib
import os
from pathlib import Path
import socket


@contextmanager
def instance_lock(listen, directory=None):
    host, port = listen.rsplit(":", 1)
    endpoint = f"{socket.gethostbyname(host)}:{int(port)}"
    key = hashlib.sha256(endpoint.encode("utf-8")).hexdigest()[:24]
    root = Path(directory) if directory is not None else Path.home() / ".claude-buddy" / "locks"
    root.mkdir(parents=True, exist_ok=True)
    # Unbuffered and non-inheritable. Lock byte zero even on an empty file;
    # msvcrt explicitly supports byte ranges beyond EOF, so no write race.
    with open(root / f"bridge-{key}.lock", "a+b", buffering=0) as lockfile:
        lockfile.seek(0)
        if os.name == "nt":
            import msvcrt
            lock = lambda: msvcrt.locking(lockfile.fileno(), msvcrt.LK_NBLCK, 1)
            unlock = lambda: msvcrt.locking(lockfile.fileno(), msvcrt.LK_UNLCK, 1)
        else:
            import fcntl
            lock = lambda: fcntl.flock(lockfile.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            unlock = lambda: fcntl.flock(lockfile.fileno(), fcntl.LOCK_UN)
        try:
            lock()
        except OSError as exc:
            if exc.errno not in (errno.EACCES, errno.EAGAIN):
                raise
            yield False
            return
        try:
            yield True
        finally:
            unlock()
