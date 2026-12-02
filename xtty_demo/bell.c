/* Driver for test_bell.py: a window whose key 'b' makes a BEL, one second later. */
#include "../_sys/_main.h"          /* no C library: _start, the syscalls, str/mem helpers */
#include "../_lib/env.h"
#include "../_lib/xtty.h"

static char *const *envp;
static long pending;                            /* when the BEL is due, in ms; 0: none */

/* xterm.c reads $DISPLAY with getenv(): from the environment main() got. */
const char *getenv(const char *name) { return env_get(envp, name); }

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + (long)t.tv_nsec / 1000000;
}

static void on_input(const uint8_t *b, size_t n, void *ctx)
{
    (void)ctx;
    for (size_t i = 0; i < n; i++)
        if (b[i] == 'b') pending = now_ms() + 1000;
}

static int bell_main(void)
{
    if (xtty_open("xtty bell test")) return 1;
    xtty_write("ready\r\n", 7);
    for (;;) {
        xtty_poll(50, on_input, NULL);
        if (xtty_closed()) break;
        if (pending && now_ms() >= pending) { pending = 0; xtty_write("\a", 1); }
    }
    return 0;
}

__attribute__((noreturn, noinline)) static void main(int argc, char **argv)
{
    envp = argv + argc + 1;                     /* the environment follows argv (NULL-ended) */
    exit(bell_main());
    __builtin_unreachable();                    /* exit() is not declared noreturn in _arch/ */
}
