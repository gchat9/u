/* Shows what xtty is for: a "terminal program" in a window, with no pty and no
 * terminal emulator around it.  Prints a few lines and logs, as hex lines, the
 * input it gets (keys, mouse reports, pastes, query replies) to the file named
 * by -l; "size RxC" when the window is resized.
 *
 *   xtty_demo [-m] [-l logfile]      -m: ask for mouse reports (?1000, ?1006)
 */
#include "../_sys/_main.h"          /* no C library: _start, the syscalls, str/mem helpers */
#include "../_lib/env.h"
#include "../_lib/xtty.h"

static char *const *envp;
static int logfd = -1;

/* xterm.c reads $DISPLAY with getenv(): from the environment main() got. */
const char *getenv(const char *name) { return env_get(envp, name); }

static void on_input(const uint8_t *b, size_t n, void *ctx)
{
    (void)ctx;
    if (logfd < 0) return;
    char line[2 * 64 + 1];                      /* xtty hands over at most 64 bytes at a time... */
    while (n) {                                 /* ...but a paste or a reply may be more */
        size_t k = n < 64 ? n : 64;
        for (size_t i = 0; i < k; i++) {
            line[2 * i]     = "0123456789abcdef"[b[i] >> 4];
            line[2 * i + 1] = "0123456789abcdef"[b[i] & 15];
        }
        write_all_fd(logfd, line, 2 * k);
        b += k; n -= k;
    }
    write_all_fd(logfd, "\n", 1);
}

/* "size RxC\n" to the log. */
static void log_size(void)
{
    int r, c; char s[48]; size_t n = 0;
    if (logfd < 0) return;
    xtty_size(&r, &c);
    memcpy(s, "size ", 5); n = 5;
    n += utoa((unsigned long)r, s + n); s[n++] = 'x';
    n += utoa((unsigned long)c, s + n); s[n++] = '\n';
    write_all_fd(logfd, s, n);
}

static void draw(void)
{
    int rows, cols; char s[96]; size_t n = 0;
    xtty_size(&rows, &cols);
#define PUT(lit) (memcpy(s + n, lit, sizeof lit - 1), n += sizeof lit - 1)
    PUT("\033[H\033[2Jxtty demo ");
    n += utoa((unsigned long)cols, s + n); s[n++] = 'x';
    n += utoa((unsigned long)rows, s + n);
    PUT("\r\nfoo bar-baz  qux\r\nsecond line here\r\n");
    xtty_write(s, n);
}

static int demo_main(int argc, char **argv)
{
    int mouse = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-m")) mouse = 1;
        else if (!strcmp(argv[i], "-l") && i + 1 < argc)
            logfd = (int)open(argv[++i], O_WRONLY | O_CREAT | O_TRUNC, 0644);
    }
    if (xtty_open("xtty demo")) {
        write_all_fd(2, "xtty_demo: cannot open the window\n", 34);
        return 1;
    }
    log_size();                                 /* the start size, as the resizes are logged */
    xtty_write("\033[?2004h", 8);                       /* bracketed paste */
    if (mouse) xtty_write("\033[?1000h\033[?1006h", 16);
    draw();
    xtty_write("\033[6n", 4);                           /* where is the cursor? (cursor position report) */
    while (!xtty_closed()) {
        xtty_poll(1000, on_input, NULL);
        if (xtty_resized()) { log_size(); draw(); }
    }
    xtty_close();
    return 0;
}

/* noinline: _start is naked and calls main(); inlined there, main's locals
 * would be placed over argv and envp (see _arch/x86_64.h). */
__attribute__((noreturn, noinline)) static void main(int argc, char **argv)
{
    envp = argv + argc + 1;                     /* the environment follows argv (NULL-ended) */
    exit(demo_main(argc, argv));
    __builtin_unreachable();                    /* exit() is not declared noreturn in _arch/ */
}
