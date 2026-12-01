#ifndef _LIB_TZ_H
#define _LIB_TZ_H

/*
 * tz_update(now, &off, &next) -- the local time of /etc/localtime (a TZif file,
 * normally a symlink into /usr/share/zoneinfo) at the Unix time now (to 2106):
 *   off   seconds east of UTC in force at now;
 *   next  Unix time of the next change of it (TZ_NEVER: none).
 * The local time is now + off until now >= next; then call this again.
 *
 * Only the last line of the file is read: the POSIX rule that zic ends every file
 * with, "EET-2EEST,M3.5.0/3,M10.5.0/4", in "fat" and "slim" files alike.  The
 * header, the tables and the abbreviations are not looked at.  Nothing is kept (no
 * cache, no allocation): TZ_BUF bytes of stack for the line, and no 64-bit
 * arithmetic (no libgcc on the 32-bit targets).
 *
 * Understood: the zones of the EU (CET, EET, WET, Azores' <-01>) and of the US, and
 * those of the same shape: "name[+-]h", or with DST "nameM.w.d[/h]" rules, DST an
 * hour ahead ("Mm.w.d" is the only form zic writes; February is not allowed in
 * it).  TZ_FULL adds minutes (":mm", offsets and rule times) and an explicit DST
 * offset: India, Newfoundland, Adelaide, Lord Howe.  Without it such a zone has its
 * standard time, to the hour.  A rule line longer than TZ_BUF - 2 (Chatham) and a
 * missing or short file are UTC.  Seconds and leap seconds are never read.
 *
 * What the line cannot say: it is the rule for after the table, so a change of
 * rule that is still to come is not seen until it has come (none in the EU or the
 * US at the time of writing), and the zones whose DST is a table to the 2080s
 * (Morocco's Ramadan, Palestine) are wrong.
 *
 * Include after _sys/_.h, with EXPORT_IMPLEMENTATIONS where the body is wanted.
 */

#include <stdint.h>

#define TZ_NEVER 0xffffffffu

static void tz_update(uint32_t now, int32_t *off, uint32_t *next);

#ifdef EXPORT_IMPLEMENTATIONS

#ifndef TZ_PATH
#define TZ_PATH "/etc/localtime"        /* (the test overrides it) */
#endif
#ifndef TZ_BUF
#define TZ_BUF 32                       /* '\n', the rule (up to 30), '\n' */
#endif

static int tz_num(const char **p)       /* the next number (skipping what is not one) */
{
    unsigned v = 0;
    while (**p && (unsigned)(**p - '0') > 9) ++*p;
    while ((unsigned)(**p - '0') <= 9) v = v * 10 + (unsigned)(*(*p)++ - '0');
    return (int)v;
}

static int tz_hm(const char **p)        /* [+-]h[:mm], in seconds, as written */
{
    int neg = **p == '-', v = tz_num(p) * 3600;
#ifdef TZ_FULL
    if (**p == ':') v += tz_num(p) * 60;
#endif
    return neg ? -v : v;
}

static const char *tz_name(const char *p)       /* letters, or <...> */
{
    if (*p == '<') { while (*p && *p++ != '>') ; }
    else while ((unsigned)((*p | 32) - 'a') < 26) p++;
    return p;
}

/* The day (since 1970-01-01) of the first of month m of year y; m = 13 is the
 * January of y + 1.  H. Hinnant's days_from_civil, with the era folded in. */
static int tz_day(int y, int m)
{
    y -= m <= 2;
    return 365 * y + y / 4 - y / 100 + y / 400 + (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 - 719468;
}

/* p: "std[dst[off],Mm.w.d[/time],Mm.w.d[/time]]", as the end of the file has it. */
static void tz_rule(const char *p, uint32_t now, int32_t *off, uint32_t *next)
{
    int std, dst, from, k, y = 1970 + (int)(now / 31556952u);    /* (out by one at most) */
    uint32_t soon = TZ_NEVER;

    p = tz_name(p);
    *off = from = std = -tz_hm(&p);             /* POSIX counts west */
    if (!*p) return;                            /* no DST */
    p = tz_name(p);
    dst = std + 3600;
    if (*p != ',') {
#ifdef TZ_FULL
        dst = -tz_hm(&p);
#else
        return;
#endif
    }
    /* The changes alternate, so what is in force now is what the next one changes
     * from.  Two a year, the first to DST: those of the year before and after this
     * one as well as of this one (the year is out by one in its first and last day). */
    for (k = 0; k < 2; k++, from = dst) {
        int m = tz_num(&p), w = tz_num(&p), d = tz_num(&p), s = 7200, yr;
        if (*p == '/') { p++; s = tz_hm(&p); }
        for (yr = y - 1; yr <= y + 1; yr++) {
            int first = tz_day(yr, m);
            int day = first + (d - (first + 4) % 7 + 7) % 7 + 7 * (w - 1);   /* 1970-01-01: Thursday */
            uint32_t t;
            if (day >= tz_day(yr, m + 1)) day -= 7;                          /* week 5: the last */
            t = (uint32_t)day * 86400u + (uint32_t)(s - from);               /* told in the time that ends */
            if (t > now && t < soon) { soon = t; *off = from; }
        }
    }
    *next = soon;
}

static void tz_update(uint32_t now, int32_t *off, uint32_t *next)
{
    char b[TZ_BUF], *p;
    int fd;

    *off = 0;
    *next = TZ_NEVER;
    b[TZ_BUF - 1] = 0;
    fd = open(TZ_PATH, O_RDONLY, 0);
    /* The last line: after the last but one '\n' of the last TZ_BUF bytes.  (A
     * failed open() is a bad fd for lseek(), and the line stays empty.) */
    if (lseek(fd, -TZ_BUF, SEEK_END) >= 0) read(fd, b, TZ_BUF);
    close(fd);
    if (b[TZ_BUF - 1] != '\n') return;
    b[TZ_BUF - 1] = '\0';
    for (p = b + TZ_BUF - 1; p > b && p[-1] != '\n'; p--) ;
    if (p > b) tz_rule(p, now, off, next);
}

#endif
#endif
