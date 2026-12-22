#!/usr/bin/env python3
"""Compare ./head with the system's head (GNU coreutils): make && ./test.py
For a cross build, set RUN to the emulator, e.g. RUN=qemu-aarch64-static."""
import itertools, os, random, shlex, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
OURS = shlex.split(os.environ.get("RUN", "")) + [os.path.join(HERE, "head")]
checks = failed = 0

def check(what, got, want):
    global checks, failed
    checks += 1
    if got != want:
        failed += 1
        print("FAIL", what, "\n  got ", repr(got)[:200], "\n  want", repr(want)[:200])

def run(cmd, args, data=b"", env=None):
    p = subprocess.run(cmd + args, input=data, capture_output=True, env=env)
    return p.returncode, p.stdout

def same(args, data=b""):
    check(args, run(OURS, args, data), run(["head"], args, data))

os.chdir(tempfile.mkdtemp())
random.seed(1)
files = {
    "empty": b"", "one": b"x", "nl": b"\n", "short": b"a\nb\nc\n",
    "nonl": b"a\nb\nc", "binary": bytes(random.randrange(256) for _ in range(20000)),
    "long": b"y" * 9000 + b"\nz\n", "many": b"".join(b"%d\n" % i for i in range(5000)),
}
for name, data in files.items():
    open(name, "wb").write(data)

opts = [[]]
for v in ["0", "1", "2", "3", "10", "11", "4095", "4096", "4097", "9001", "100000",
          "1k", "2K", "1M", "1G", "+3", "99999999999999999"]:
    opts += [["-n", v], ["-c", v]]
opts += [["-n5"], ["-c5"], ["-5"], ["-qn", "2"], ["-vc3"], ["-q"], ["-v"],
         ["-n", "1", "-c", "4"], ["-c", "4", "-n", "1"], ["-q", "-v"]]
for o, (name, data) in itertools.product(opts, files.items()):
    same(o + [name])
    same(o, data)

for args in [["short", "nonl"], ["empty", "one", "many"], ["-q", "short", "nonl"],
             ["short", "-n", "2", "nonl"], ["-v", "-"], ["short", "-", "nl"],
             ["nosuch", "short"], ["short", "nosuch", "nl"], ["nosuch"],
             ["--", "short"], ["."], [".", "short"], ["-n", "0", "short", "nl"]]:
    same(args, b"from\nstdin\n")

# Rejected, with no output (GNU head accepts the first three).
for args in [["-n", "-1"], ["--lines=1"], ["-n", "1kB"], ["-n"], ["-n", ""],
             ["-n", "x"], ["-x"], ["-c", "1x"]]:
    check(args, run(OURS, args, b"a\nb\n"), (1, b""))

# A seekable input is left just past what was printed.
def rest(cmd, args, name):
    with open(name, "rb") as f:
        p = subprocess.run(cmd + args, stdin=f, capture_output=True)
        return p.returncode, p.stdout, os.lseek(f.fileno(), 0, os.SEEK_CUR)

for name, args in itertools.product(files, [["-n1"], ["-n3"], ["-n1000"], ["-c7"], ["-n0"]]):
    check(("offset", name, args), rest(OURS, args, name), rest(["head"], args, name))

# Data arriving in pieces, and input that never ends.
def shell(script):
    return subprocess.run(["sh", "-c", script, "sh"] + OURS, capture_output=True,
                          timeout=10).stdout

check("pieces", shell('(printf "a\\nb"; sleep 0.1; printf "c\\nd\\n") | "$@" -n 2'), b"a\nbc\n")
check("endless", shell('yes | "$@" -n 3'), b"y\ny\ny\n")
check("endless bytes", shell('"$@" -c 100000 /dev/zero | wc -c').strip(), b"100000")

with open("/dev/full", "wb") as full:
    check("write error", subprocess.run(OURS + ["short"], stdout=full).returncode, 1)

# Little on the stack above argv: locals must not reach up there.
for i in range(50):
    check("env -i", run(OURS, ["-n1", "short", "nl"], env={}),
          run(["head"], ["-n1", "short", "nl"]))

print("%d checks, %d failed" % (checks, failed))
sys.exit(failed != 0)
