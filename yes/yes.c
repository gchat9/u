#include "../_sys/_main.h"

#define BUFSZ 4096

__attribute__((noreturn)) static MAIN_FRAME void main(int argc, char **argv)
{
    char buf[BUFSZ];
    const char *s = "y\n";
    size_t len = 2;
    int first = 1;

    // Only a leading "--" is dropped (GNU yes drops the first one anywhere).
    if (argc > 1 && !strcmp(argv[1], "--"))
        first = 2;

    if (first < argc) {
        // The kernel lays the argument strings out back to back, so they are
        // joined in place: each NUL becomes a space, the last one a newline.
        char *end = argv[argc - 1] + strlen(argv[argc - 1]);
        for (char *p = argv[first]; p < end; p++)
            if (!*p) *p = ' ';
        *end = '\n';
        s = argv[first];
        len = (size_t)(end + 1 - argv[first]);
    }

    // Fill the buffer with whole copies, to make fewer system calls. A line
    // too long for two copies is written straight from where it is.
    if (len <= sizeof(buf) / 2) {
        size_t n = 0;
        do {
            memcpy(buf + n, s, len);
            n += len;
        } while (n + len <= sizeof(buf));
        s = buf;
        len = n;
    }

    while (!write_all_fd(1, s, len))
        ;
    exit(1);
    __builtin_unreachable();
}
