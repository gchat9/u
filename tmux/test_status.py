#!/usr/bin/env python3
# Tests the status bar's clock and hostname (status.c):  python3 tmux/test_status.py [path/to/tmux]
# For each setting of TZ: tmux runs a long-lived program in its window with TZ set;
# the status bar's clock is read from the screen and compared with `date -u +%H:%M`
# (one minute either way is allowed: the minute may change between the two reads).
# The clock is UTC whatever TZ says.  The hostname shown must be the machine's, cut
# at the first dot.
import fcntl, os, pty, re, select, socket, struct, subprocess, sys, termios, time
HERE = os.path.dirname(os.path.abspath(__file__))
TMUX = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "tmux")
ANSI = re.compile(rb"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b[()][0-9A-Za-z]|\x1b[=>78DEHMc]")
ZONES = [None, "", "UTC0", "Europe/Rome", "America/New_York", "Asia/Kolkata",
         "CET-1CEST,M3.5.0,M10.5.0/3", "<+0330>-3:30", "Foo/Bar"]
def drain(fd, secs):
    out = b""; end = time.time() + secs
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try: out += os.read(fd, 65536)
            except OSError: break
    return out
def date_hhmm(zone):
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin")}
    return subprocess.run(["date", "-u", "+%H:%M"], env=env, capture_output=True, text=True).stdout.strip()
def minutes(hhmm):
    h, m = hhmm.split(":"); return int(h) * 60 + int(m)
def screen_clock(zone):
    env = {"HOME": "/tmp", "PATH": os.environ.get("PATH", "/usr/bin:/bin"), "TERM": "xterm-256color", "SHELL": "/bin/sh"}
    if zone is not None: env["TZ"] = zone
    pid, fd = pty.fork()
    if pid == 0:
        os.execve(TMUX, [TMUX, "new", "sleep", "30"], env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    out = drain(fd, 2.0)
    before = date_hhmm(zone)
    out += drain(fd, 0.3)
    shown = ANSI.sub(b"", out)
    os.write(fd, b"\x02q"); drain(fd, 0.5)
    for _ in range(40):
        done, _ = os.waitpid(pid, os.WNOHANG)
        if done: break
        drain(fd, 0.05); time.sleep(0.05)
    else:
        os.kill(pid, 9); os.waitpid(pid, 0)
    clocks = re.findall(rb"(?<![0-9:])([01][0-9]|2[0-3]):([0-5][0-9])(?![0-9:])", shown)
    return (clocks[-1][0].decode() + ":" + clocks[-1][1].decode() if clocks else None), shown, before
ok = True
def check(name, cond, detail=""):
    global ok; ok &= bool(cond)
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else "  " + detail))
host = socket.gethostname().split(".")[0]
for i, zone in enumerate(ZONES):
    shown_clock, shown, before = screen_clock(zone)
    label = "TZ=%r" % zone if zone is not None else "TZ unset"
    if shown_clock is None:
        check("clock shown (%s)" % label, False, repr(shown[-200:])); continue
    d = minutes(shown_clock) - minutes(before)
    d = (d + 720) % 1440 - 720      # a wrap at midnight counts as one minute
    check("clock in %s is UTC (screen %s, date %s)" % (label, shown_clock, before),
          abs(d) <= 1, "")
check("hostname shown, cut at the first dot", host.encode() in ANSI.sub(b"", screen_clock("UTC0")[1]), host)
print("SUMMARY: %s" % ("all passed" if ok else "FAILURES"))
sys.exit(0 if ok else 1)
