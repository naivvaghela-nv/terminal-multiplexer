"""Drive the real client through a PTY and inspect its rendered terminal cells."""
import ctypes as C
from ctypes.util import find_library
import fcntl
import os
from pathlib import Path
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time


class Rect(C.Structure):
    _fields_ = [(name, C.c_int) for name in ("top", "bottom", "left", "right")]


vt = C.CDLL(find_library("vterm"))
ptr, num = C.c_void_p, C.c_int
for name, result, args in [
    ("vterm_new", ptr, [num, num]),
    ("vterm_free", None, [ptr]),
    ("vterm_set_utf8", None, [ptr, num]),
    ("vterm_obtain_screen", ptr, [ptr]),
    ("vterm_screen_enable_altscreen", None, [ptr, num]),
    ("vterm_screen_reset", None, [ptr, num]),
    ("vterm_input_write", C.c_size_t, [ptr, C.c_char_p, C.c_size_t]),
    ("vterm_set_size", None, [ptr, num, num]),
    ("vterm_screen_get_text", C.c_size_t, [ptr, ptr, C.c_size_t, Rect]),
]:
    fn = getattr(vt, name)
    fn.restype, fn.argtypes = result, args


class Terminal:
    def __init__(self, launch, *args):
        self.rows, self.cols = 24, 80
        self.vterm = vt.vterm_new(self.rows, self.cols)
        vt.vterm_set_utf8(self.vterm, 1)
        self.screen = vt.vterm_obtain_screen(self.vterm)
        vt.vterm_screen_enable_altscreen(self.screen, 1)
        vt.vterm_screen_reset(self.screen, 1)
        self.master, slave = os.openpty()
        self.set_size(self.rows, self.cols)
        try:
            self.proc = launch(args, slave)
        finally:
            os.close(slave)

    def set_size(self, rows, cols):
        self.rows, self.cols = rows, cols
        vt.vterm_set_size(self.vterm, rows, cols)
        fcntl.ioctl(self.master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def resize(self, rows, cols):
        self.set_size(rows, cols)
        self.proc.send_signal(signal.SIGWINCH)

    def send(self, data):
        os.write(self.master, data)

    def text(self, top, bottom, left, right):
        buf = C.create_string_buffer((bottom - top) * ((right - left) * 24 + 1))
        n = vt.vterm_screen_get_text(self.screen, buf, len(buf), Rect(top, bottom, left, right))
        return buf.raw[:n].decode("utf-8", "replace")

    def wait(self, text, region=None):
        bounds = region or (0, self.rows, 0, self.cols)
        deadline = time.monotonic() + 6
        while text not in self.text(*bounds):
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.master], [], [], left)[0]:
                raise AssertionError((text, self.text(0, self.rows, 0, self.cols)))
            chunk = os.read(self.master, 65536)
            vt.vterm_input_write(self.vterm, chunk, len(chunk))

    def close(self):
        if self.proc.poll() is None:
            self.proc.terminate()
        self.proc.wait(timeout=5)
        os.close(self.master)
        vt.vterm_free(self.vterm)


def exercise(launch):
    left = (0, 23, 0, 39)
    right = (0, 23, 40, 80)
    client = Terminal(launch, "create", "workspace")
    try:
        client.wait("[attached")
        client.send(b"export SIDE=left\nprintf 'ORIG_%s\\n' READY\n")
        client.wait("ORIG_READY")
        # Input before and after a prefix can arrive in the same read.
        client.send(b"\x02|export SIDE=right\nprintf 'NEW_%s\\n' READY\n")
        client.wait("NEW_READY", right)
        client.wait("ORIG_READY", left)
        assert client.text(0, 1, 39, 40) == "|"
        client.send(b"(sleep 0.3; printf 'BG_%s\\n' DONE) &\n\x02o")
        client.send(b"printf 'FOCUS_%s\\n' \"$SIDE\"\n")
        client.wait("FOCUS_left", left)
        client.wait("BG_DONE", right)
        # Clear and repaint the active screen with a Unicode glyph. Its neighbor stays visible.
        client.send(b"printf '\\033[2J\\033[H\\033[32mGLYPH_%s\\033[0m\\n' " + "界".encode() + b"\n")
        client.wait("GLYPH_界", left)
        assert "BG_DONE" in client.text(*right)
        client.send(b"\x02-printf 'LOW_%s\\n' READY\n")
        client.wait("LOW_READY", (12, 23, 0, 39))
        assert client.text(11, 12, 0, 39) == "-" * 19 + "v" + "-" * 19
        client.send(b"\x02d")
        assert client.proc.wait(timeout=5) == 0
    finally:
        client.close()

    client = Terminal(launch, "attach", "1")
    try:
        client.wait("LOW_READY", (12, 23, 0, 39))
        client.wait("BG_DONE", right)
        client.resize(30, 100)
        client.wait("3 open", (29, 30, 0, 100))
        client.send(b"stty size\n")
        client.wait("14 49", (15, 29, 0, 49))
        client.resize(2, 80)
        client.wait("3 open", (1, 2, 0, 80))
        client.send(b"\x02|")
        client.wait("terminal too small", (1, 2, 0, 80))
        client.send(b"\x02o")
        client.wait("pane 1", (1, 2, 0, 80))
        client.resize(30, 100)
        client.wait("pane 1", (29, 30, 0, 100))
        client.send(b"\x02p")
        client.wait("pane 3", (29, 30, 0, 100))
        client.send(b"exit\n")
        client.wait("2 open")
        client.send(b"\x02p")
        client.wait("pane 2")
        client.send(b"\x02x")
        client.wait("1 open")
        client.send(b"printf 'SURVIVOR_%s\\n' \"$SIDE\"\n")
        client.wait("SURVIVOR_left")
        # Fill a balanced layout, try an extra split, then release and reuse a slot.
        for keys in (b"|", b"-", b"|", b"-", b"|", b"-", b"|"):
            client.send(b"\x02" + keys)
        client.wait("8 open")
        client.send(b"\x02-")
        client.wait("eight-pane limit reached")
        client.send(b"\x02x\x02|")
        client.wait("8 open | Ctrl+B")
        client.send(b"\x02k")
        assert client.proc.wait(timeout=5) == 0
    finally:
        client.close()


def main():
    bin_dir = Path(os.environ.get("CRONOS_BIN_DIR", Path(__file__).resolve().parents[1] / "build"))
    with tempfile.TemporaryDirectory() as work:
        sock = Path(work) / "mux.sock"
        env = dict(os.environ, SHELL="/bin/sh", PS1="$ ", TERM="xterm-256color", MUX_SOCK=str(sock))
        daemon = subprocess.Popen([bin_dir / "muxd", "-f"], env=env)
        try:
            deadline = time.monotonic() + 5
            while not sock.is_socket():
                assert daemon.poll() is None and time.monotonic() < deadline, "daemon startup failed"
                time.sleep(.01)

            def launch(args, slave):
                return subprocess.Popen([bin_dir / "mux", *args], stdin=slave, stdout=slave,
                                        stderr=slave, env=env)
            exercise(launch)
        finally:
            daemon.terminate()
            daemon.wait(timeout=5)
    print("Visible split pane checks passed")


if __name__ == "__main__":
    main()
