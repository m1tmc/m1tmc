# SPDX-License-Identifier: MPL-2.0

import fcntl
import os
import pty
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time
from pathlib import Path


bundle = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="m1tmc-terminal-") as temporary:
    environment = {key: value for key, value in os.environ.items() if not key.startswith(("DYLD_", "M1TMC_"))}
    environment.update(HOME=temporary, XDG_CONFIG_HOME=temporary + "/config", XDG_DATA_HOME=temporary + "/data", PATH="/usr/bin:/bin", TERM="xterm-256color")
    for arguments in ([bundle / "bin/m1tmc", "--version"], [bundle / "bin/m1tmc", "--help"], [bundle / "bin/m1tmc-geometry", "directory"]):
        subprocess.run(arguments, cwd=temporary, env=environment, check=True, timeout=10)

    master, slave = pty.openpty()
    original = termios.tcgetattr(slave)
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    process = subprocess.Popen([bundle / "bin/m1tmc"], stdin=slave, stdout=slave, stderr=slave, cwd=temporary, env=environment)
    screen = bytearray()

    try:
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and b"Home" not in screen:
            if select.select([master], [], [], 0.1)[0]:
                screen.extend(os.read(master, 65536))
            if process.poll() is not None:
                raise RuntimeError(f"TUI exited before rendering: {screen!r}")

        if b"Home" not in screen:
            raise RuntimeError(f"TUI did not render Home: {screen!r}")

        os.write(master, b"\x04")
        deadline = time.monotonic() + 10
        while process.poll() is None:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise subprocess.TimeoutExpired(process.args, 10)
            if select.select([master], [], [], min(0.1, remaining))[0]:
                os.read(master, 65536)

        if process.returncode != 0:
            raise subprocess.CalledProcessError(process.returncode, process.args)

        fcntl.ioctl(slave, termios.FIONREAD, struct.pack("i", 0))
        restored = termios.tcgetattr(slave)
        if restored != original:
            raise RuntimeError(f"TUI did not restore terminal settings. Expected {original!r}, got {restored!r}")
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        os.close(master)
        os.close(slave)
