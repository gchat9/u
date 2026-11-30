#!/usr/bin/env python3
# Tests the window's pty (pty.c) through a pty:  python3 tmux/test_pty.py [path/to/tmux]
# (default: ./tmux next to this file).  Each scenario starts tmux on its own,
# runs or types a command in its window, reads the output and quits with Ctrl-A q.
# The checks: the program in a window sees TERM=xterm-256color whatever tmux had;
# the shell is $SHELL, or /bin/bash when that is not set; a name in argv is found
# along PATH (through directories that are not there, and with no PATH at all); a
# script without "#!" runs under /bin/sh; the program has the controlling terminal
# and the window's size; a second window gets a shell too; a program that does not
# exist does not take tmux down.  Needs only python3 and /bin/sh.
import fcntl, os, pty, re, select, struct, sys, tempfile, termios, time
HERE = os.path.dirname(os.path.abspath(__file__))
TMUX = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "tmux")
ANSI = re.compile(rb"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b[()][0-9A-Za-z]|\x1b[=>78DEHMc]")
def drain(fd, secs):
    out = b""; end = time.time() + secs
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try: out += os.read(fd, 65536)
            except OSError: break
    return out
def start(args, env):
    pid, fd = pty.fork()
    if pid == 0:
        os.execve(TMUX, [TMUX] + args, env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    return pid, fd
def finish(pid, fd):
    # Ctrl-A q, then the client's exit status (None: it did not exit in 4 s).
    # drain() returns at once once the client has closed the pty, so the wait
    # is paced by the sleep, not by drain().
    os.write(fd, b"\x02q")
    end = time.time() + 4.0
    while time.time() < end:
        try:
            done, st = os.waitpid(pid, os.WNOHANG)
        except ChildProcessError:
            return 0
        if done: return os.waitstatus_to_exitcode(st)
        drain(fd, 0.05)
        time.sleep(0.05)
    os.kill(pid, 9); os.waitpid(pid, 0)
    return None
def run(args, env, typed=None, wait=1.5, until=None):
    # Start tmux, optionally type a line into the window, return (output, exit status).
    # until: a marker the window's output is waited for (up to 8 s: an emulated tmux,
    # or a slow machine, starts a command later than a fixed wait allows).
    pid, fd = start(args, env)
    if until is None:
        out = drain(fd, 1.2)
    else:
        out = b""; end = time.time() + 8
        while until not in ANSI.sub(b"", out) and time.time() < end:
            out += drain(fd, 0.2)
    if typed is not None:
        os.write(fd, typed)
        out += drain(fd, 1.5)
    out += drain(fd, wait)
    return ANSI.sub(b"", out), finish(pid, fd)
BASE = {"HOME": "/tmp", "PATH": os.environ.get("PATH", "/usr/bin:/bin")}
ok = True
def check(name, cond, detail=""):
    global ok; ok &= bool(cond)
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else "  " + detail))
tmpdir = tempfile.mkdtemp(prefix="test_pty.")

# 1. $SHELL is used for the window, and TERM is xterm-256color even when tmux has another
env = dict(BASE, TERM="screen", SHELL="/bin/sh")
out, code = run([], env, typed=b'echo "S1[$TERM]"\n')
check("shell from $SHELL, TERM replaced (screen -> xterm-256color)",
      b"S1[xterm-256color]" in out and b"S1[screen]" not in out, repr(out[-300:]))
check("1: client exits normally", code == 0, repr(code))

# 2. $SHELL=/bin/bash is the shell
env = dict(BASE, TERM="xterm-256color", SHELL="/bin/bash")
out, code = run([], env, typed=b'echo "S2[${BASH}]"\n')
check("shell from $SHELL=/bin/bash", b"S2[/bin/bash]" in out, repr(out[-300:]))

# 3. no $SHELL: /bin/bash
env = dict(BASE, TERM="xterm-256color")
env.pop("SHELL", None)
out, code = run([], env, typed=b'echo "S3[${BASH}]"\n')
check("no $SHELL: /bin/bash", b"S3[/bin/bash]" in out, repr(out[-300:]))

