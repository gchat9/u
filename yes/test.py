#!/usr/bin/env python3
"""Compare ./yes with the system's yes (GNU coreutils): make && ./test.py
For a cross build, set RUN to the emulator, e.g. RUN=qemu-aarch64-static."""
import os, shlex, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
OURS = shlex.split(os.environ.get("RUN", "")) + [os.path.join(HERE, "yes")]
checks = failed = 0

def check(what, got, want):
    global checks, failed
    checks += 1
    if got != want:
        failed += 1
        print("FAIL", what, "\n  got ", repr(got)[:200], "\n  want", repr(want)[:200])

def first(cmd, args, n, env=None):
    p = subprocess.Popen(cmd + args, stdout=subprocess.PIPE, env=env)
    data = p.stdout.read(n)
    p.kill()
    p.wait()
    p.stdout.close()
    return data

cases = [[], ["n"], ["a", "b", "c"], [""], ["", ""], ["", "x", ""], ["a  b", " c "],
         ["--"], ["--", "x"], ["--", "--"], ["-"], ["multi\nline"]]
# around the half and whole buffer sizes, and longer than it
for n in (1, 2, 7, 2046, 2047, 2048, 4094, 4095, 4096, 4097, 100000):
    cases += [["z" * n], ["q" * n, "tail"]]
for args in cases:
    name = [a if len(a) < 20 else len(a) for a in args]
    check(name, first(OURS, args, 500000), first(["yes"], args, 500000))
    check((name, "env -i"), first(OURS, args, 5000, {}), first(["yes"], args, 5000))

# A "--" further on is printed (GNU yes drops it).
check("later --", first(OURS, ["x", "--", "y"], 14), b"x -- y\nx -- y\n")

with open("/dev/full", "wb") as full:
    check("write error", subprocess.run(OURS, stdout=full, timeout=10).returncode, 1)

print("%d checks, %d failed" % (checks, failed))
sys.exit(failed != 0)
