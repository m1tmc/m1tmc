# SPDX-License-Identifier: MPL-2.0

import pathlib
import subprocess
import sys
import tempfile
import time


def check_phase(executable, root, phase):
    endpoint = root / phase / "agent.sock"
    ready = root / "ready"
    command = [executable, "--endpoint-phase", str(endpoint)]
    owner = subprocess.Popen(command + [phase, str(ready)], stdin=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 5
        while not ready.exists() or not ready.read_text().strip():
            if owner.poll() is not None or time.monotonic() >= deadline:
                raise RuntimeError(f"Owner failed to reach {phase}")
            time.sleep(0.01)

        stage = endpoint.parent / ready.read_text().strip()
        contender = subprocess.run(command + ["check", str(ready)], capture_output=True, timeout=5)
        if contender.returncode == 0 or b"ownership lock is in use" not in contender.stderr:
            raise RuntimeError(f"Concurrent receiver at {phase}: {contender.stderr!r}")
    finally:
        owner.kill()
        owner.wait(timeout=5)
        owner.stdin.close()

    for _ in range(2):
        subprocess.run(command + ["check", str(ready)], check=True, timeout=5)
        if endpoint.exists():
            raise RuntimeError(f"Endpoint remained after recovering from {phase}")

    if stage.exists() != (phase == "bind"):
        raise RuntimeError(f"Unexpected staging entry after recovering from {phase}")
    ready.unlink()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="m1e-") as directory:
        for phase in ("prepare", "bind", "claim", "listen", "publish"):
            check_phase(sys.argv[1], pathlib.Path(directory), phase)
