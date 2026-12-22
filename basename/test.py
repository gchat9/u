#!/usr/bin/env python3
"""Compare ./basename with the system's basename (GNU coreutils): make && ./test.py
For a cross build, set RUN to the emulator, e.g. RUN=qemu-aarch64-static."""
import itertools, os, shlex, subprocess, sys

NAME = "basename"
HERE = os.path.dirname(os.path.abspath(__file__))
OURS = shlex.split(os.environ.get("RUN", "")) + [os.path.join(HERE, NAME)]
checks = failed = 0

def run(cmd, args, env=None):
    p = subprocess.run(cmd + args, capture_output=True, env=env)
    return p.returncode, p.stdout

def check(args, want=None, env=None):
    global checks, failed
    checks += 1
    got = run(OURS, args, env)
    if want is None:
        want = run([NAME], args)
    if got != want:
        failed += 1
        print("FAIL", repr(args)[:100], "\n  got ", repr(got)[:200], "\n  want", repr(want)[:200])

# every string of up to 5 of these
paths = ["".join(c) for n in range(6) for c in itertools.product("ab./", repeat=n)]
paths += ["/usr/lib/libc.so", "//a//b//", "a b/c d", "x/" * 3000 + "y", "-"]

for p in paths:
    check(["--", p])
for p, s in itertools.product(paths[::3], ["", "a", ".a", "/a", "a/", "/", "ab", "bab"]):
    check(["--", p, s])
for i in range(0, len(paths), 7):
    some = paths[i:i + 7]
    check(["-a", "--"] + some)
    check(["-s", ".b", "--"] + some)
    check(["-za", "-sa", "--"] + some)
for args in [["-z", "a/b"], ["-as.c", "x.c", "d/y.c"], ["-s", ".c", "x.c"], ["a", "-z"],
             ["-", "-"], [], ["a", "b", "c"], ["-a"], ["-s"], ["-x", "a"]]:
    check(args)
check(["--multiple", "a"], want=(1, b""))  # long options are not supported
for i in range(50):
    check(["/a/bb/ccc"], want=run([NAME], ["/a/bb/ccc"]), env={})
with open("/dev/full", "wb") as full:
    checks += 1
    failed += subprocess.run(OURS + ["a"], stdout=full).returncode != 1

print("%d checks, %d failed" % (checks, failed))
sys.exit(failed != 0)
