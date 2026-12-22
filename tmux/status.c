#define EXPORT_IMPLEMENTATIONS 1     /* the helpers of _lib/, see _sys/_.h */
#include "status.h"
#include "config.h"
#include "fmt.h"

#include "../_sys/_.h"
#include "../_lib/tz.h"

#ifdef X11_BACKEND
#include "x11_backend.h"
#endif

/* ================================================================== */
/* Process name                                                         */
/* ================================================================== */

/* The name of the process, from its comm: the first line of it, as far as buf
 * has room (buflen is at least 2); "?" if there is none. */
static void proc_name(int pid, char *buf, size_t buflen)
{
    char path[32];
    long n = -1;
    if (pid > 0) {
        int fd;
        join(path, sizeof path, "/proc/", DEC(pid), "/comm");
        fd = open(path, O_RDONLY, 0);
        if (fd >= 0) { n = read(fd, buf, buflen - 1); close(fd); }
    }
    if (n <= 0) n = (long)join(buf, buflen, "?");
    buf[n] = '\0';
    buf[strcspn(buf, "\n")] = '\0';
}

/* ================================================================== */
/* Public API                                                           */
/* ================================================================== */

/* Milliseconds until just after the next whole minute: the clock changes then.
 * The +100ms fudge ensures we land just past the boundary. */
long ms_to_next_minute(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    long into = (long)(ts.tv_sec % 60) * 1000L + ts.tv_nsec / 1000000L;   /* 0..59999 */
    return 60000L - into + 100L;
}

void status_layout(StatusEmit emit, void *ctx, int cols, int active,
                   int child_pids[], bool wins_exist[], bool wins_alive[],
                   bool marked[])
{
    /* ---- hostname (cached - won't change during a session) ----
     * The kernel's own name for the host, which is what gethostname() reads. */
    static char hostname[64] = "";
    if (hostname[0] == '\0') {
        int fd = open("/proc/sys/kernel/hostname", O_RDONLY, 0);
        long n = fd >= 0 ? read(fd, hostname, sizeof hostname - 1) : -1;
        if (fd >= 0) close(fd);
        if (n <= 0) strlcpy(hostname, "localhost", sizeof hostname);
        else hostname[n] = '\0';
        hostname[strcspn(hostname, "\n")] = '\0';
        hostname[strcspn(hostname, ".")] = '\0';
    }

    /* ---- clock: HH:MM only, local time per /etc/localtime ----
     * The offset is read (_lib/tz.h) when the time reaches the next change of it.
     * The day is 128 * 675 seconds, so the seconds into it come from 32-bit
     * divisions: no 64-bit divide, which the ARM and i386 builds do not link
     * (no libgcc). */
    static int32_t  tz_off;
    static uint32_t tz_next;                  /* 0: not read yet */
    struct timespec now;
    char clock_str[6];
    clock_gettime(CLOCK_REALTIME, &now);
    if ((uint64_t)now.tv_sec >= tz_next) tz_update(now.tv_sec, &tz_off, &tz_next);
    long utc = now.tv_sec + tz_off;
    int  sod = (int)(utc - ((utc >> 7) / 675) * 86400);       /* 0..86399 */
    clock_str[0] = (char)('0' + sod / 36000);
    clock_str[1] = (char)('0' + sod / 3600 % 10);
    clock_str[2] = ':';
    clock_str[3] = (char)('0' + sod / 60 % 60 / 10);
    clock_str[4] = (char)('0' + sod / 60 % 10);
    clock_str[5] = '\0';

    /* ---- tab labels ---- */
    char tab_text[MAX_WINDOWS][24];
    int  tab_w   [MAX_WINDOWS];

    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!wins_exist[i]) { tab_text[i][0]='\0'; tab_w[i]=0; continue; }
        char pname[16] = "";
        if (wins_alive[i])
            proc_name(child_pids[i], pname, sizeof(pname));
        else
            join(pname, sizeof pname, "dead");
        if (strlen(pname) > 10) pname[10] = '\0';
        tab_w[i] = (int)join(tab_text[i], sizeof tab_text[i], DEC(i + 1), ":", pname);
    }

    int host_w  = (int)strlen(hostname) + 2;
    int clock_w = (int)strlen(clock_str) + 2;

    /* Left: hostname */
    emit(ctx, " ", 1, STATUS_LEFT_COLOR);
    emit(ctx, hostname, (int)strlen(hostname), STATUS_LEFT_COLOR);
    int printed = host_w - 1;  /* no trailing space on hostname */

    /* Window tabs: separator space is always bar-bg; only the label
     * itself gets the tab highlight colour. */
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!wins_exist[i]) continue;
        emit(ctx, " ", 1, STATUS_BAR_COLOR);        /* unhighlighted gap */
        Style st = (i == active) ? WINDOW_STATUS_CURRENT_COLOR :
                   marked[i]     ? WINDOW_STATUS_ACTIVITY_COLOR :
                   !wins_alive[i] ? WINDOW_STATUS_DEAD_COLOR :
                                    WINDOW_STATUS_COLOR;
        emit(ctx, tab_text[i], tab_w[i], st);
        printed += tab_w[i] + 1;                    /* label + separator */
    }

    /* One space after the last tab before the padding region */
    emit(ctx, " ", 1, STATUS_BAR_COLOR);
    printed += 1;

    /* Padding, in chunks -- may be wider than any single fixed buffer */
    int pad = cols - printed - clock_w;
    static const char spaces[64] =
        "                                                                ";
    while (pad > 0) {
        int chunk = pad < (int)sizeof spaces ? pad : (int)sizeof spaces;
        emit(ctx, spaces, chunk, STATUS_BAR_COLOR);
        pad -= chunk;
    }

    /* Right: clock */
    emit(ctx, " ", 1, STATUS_RIGHT_COLOR);
    emit(ctx, clock_str, (int)strlen(clock_str), STATUS_RIGHT_COLOR);
    emit(ctx, " ", 1, STATUS_RIGHT_COLOR);
}

