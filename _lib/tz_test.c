/*
 * tz_test.c -- drives _lib/tz.h for tz_test.py: argv[1] is the TZif file to read
 * (in place of /etc/localtime), argv[2] is "warm" or "cold".  Reads Unix times
 * (ascending), one a line, from stdin, and writes for each the offset and the
 * next change that the clock of tmux (status.c) would be holding: "warm" calls
 * tz_update() only when the time has reached the last next, as tmux does; "cold"
 * on every line.  Freestanding, as the programs that use tz.h are.
 */
#define EXPORT__START 1
#define EXPORT_IMPLEMENTATIONS 1
#include "../_sys/_.h"
static const char *tz_path;
#define TZ_PATH tz_path
#include "tz.h"

static char *put(char *o, uint32_t v, int neg)      /* 32-bit divisions only */
{
    char d[12]; int n = 0;
    if (neg) { *o++ = '-'; v = -v; }
    do d[n++] = (char)('0' + v % 10), v /= 10; while (v);
    while (n) *o++ = d[--n];
    return o;
}

/* noinline: _start (i386 especially) calls main() with no frame of its own;
 * inlined, main's locals would go over argv and envp (see main.c). */
__attribute__((noreturn, noinline)) static void main(int argc, char **argv)
{
    static char in[1 << 22], out[1 << 16];
    long len = 0, r;
    int cold = argc > 2 && argv[2][0] == 'c';
    int32_t off = 0;
    uint32_t next = 0;
    if (argc < 2) exit(2);
    tz_path = argv[1];
    while ((r = read(STDIN_FILENO, in + len, sizeof in - len)) > 0) len += r;
    if (r < 0 || len == (long)sizeof in) exit(2);
    const char *p = in, *end = p + len;
    char *o = out;
    while (p < end) {
        uint32_t t = 0; int any = 0;
        while (p < end && *p >= '0' && *p <= '9') { t = t * 10 + (*p++ - '0'); any = 1; }
        while (p < end && *p != '\n') p++;
        if (p < end) p++;
        if (!any) continue;
        if (cold || t >= next) tz_update(t, &off, &next);
        o = put(o, (uint32_t)off, off < 0); *o++ = ' '; o = put(o, next, 0); *o++ = '\n';
        if (o > out + sizeof out - 64) { write(STDOUT_FILENO, out, o - out); o = out; }
    }
    write(STDOUT_FILENO, out, o - out);
    exit(0);
    __builtin_unreachable();
}
