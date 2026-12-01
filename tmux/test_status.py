#!/usr/bin/env python3
# Tests the status bar's clock and hostname (status.c, _lib/tz.h):  python3 tmux/test_status.py [path/to/tmux]
# The clock is the local time of /etc/localtime, and TZ is not read.  For each zone: tmux
# runs a long-lived program in its window, with /etc/localtime bound over by the zone's
# file (in a private mount namespace: `unshare -m`, needs root; else only the system's own
# zone is tried) and TZ set to another zone, which must make no difference; the status
# bar's clock is read from the screen and compared with `date +%H:%M` in that zone (one
# minute either way is allowed: the minute may change between the two reads).  Changes
# of offset are tested by _lib/tz_test.py.  The hostname shown must be the machine's,
# cut at the first dot.
import fcntl, os, pty, re, select, socket, struct, subprocess, sys, termios, time
HERE = os.path.dirname(os.path.abspath(__file__))
TMUX = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "tmux")
ANSI = re.compile(rb"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b[()][0-9A-Za-z]|\x1b[=>78DEHMc]")
ZI = "/usr/share/zoneinfo"
ZONES = [None, "UTC", "Europe/Athens", "Europe/London", "Atlantic/Azores", "America/Los_Angeles",
         "America/Phoenix"]          # None: the system's own /etc/localtime
def can_bind():
    r = subprocess.run(["unshare", "-m", "sh", "-c", "mount --bind %s/UTC /etc/localtime" % ZI], capture_output=True)
    return r.returncode == 0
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
    if zone is not None: env["TZ"] = zone
    return subprocess.run(["date", "+%H:%M"], env=env, capture_output=True, text=True).stdout.strip()
def minutes(hhmm):
    h, m = hhmm.split(":"); return int(h) * 60 + int(m)
def screen_clock(zone):
    env = {"HOME": "/tmp", "PATH": os.environ.get("PATH", "/usr/bin:/bin"), "TERM": "xterm-256color", "SHELL": "/bin/sh"}
    env["TZ"] = "Pacific/Auckland"       # not read: whatever it is, the clock is /etc/localtime's
    pid, fd = pty.fork()
    if pid == 0:
        if zone is None: os.execve(TMUX, [TMUX, "new", "sleep", "30"], env)
        os.execve("/usr/bin/unshare", ["unshare", "-m", "sh", "-c",
                  'mount --bind "$1" /etc/localtime && exec "$2" new sleep 30', "sh", "%s/%s" % (ZI, zone), TMUX], env)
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
bind = can_bind()
for zone in ZONES:
    label = "zone %s" % zone if zone else "the system's zone"
    if zone and not bind:
        print("SKIP %s (cannot bind over /etc/localtime)" % label); continue
    shown_clock, shown, before = screen_clock(zone)
    if shown_clock is None:
        check("clock shown (%s)" % label, False, repr(shown[-200:])); continue
    d = minutes(shown_clock) - minutes(before)
    d = (d + 720) % 1440 - 720      # a wrap at midnight counts as one minute
    check("clock in %s is its local time (screen %s, date %s)" % (label, shown_clock, before),
          abs(d) <= 1, "")
check("hostname shown, cut at the first dot", host.encode() in ANSI.sub(b"", screen_clock(None)[1]), host)
print("SUMMARY: %s" % ("all passed" if ok else "FAILURES"))
sys.exit(0 if ok else 1)
