#!/usr/bin/env python3
# What _lib/tz.h costs, in three separate figures (x86-64, -Os, as tmux builds it):
#   python3 _lib/tz_cost.py [-DTZ_FULL ...]
#  .text       bytes of code (sizes of the symbols of the tz code: tz_update() with what is
#              inlined into it, and the helpers it calls), plus the path string in .rodata;
#  peak data   the stack tz_update() uses while it runs (return address included), the most
#              of several zones, before and after the last change in the table: painted
#              and measured by tz_cost.c; nothing else is used (no heap, no static buffer);
#  permanent   what is kept outside tz_update(): none in tz.h (no static of its own: the
#              .data and .bss symbols of tz.h's code are counted); the caller keeps the
#              int32 offset and uint32 time of the next change: 8 bytes.
import os, re, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
ZI = os.environ.get("TZDIR", "/usr/share/zoneinfo")
ZONES = ["Europe/Athens", "Europe/London", "Atlantic/Azores", "America/Los_Angeles", "America/Phoenix", "UTC"]
TIMES = [1790000000, 1810000000, 4000000000]       # 2026, 2027, 2096
FLAGS = ["-Os", "-Wall", "-Wextra", "-Wno-attributes", "-g0", "-ffreestanding", "-fno-stack-protector",
         "-fno-asynchronous-unwind-tables", "-fomit-frame-pointer", "-ffunction-sections", "-fdata-sections",
         "-static", "-nostdlib", "-fno-pic", "-fno-pie", "-no-pie", "-Wl,-z,max-page-size=0x1000",
         "-Wl,--build-id=none", "-Wl,--gc-sections", "-Wl,-T," + os.path.join(HERE, "..", "_sys", "cleanup-re+rw.ld")]
exe = os.path.join(tempfile.mkdtemp(prefix="tz-cost-"), "tz_cost")
b = subprocess.run(["gcc", *FLAGS, *sys.argv[1:], os.path.join(HERE, "tz_cost.c"), "-o", exe], capture_output=True, text=True)
if b.returncode: print(b.stderr); sys.exit(1)
syms = {}
for l in subprocess.run(["nm", "-S", "--radix=d", exe], capture_output=True, text=True).stdout.splitlines():
    f = l.split()
    if len(f) == 4: syms[f[3]] = (int(f[1]), f[2])
code = sum(sz for n, (sz, t) in syms.items() if t in "tT" and (n.startswith("tz_") or n == "probe_call"))
data = sum(sz for n, (sz, t) in syms.items() if t in "bBdD" and n.startswith("tz_") and n != "tz_path")
stack = 0
for z in ZONES:
    for t in TIMES:
        r = subprocess.run([exe, os.path.join(ZI, z), str(t)], capture_output=True, text=True)
        stack = max(stack, int(r.stdout.split()[0]))
print(".text      %4d bytes  (%s)" % (code, ", ".join("%s %d" % (n, sz) for n, (sz, t) in sorted(syms.items()) if t in "tT" and (n.startswith("tz_") or n == "probe_call"))))
print("peak data  %4d bytes  (stack, incl. return address; nothing else)" % stack)
print("permanent  %4d bytes  in tz.h; 8 in the caller (int32 offset, uint32 next)" % data)