# The commands of 4..8 print and then sleep: tmux quits when its last window's program
# has exited, and a program that exits at once may do so before tmux has drawn what it
# printed (an emulated tmux often does: SIGCHLD is seen before the pty's data).
# 4. a command found along PATH
env = dict(BASE, TERM="screen", SHELL="/bin/sh")
out, code = run(["new", "sh", "-c", 'echo "S4[$TERM]"; sleep 2'], env, until=b"S4[")
check("argv[0] found on PATH; TERM set", b"S4[xterm-256color]" in out, repr(out[-300:]))

# 5. a command given by its path
out, code = run(["new", "/bin/sh", "-c", 'echo "S5[$TERM]"; sleep 2'], env, until=b"S5[")
check("argv[0] with a '/' is run as it is", b"S5[xterm-256color]" in out, repr(out[-300:]))

# 6. PATH set, with a directory that is not there before the one with the command
env5 = dict(BASE, TERM="xterm-256color", SHELL="/bin/sh", PATH="/nonexistent-dir:/bin:/usr/bin")
out, code = run(["new", "sh", "-c", 'echo "S6[$TERM]"; sleep 2'], env5, until=b"S6[")
check("PATH: a missing directory is skipped", b"S6[xterm-256color]" in out, repr(out[-300:]))

# 7. no PATH at all: the default search path
env7 = {"HOME": "/tmp", "TERM": "xterm-256color", "SHELL": "/bin/sh"}
out, code = run(["new", "sh", "-c", 'echo "S7[$TERM]"; sleep 2'], env7, until=b"S7[")
check("no PATH: the default search path finds sh", b"S7[xterm-256color]" in out, repr(out[-300:]))

# 8. a script with no "#!": by its path, and by a name on PATH (both go to /bin/sh)
script = os.path.join(tmpdir, "nsh")
with open(script, "w") as f:
    f.write('echo "S8[$TERM]"\nsleep 2\n')
os.chmod(script, 0o755)
out, code = run(["new", script], env, until=b"S8[")
check("no #! : run under /bin/sh (given by path)", b"S8[xterm-256color]" in out, repr(out[-300:]))
env8 = dict(BASE, TERM="xterm-256color", SHELL="/bin/sh", PATH=tmpdir + ":/bin:/usr/bin")
out, code = run(["new", "nsh"], env8, until=b"S8[")
check("no #! : run under /bin/sh (found on PATH)", b"S8[xterm-256color]" in out, repr(out[-300:]))

# 9. a program that does not exist: the window fails, tmux does not
out, code = run(["new", "no-such-program-for-test-pty"], env)
check("missing program: tmux exits normally", code == 0, repr(code))

# 10. controlling terminal on a pty, and the window size
out, code = run([], env, typed=b'echo "S10[$(tty)|$(stty size)]"\n')
check("the shell has a controlling terminal (/dev/pts/N)",
      re.search(rb"S10\[/dev/pts/\d+\|", out) is not None, repr(out[-300:]))
check("the window size is set (80 columns)",
      re.search(rb"S10\[/dev/pts/\d+\|\d+ 80\]", out) is not None, repr(out[-300:]))

# 11. a second window gets its own shell, with the same environment
pid, fd = start([], env)
drain(fd, 1.2)
os.write(fd, b"\x02c"); drain(fd, 1.5)
os.write(fd, b'echo "S11[$TERM]"\n')
out = ANSI.sub(b"", drain(fd, 1.5))
check("new window: its shell runs with TERM=xterm-256color", b"S11[xterm-256color]" in out, repr(out[-300:]))
check("new window: client exits normally", finish(pid, fd) == 0)

os.unlink(script) if os.path.exists(script) else None
os.rmdir(tmpdir) if os.path.isdir(tmpdir) and not os.listdir(tmpdir) else None
print("SUMMARY: %s" % ("all passed" if ok else "FAILURES"))
sys.exit(0 if ok else 1)
