#!/usr/bin/env python3
# Tests _lib/tz.h against the C library's localtime():  python3 _lib/tz_test.py [zone ...]
# Builds tz_test.c freestanding (TZ_CFLAGS="-DTZ_FULL" for that variant; TZ_M32=1 for i386,
# if gcc -m32 can link) and, for each zone file under /usr/share/zoneinfo (all of them, or
# the ones named) whose rule line tz.h understands, feeds it ascending Unix times from 2025
# to 2100: a sample every TZ_STEP days (3), around every New Year, 300 random ones, and,
# around every change of UTC offset that localtime() has (found by bisection), the second
# before, at and after it.  tz.h must give
#   warm: the offset that localtime() has at every one of those times, the way tmux
#         has it: tz_update() called only once the time reaches the last "next";
#   cold: the same, with tz_update() called afresh for every time, and a "next" that is
#         the true next change of offset, to the second (UTC and the like: TZ_NEVER; after the
#         last change before 2100: any time after the time).
# The zones it does not understand (by the rule line: see supported()) are only run, for
# a crash.  TZDIR=/tmp/slim tests other zone files (zic -b slim -d /tmp/slim tzdata.zi).
import os, random, re, subprocess, sys, tempfile, time, calendar
HERE = os.path.dirname(os.path.abspath(__file__))
ZI = os.environ.get("TZDIR", "/usr/share/zoneinfo")
NEVER = 0xffffffff
CFLAGS = os.environ.get("TZ_CFLAGS", "").split()
FULL = "-DTZ_FULL" in CFLAGS
FLAGS = ["-Os", "-Wall", "-Wextra", "-static", "-nostdlib", "-ffreestanding", "-fno-stack-protector",
         "-fno-pic", "-fno-pie", "-no-pie", "-fomit-frame-pointer", "-Wno-attributes",
         "-Wl,-z,max-page-size=0x1000", "-Wl,--build-id=none",
         "-Wl,-T," + os.path.join(HERE, "..", "_sys", "cleanup-re+rw.ld")] + CFLAGS
if os.environ.get("TZ_M32"): FLAGS.insert(0, "-m32")
STEP = int(os.environ.get("TZ_STEP", 3)) * 86400
LO, HI = 1780272000, 4102444800              # 2026-06 .. 2100

NAME = r"(?:[A-Za-z]+|<[^>]*>)"
HM = r"[+-]?\d+(?::\d\d)?" if FULL else r"[+-]?\d+"
RULE = r",M\d+\.\d+\.\d+(?:/%s)?" % HM
DST = NAME + ("(?:%s)?" % HM if FULL else "")
SUPPORTED = re.compile(r"^%s%s(?:%s(?:%s){2})?$" % (NAME, HM, DST, RULE))

def rule_line(zone):
    with open(os.path.join(ZI, zone), "rb") as f:
        f.seek(0, 2); n = f.tell(); f.seek(max(0, n - 128)); b = f.read()
    return b.rstrip(b"\n").split(b"\n")[-1].decode("latin1")

# Zones whose rule line is not the whole story: Morocco (negative DST in Ramadan) and Palestine
# (Ramadan again) have an explicit table to 2087, and the line is only for after it.
TABLE = ("Africa/Casablanca", "Africa/El_Aaiun", "Asia/Gaza", "Asia/Hebron")

def supported(zone):
    if zone in TABLE: return False
    line = rule_line(zone)
    return len(line) <= 30 and bool(SUPPORTED.match(line))

def zones():
    out = []
    for d, ds, fs in os.walk(ZI):
        ds[:] = [x for x in ds if x not in ("posix", "right")]
        for f in fs:
            p = os.path.join(d, f)
            try:
                with open(p, "rb") as fh:
                    if fh.read(4) == b"TZif": out.append(os.path.relpath(p, ZI))
            except OSError: pass
    return sorted(out)

def off_at(t): return time.localtime(t).tm_gmtoff

def instants():
    days = list(range(LO, HI, STEP)) + [HI]
    offs = [off_at(t) for t in days]
    ts, changes = set(days), []
    for i in range(len(days) - 1):
        if offs[i] != offs[i + 1]:
            lo, hi = days[i], days[i + 1]    # hi: the first second with the new offset
            while hi - lo > 1:
                mid = (lo + hi) // 2
                if off_at(mid) == offs[i]: lo = mid
                else: hi = mid
            ts.update((hi - 1, hi, hi + 1))
            changes.append(hi)
    for y in range(2027, 2100):              # the year is figured roughly: New Year is the test
        ny = calendar.timegm((y, 1, 1, 0, 0, 0))
        ts.update(ny + d for d in (-86400, -43200, -3600, -1, 0, 1, 3600, 43200, 86400))
    ts.update(random.Random(7).sample(range(LO, HI), 300))
    return sorted(ts), changes

def run(exe, zone, mode, ts):
    r = subprocess.run([exe, os.path.join(ZI, zone), mode], input="\n".join(map(str, ts)) + "\n",
                       capture_output=True, text=True, timeout=300)
    return r.returncode, [tuple(map(int, l.split())) for l in r.stdout.splitlines()]

def main():
    tmp = tempfile.mkdtemp(prefix="tz-test-")
    exe = os.path.join(tmp, "tz_test")
    b = subprocess.run(["gcc", *FLAGS, os.path.join(HERE, "tz_test.c"), "-o", exe], capture_output=True, text=True)
    if b.returncode: print("FAIL: does not build\n" + b.stderr[-1500:]); return 1
    ok = fail = skip = 0
    for zone in sys.argv[1:] or zones():
        os.environ["TZ"] = zone; time.tzset()
        ts, changes = instants()
        if not supported(zone):              # only that it runs, and ends
            rc, rows = run(exe, zone, "cold", ts[::50])
            if rc or len(rows) != len(ts[::50]): fail += 1; print("FAIL %s: exit %d, %d rows" % (zone, rc, len(rows)))
            else: skip += 1
            continue
        want = [off_at(t) for t in ts]
        true_next, j = [], 0                 # the first change of offset after each time
        for t in ts:
            while j < len(changes) and changes[j] <= t: j += 1
            true_next.append(changes[j] if j < len(changes) else NEVER if not changes else None)   # None: past 2100
        bad = []
        for mode in ("warm", "cold"):
            rc, rows = run(exe, zone, mode, ts)
            if rc or len(rows) != len(ts): bad.append("%s: exit %d, %d rows" % (mode, rc, len(rows))); continue
            for t, w, tn, (o, n) in zip(ts, want, true_next, rows):
                if o != w: bad.append("%s t=%d: offset %d, want %d" % (mode, t, o, w))
                elif mode == "cold" and (n <= t if tn is None else n != tn): bad.append("cold t=%d: next %d, true change %s" % (t, n, tn))
        if bad: fail += 1; print("FAIL %s: %d bad, e.g. %s" % (zone, len(bad), bad[:3]))
        else: ok += 1
    print("SUMMARY: %d zones ok, %d failed, %d not understood (and run)" % (ok, fail, skip))
    return 1 if fail else 0

sys.exit(main())
