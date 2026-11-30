#!/usr/bin/env python3
# Tests _lib/errstr.h against the C library's strerror(): python3 _lib/errstr_test.py
# The table has the messages of the errnos a tmux call can return (COVERED below must
# match the table in errstr.h); every other errno reads "Unknown error".  This test
# is for the host: it needs glibc's strerror() as the reference.
import os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
COVERED = [1,2,3,4,5,8,9,10,11,12,13,16,17,18,20,21,22,23,24,28,30,32,36,40,71,88,97,98,100,101,103,104,105,107,110,111,113,114,115]
SRC = r'''
#define EXPORT_IMPLEMENTATIONS 1
#include <stdio.h>
#include "errstr.h"
char *strerror(int);
int main(void) {
    for (int e = 1; e <= 133; e++)
        printf("%d\t%s\t%s\n", e, errstr(e), strerror(e));
    return 0;
}
'''
tmp = tempfile.mkdtemp(prefix="errstr-test-")
c = os.path.join(tmp, "t.c"); exe = os.path.join(tmp, "t")
open(c, "w").write(SRC)
b = subprocess.run(["gcc", "-Wall", "-Wextra", "-I" + HERE, c, "-o", exe], capture_output=True, text=True)
if b.returncode:
    print("FAIL: does not build\n" + b.stderr); sys.exit(1)
rows = [l.split("\t") for l in subprocess.run([exe], capture_output=True, text=True).stdout.splitlines()]
bad = []
for e, ours, theirs in rows:
    e = int(e)
    if e in COVERED and ours != theirs:
        bad.append("errno %d: got %r, want %r" % (e, ours, theirs))
    if e not in COVERED and ours != "Unknown error":
        bad.append("errno %d outside the table: got %r" % (e, ours))
for line in bad: print("FAIL", line)
print("FAILURES: %d" % len(bad) if bad else "all %d covered errnos match glibc" % len(COVERED))
sys.exit(1 if bad else 0)
