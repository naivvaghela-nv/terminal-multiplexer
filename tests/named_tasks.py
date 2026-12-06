"""Exercise the installed CLI against an isolated foreground daemon."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def wait_until(check):
    deadline = time.monotonic() + 5
    while not check():
        if time.monotonic() >= deadline:
            raise AssertionError("timed out waiting for task")
        time.sleep(0.01)


def exercise(call, work):
    def ok(*args, **options):
        result = call(*args, **options)
        assert result.returncode == 0, (args, result.stderr)
        return result

    def finished(name, outcome):
        def correct_status():
            rows = ok("status", name).stdout.splitlines()
            columns = rows[-1].split(b"\t")
            return columns[1] == b"finished" and columns[-1] == outcome
        wait_until(correct_status)

    project = work / "project with spaces"
    project.mkdir()
    worker = """\
import os, sys, time
from pathlib import Path
assert sys.argv[1:] == ["", "a b", "$literal"]
assert sys.stdin.read() == ""
os.write(1, b"start\\x00")
deadline = time.monotonic() + 6
while not Path("release").exists():
    if time.monotonic() >= deadline: sys.exit(99)
    time.sleep(.01)
os.write(2, b"finished\\n")
sys.exit(7)
"""
    ok("run", "build", "--", sys.executable, "-c", worker, "", "a b", "$literal", cwd=project)
    assert b"build\trunning\t" in ok("status").stdout
    assert b"still active" in call("run", "build", "--again").stderr
    assert call("run", "build", "--", "true").returncode != 0
    wait_until(lambda: ok("logs", "build").stdout == b"start\x00")
    assert ok("logs", "build", "--since-last-view").stdout == b""

    (project / "release").touch()
    finished("build", b"exit 7")
    with open("/dev/full", "wb") as full:
        assert call("logs", "build", "--since-last-view", stdout=full).returncode != 0
    assert ok("logs", "build", "--since-last-view").stdout == b"finished\n"
    assert ok("logs", "build", "--since-last-view").stdout == b""
    assert ok("logs", "build").stdout == b"start\x00finished\n"

    ok("run", "build", "--again", cwd=work)
    finished("build", b"exit 7")
    assert ok("logs", "build", "--since-last-view").stdout == b"start\x00finished\n"

    ok("run", "wrap", "--", sys.executable, "-c", "import sys; sys.stdout.buffer.write(bytes(range(256))*300)")
    finished("wrap", b"exit 0")
    result = ok("logs", "wrap", "--since-last-view")
    assert result.stdout == bytes(range(256)) * 256
    assert b"11264 older log bytes unavailable" in result.stderr
    assert ok("logs", "wrap", "--since-last-view").stdout == b""

    ok("run", "signal", "--", "/bin/sh", "-c", "kill -TERM $$")
    finished("signal", b"signal 15")
    ok("run", "missing", "--", "/cronos-test/nonexistent-command")
    finished("missing", b"exit 127")
    assert b"nonexistent-command" in ok("logs", "missing").stdout
    assert call("logs", "unknown").returncode != 0
    assert call("run", "bad name", "--", "true").returncode != 0
    assert ok("list").stdout == b"no sessions\n"


def main():
    bin_dir = Path(os.environ.get("CRONOS_BIN_DIR", Path(__file__).resolve().parents[1] / "build"))
    with tempfile.TemporaryDirectory(prefix="cronos-tasks-") as tmp:
        work = Path(tmp)
        sock = work / "mux.sock"
        env = dict(os.environ, MUX_SOCK=str(sock))
        daemon = subprocess.Popen([bin_dir / "muxd", "-f"], env=env)
        try:
            def ready():
                assert daemon.poll() is None, "foreground daemon exited"
                return sock.is_socket()
            wait_until(ready)

            def call(*args, cwd=work, stdout=subprocess.PIPE):
                return subprocess.run([bin_dir / "mux", *args], cwd=cwd, env=env, stdout=stdout,
                                      stderr=subprocess.PIPE, timeout=5)
            exercise(call, work)
        finally:
            daemon.terminate()
            daemon.wait(timeout=5)
    print("Named task lifecycle checks passed")


if __name__ == "__main__":
    main()
