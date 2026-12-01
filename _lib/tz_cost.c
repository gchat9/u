/*
 * tz_cost.c -- the probe of tz_cost.py: runs tz_update() on the file argv[1] at the
 * time argv[2], and prints "<stack> <off> <next>": how many bytes of stack it used
 * (the return address of the call included), found by painting the stack below the
 * caller first.  Freestanding, built as the programs that use tz.h are.
 * (probe_call is the one place the code of tz_update() is, for nm to size.)
 */
#define EXPORT__START 1
#define EXPORT_IMPLEMENTATIONS 1
#include "../_sys/_.h"
static const char *tz_path;
#define TZ_PATH tz_path
#include "tz.h"

__attribute__((noinline)) static void probe_call(uint32_t now, int32_t *off, uint32_t *next)
{
    tz_update(now, off, next);
    __asm__ volatile("" ::: "memory");
}

static char *put(char *o, uint32_t v, int neg)
{
    char d[12]; int n = 0;
    if (neg) { *o++ = '-'; v = -v; }
    do d[n++] = (char)('0' + v % 10), v /= 10; while (v);
    while (n) *o++ = d[--n];
    return o;
}

__attribute__((noinline)) static long measure(uint32_t now, int32_t *off, uint32_t *next)
{
    enum { DEPTH = 4096 };
    unsigned char *sp, *q;
#if defined(__x86_64__)
    __asm__ volatile("mov %%rsp,%0" : "=r"(sp));
#elif defined(__i386__)
    __asm__ volatile("mov %%esp,%0" : "=r"(sp));
#else
#error "x86 only (the stack pointer is read in asm)"
#endif
    for (q = sp - DEPTH; q < sp; q++) *(volatile unsigned char *)q = 0xA5;
    probe_call(now, off, next);
    for (q = sp - DEPTH; q < sp && *(volatile unsigned char *)q == 0xA5; q++) ;
    return sp - q;
}

/* noinline: see main.c (_start calls main() with no frame of its own) */
__attribute__((noreturn, noinline)) static void main(int argc, char **argv)
{
    char o[48], *p = o;
    int32_t off = 0;
    uint32_t next = 0, now = 0;
    long d;
    if (argc < 3) exit(2);
    tz_path = argv[1];
    for (const char *s = argv[2]; *s; s++) now = now * 10 + (uint32_t)(*s - '0');
    d = measure(now, &off, &next);
    p = put(o, (uint32_t)d, 0); *p++ = ' ';
    p = put(p, (uint32_t)off, off < 0); *p++ = ' ';
    p = put(p, next, 0); *p++ = '\n';
    write(STDOUT_FILENO, o, p - o);
    exit(0);
    __builtin_unreachable();
}
