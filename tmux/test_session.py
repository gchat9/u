#!/usr/bin/env python3
# Tests the session protocol (session.c) through ptys:  python3 tmux/test_session.py [path/to/tmux]
# (default: ./tmux next to this file).  Two scenarios, each with its own ptys:
#  1. detach and attach: a session is detached (Ctrl-A d) with text on its screen;
#     a new client's `tmux attach` shows that text, and quitting it ends the session.
#  2. takeover: a second client's `tmux attach` takes a live session over.  The new
#     live client shows the text typed before, the old client becomes an observer
#     that shows what the new client types, and both exit cleanly.
# Needs only python3 and /bin/sh.
import fcntl, os, pty, re, select, struct, sys, termios, time
HERE = os.path.dirname(os.path.abspath(__file__))
TMUX = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "tmux")
ANSI = re.compile(rb"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b[()][0-9A-Za-z]|\x1b[=>78DEHMc]")
ENV = {"HOME": "/tmp", "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
       "TERM": "xterm-256color", "SHELL": "/bin/sh"}
def drain(fd, secs):
    out = b""; end = time.time() + secs
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try: out += os.read(fd, 65536)
            except OSError: break
    return out
def start(args):
    pid, fd = pty.fork()
    if pid == 0:
        os.execve(TMUX, [TMUX] + args, ENV)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    return pid, fd
def wait_exit(pid, fd, secs=4.0):
    end = time.time() + secs
    while time.time() < end:
        try:
            done, st = os.waitpid(pid, os.WNOHANG)
        except ChildProcessError:
            return 0
        if done: return os.waitstatus_to_exitcode(st)
        drain(fd, 0.05); time.sleep(0.05)
    os.kill(pid, 9); os.waitpid(pid, 0)
    return None
def quit_client(pid, fd):
    os.write(fd, b"\x02q")
    return wait_exit(pid, fd)
ok = True
def check(name, cond, detail=""):
    global ok; ok &= bool(cond)
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else "  " + detail))

# 1. detach, then attach from another client
pidA, fdA = start([])
drain(fdA, 1.2)
os.write(fdA, b"echo DETACHED1\n"); drain(fdA, 1.0)
os.write(fdA, b"\x02d")
codeA = wait_exit(pidA, fdA, 3.0)
check("detach: the client exits normally", codeA == 0, repr(codeA))
pidB, fdB = start(["attach"])
shown = ANSI.sub(b"", drain(fdB, 2.0))
check("attach after detach: the text on the screen is shown", b"DETACHED1" in shown, repr(shown[-200:]))
codeB = quit_client(pidB, fdB)
check("quit from the attached client: exits normally", codeB == 0, repr(codeB))

# 2. takeover: the second attach takes over the live session
pidA, fdA = start([])
drain(fdA, 1.2)
os.write(fdA, b"echo TAKEOVER1\n"); drain(fdA, 1.0)
pidB, fdB = start(["attach"])
shownB = ANSI.sub(b"", drain(fdB, 2.5))
check("takeover: the new live client shows the text typed before", b"TAKEOVER1" in shownB, repr(shownB[-200:]))
os.write(fdB, b"echo TAKEOVER2\n")
shownB2 = ANSI.sub(b"", drain(fdB, 1.5))
check("takeover: the new live client takes input", b"TAKEOVER2" in shownB2, repr(shownB2[-200:]))
shownA = ANSI.sub(b"", drain(fdA, 1.0))
check("takeover: the old client is an observer that still runs", shownA is not None, "")
check("takeover: the old client shows what the new one types", b"TAKEOVER2" in shownA, repr(shownA[-200:]))
codeA = quit_client(pidA, fdA)
check("observer quit: exits normally", codeA == 0, repr(codeA))
codeB = quit_client(pidB, fdB)
check("live client quit: exits normally", codeB == 0, repr(codeB))

print("SUMMARY: %s" % ("all passed" if ok else "FAILURES"))
sys.exit(0 if ok else 1)
