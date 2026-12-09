#!/usr/bin/env python3
# Tests tmux's slow output mode (SLOW_OUTPUT, see config.h) through a pty:
#   make CC='gcc -DSLOW_OUTPUT=1' && python3 test_slow.py [path/to/tmux]
# (default: ./tmux next to this file).  What a program prints is held for BATCH_MS
# (1000) and shown in one update, unless a key was typed within INTERACTIVE_MS (2000);
# no output is lost, and the programs are never kept from writing.  Needs python3 and bash.
import fcntl, os, pty, re, select, struct, sys, termios, time
HERE = os.path.dirname(os.path.abspath(__file__))
TMUX = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "tmux")
ANSI = re.compile(rb"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b[()][A-Z0-9]|\x1b[=>78]|\x1b\][^\x07]*\x07")
IDLE = 2.5          # longer than INTERACTIVE_MS: the next command starts from rest
SLEEP = "2.3"       # a command's output comes after the interactivity timer ran out
ok = True
def check(name, cond, detail=""):
    global ok; ok &= bool(cond)
    print(("PASS " if cond else "FAIL ") + name + (" " + detail if detail else ""))
def start():
    pid, fd = pty.fork()
    if pid == 0:
        os.execve(TMUX, [TMUX], dict(TERM="xterm-256color", SHELL="/bin/bash", PS1="$ ",
                                     HOME="/tmp", PATH=os.environ.get("PATH", "/usr/bin:/bin")))
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    return pid, fd
def collect(fd, secs, t0, until=None):
    # [(seconds since t0, bytes)] for what arrives in the next secs (or until `until` is seen)
    out = []; end = time.time() + secs
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.02)
        if r:
            try: b = os.read(fd, 65536)
            except OSError: break
            out.append((time.time() - t0, b))
            if until and until in ANSI.sub(b"", b"".join(x for _, x in out)): break
    return out
def run(cmd, secs=5.0, until=None, midkey=None):
    # type cmd without its Enter, let that settle, then Enter: what comes after is returned,
    # as chunks timed from the Enter.  midkey: (seconds after Enter, bytes) typed on the way.
    time.sleep(IDLE)
    os.write(fd, b"\x15" + cmd.encode()); collect(fd, 0.3, time.time())   # (^U: a clean line)
    t0 = time.time(); os.write(fd, b"\r")
    if midkey:
        a = collect(fd, midkey[0], t0); os.write(fd, midkey[1])
        return a + collect(fd, secs - midkey[0], t0, until)
    return collect(fd, secs, t0, until)
def digits(chunks):
    # when 1, 2 ... 9 (in this order) were first shown: [seconds], or None
    want, got = b"1", []
    for t, b in chunks:
        for c in ANSI.sub(b"", b"").join([ANSI.sub(b"", b)]):
            if len(got) < 9 and c == ord("123456789"[len(got)]): got.append(t)
    return got if len(got) == 9 else None
def spread(g): return g[-1] - g[0]

pid, fd = start()
collect(fd, 1.0, time.time())
LOOP = 'for i in {1..9}; do printf "$i"; sleep .1; done; echo'

# Typing: output is shown as it comes (the mode is invisible).
g = digits(run(LOOP, 2.5))
check("typed loop: digits shown as they come", g and g[0] < 0.4 and spread(g) > 0.6, repr(g))
g = digits(run("echo 123456789", 1.5))
check("typed echo: shown at once", g and g[-1] < 0.4, repr(g))

# At rest: a loop and an echo give the same, one update after BATCH_MS.
g = digits(run("sleep %s; %s" % (SLEEP, LOOP), 5.5))
check("idle loop: digits held, then shown together", g and g[0] > 3.0 and spread(g) < 0.15, repr(g))
g = digits(run("sleep %s; echo 123456789" % SLEEP, 5.5))
check("idle echo: held, then shown", g and g[0] > 3.0 and spread(g) < 0.15, repr(g))
check("... a bit over BATCH_MS after the output", g and g[0] < 4.0, repr(g))

# A key while output is held: it is shown at once with the key's echo.
ch = run("sleep %s; echo HELD" % SLEEP, 5.0, until=b"HELD", midkey=(2.6, b"z"))
t = [t for t, b in ch if b"HELD" in ANSI.sub(b"", b)]
check("a key shows what is held", t and 2.6 <= t[0] < 3.1, repr(t))

# A bell is held too, and several make one.
ch = run("sleep %s; printf '\\a\\a\\a'" % SLEEP, 5.0)
bells = [t for t, b in ch for _ in range(b.count(b"\x07"))]
check("a bell: once, with the update", len(bells) == 1 and bells[0] > 3.0, repr(bells))

# A lot of output (several pty buffers) does not wait for the screen: the programs are
# read from all the time, so it is done after one batch, not after one batch per buffer.
t = time.time(); ch = run("sleep %s; seq 1 30000; echo FIN" % SLEEP, 12.0, until=b"30000\r\nFIN")
done = [t for t, b in ch if b"FIN" in b]
check("30000 lines: done after about one batch", done and done[0] < 4.5, repr(done))
os.write(fd, b"\x02l")                                   # redraw: what the screen holds
scr = ANSI.sub(b"", b"".join(b for _, b in collect(fd, 1.0, time.time())))
check("... and the last lines are on the screen", b"29999" in scr and b"30000" in scr and b"FIN" in scr)

os.write(fd, b"\x02q"); collect(fd, 0.5, time.time())
print("SUMMARY: %s" % ("all passed" if ok else "FAILURES"))
sys.exit(0 if ok else 1)
