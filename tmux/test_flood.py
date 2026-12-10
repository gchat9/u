#!/usr/bin/env python3
# A window that floods (yes) must not take the keyboard away from tmux:
#   python3 test_flood.py [path/to/tmux]
import fcntl, os, pty, re, select, struct, sys, termios, time

TMUX = sys.argv[1] if len(sys.argv) > 1 else "./tmux"
ANSI = re.compile(rb"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b[()][A-Z0-9]|\x1b[=>78]|\x1b\][^\x07]*\x07")
fails = 0


class Term:
    def __init__(self):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.execve(TMUX, [TMUX], dict(TERM="xterm-256color", SHELL="/bin/bash",
                                         PS1="$ ", HOME="/tmp", PATH=os.environ["PATH"]))
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
        self.tail = b""
        self.pump(1.0)

    def pump(self, secs, until=None):
        """Read tmux's output; with until, stop once that text is on screen."""
        end = time.time() + secs
        while time.time() < end:
            if select.select([self.fd], [], [], 0.01)[0]:
                try:
                    self.tail = (self.tail + os.read(self.fd, 65536))[-200000:]
                except OSError:
                    return False
                if until and until in ANSI.sub(b"", self.tail).decode("latin-1"):
                    return True
        return until is None

    def send(self, data):
        os.write(self.fd, data if isinstance(data, bytes) else data.encode())

    def send_all(self, data, secs):
        """Write as much as tmux takes in secs, reading its output meanwhile."""
        os.set_blocking(self.fd, False)
        sent, end = 0, time.time() + secs
        while sent < len(data) and time.time() < end:
            r, w, _ = select.select([self.fd], [self.fd], [], 0.02)
            if r:
                try: self.tail = (self.tail + os.read(self.fd, 65536))[-200000:]
                except OSError: break
            if w:
                try: sent += os.write(self.fd, data[sent:sent + 4096])
                except BlockingIOError: pass
        os.set_blocking(self.fd, True)

    def close(self):
        try:
            os.kill(self.pid, 9)
            os.waitpid(self.pid, 0)
        except OSError:
            pass


def check(ok, msg):
    global fails
    fails += not ok
    print(("PASS " if ok else "FAIL ") + msg)


# A flood in a background window: the keys still work (a new window, typing).
t = Term()
t.send("yes\r"); t.pump(1.0)
t.send("\x02c"); t.pump(1.0)
t.send("echo ZQ1\r")
check(t.pump(3.0, until="ZQ1"), "background flood: Ctrl+B c, then typing, works")
t.send("\x020"); t.pump(0.5)                 # back to the flooding window
t.send("\x03"); t.pump(0.5)                  # Ctrl+C stops it
t.send("echo ZQ1B\r")
check(t.pump(3.0, until="ZQ1B"), "background flood: Ctrl+B 0, Ctrl+C stops it")
t.close()

# A flood in the foreground window: Ctrl+C reaches it.
t = Term()
t.send("yes\r"); t.pump(1.0)
t.send("\x03"); t.pump(1.0)
t.send("echo ZQ2\r")
check(t.pump(3.0, until="ZQ2"), "foreground flood: Ctrl+C stops it")
t.close()

# Several floods at once.
t = Term()
for _ in range(3):
    t.send("yes\r"); t.pump(0.5)
    t.send("\x02c"); t.pump(0.5)
t.send("echo ZQ3\r")
check(t.pump(3.0, until="ZQ3"), "three floods: keys work")
t.close()

# A big paste to a flooding program that never reads it.
t = Term()
t.send("stty raw -echo; yes\r"); t.pump(1.0)
t.send_all(b"x" * 300000, 3.0)
t.send("\x02c"); t.pump(1.0)
t.send("echo ZQ4\r")
check(t.pump(4.0, until="ZQ4"), "paste into a flooding non-reader: Ctrl+B c works after")
t.close()

# A big paste to a slow reader still arrives whole (no lost input).
path = "/tmp/tmux_flood_test_%d.txt" % os.getpid()
t = Term()
t.send("stty raw -echo; head -c 100000 > %s\r" % path); t.pump(1.0)
t.send_all(b"abcdefghij" * 10000, 10.0)
t.pump(1.0)
got = os.path.getsize(path) if os.path.exists(path) else 0
check(got == 100000, "paste into a slow reader arrives whole (%d of 100000)" % got)
t.close()
try: os.unlink(path)
except OSError: pass

sys.exit(1 if fails else 0)