/* Cell emit: the text goes into a row of cells, in the style given.  Only
 * printable ASCII is kept; any other byte (a label is a program's own name,
 * which it chooses) shows as '?', so it can never reach the terminal as a
 * control sequence, and one byte is one column as the layout counts it. */
typedef struct { Cell *row; int cols, x; } CellFill;

int status_put(Cell *row, int cols, int x, const char *s, int n, Style st)
{
    for (int i = 0; i < n && x < cols; i++, x++) {
        unsigned char ch = (unsigned char)s[i];
        Cell *c = &row[x];
        memset(c, 0, sizeof *c);          /* flags 0: colours are explicit */
        c->ch = (ch >= 0x20 && ch < 0x7f) ? ch : '?';
        c->fg = st.fg;
        c->bg = st.bg;
    }
    return x;
}

static void cell_emit(void *ctx, const char *s, int n, Style st)
{
    CellFill *f = ctx;
    f->x = status_put(f->row, f->cols, f->x, s, n, st);
}

void status_cells(Cell *row, int cols, int active,
                  int child_pids[], bool wins_exist[], bool wins_alive[],
                  bool marked[])
{
    CellFill f = { row, cols, 0 };
    status_layout(cell_emit, &f, cols, active, child_pids, wins_exist, wins_alive, marked);
    for (; f.x < cols; f.x++) {           /* a layout that came out short */
        memset(&row[f.x], 0, sizeof row[f.x]);
        row[f.x].ch = ' ';
        row[f.x].fg = STATUS_BAR_FG;
        row[f.x].bg = STATUS_BAR_BG;
    }
}

#ifdef X11_BACKEND
void status_draw(int rows, int cols, int active,
                 int child_pids[], bool wins_exist[], bool wins_alive[],
                 bool marked[])
{
    x11_backend_status(rows - 1, cols, active, child_pids, wins_exist, wins_alive, marked);
}
#endif
