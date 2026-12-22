#include "../_sys/_main.h"

#define BUFSZ 4096

// -n N, -c N (N may end in k, K, M or G: powers of 1024), -N, -q, -v, "--".
// Negative counts ("all but the last N") and long options are not supported.

static void out(const char *s, size_t n)
{
    if (write_all_fd(1, s, n))
        exit(1);
}

static void warn(const char *what, const char *name)
{
    write(2, what, strlen(what));
    write(2, name, strlen(name));
    write(2, "'\n", 2);
}

static uint64_t parse_count(const char *s)
{
    uint64_t v = 0;
    unsigned shift = 0;

    if (!s) exit(1);
    if (*s == '+') s++;
    if (!isdigit(*s)) exit(1);
    for (; isdigit(*s); s++) // saturates; no 64-bit division on 32-bit targets
        v = v > (UINT64_MAX - 9) / 10 ? UINT64_MAX : v * 10 + (*s - '0');
    if (*s == 'k' || *s == 'K') shift = 10;
    else if (*s == 'M') shift = 20;
    else if (*s == 'G') shift = 30;
    if (shift) s++;
    if (*s) exit(1);
    return v > UINT64_MAX >> shift ? UINT64_MAX : v << shift;
}

// Returns non-zero on a read error.
static int head_fd(int fd, uint64_t count, int bytes)
{
    char buf[BUFSZ];

    while (count) {
        size_t want = sizeof(buf);
        if (bytes && count < want)
            want = count;

        long n = read(fd, buf, want);
        if (n <= 0) return n < 0;

        long use = n;
        if (bytes) {
            count -= n;
        } else {
            for (use = 0; use < n; )
                if (buf[use++] == '\n' && !--count)
                    break;
        }
        out(buf, use);
        // POSIX: leave a seekable input just past what was printed, so that
        // "(head -n1; cat) < file" loses nothing. Fails harmlessly on pipes.
        if (use < n)
            lseek(fd, use - n, SEEK_CUR);
    }
    return 0;
}

__attribute__((noreturn)) static MAIN_FRAME void main(int argc, char **argv)
{
    uint64_t count = 10;
    int bytes = 0, headers = 0, options = 1, nfiles = 0, status = 0;
    const char *gap = ""; // no empty line before the first header

    // File names are compacted to the front of argv[] as options are parsed.
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];

        if (!options || a[0] != '-' || !a[1]) {
            argv[nfiles++] = a;
        } else if (a[1] == '-' && !a[2]) {
            options = 0;
        } else if (isdigit(a[1])) {
            count = parse_count(a + 1);
            bytes = 0;
        } else {
            while (*++a) {
                if (*a == 'q') {
                    headers = -1;
                } else if (*a == 'v') {
                    headers = 1;
                } else if (*a == 'n' || *a == 'c') {
                    bytes = *a == 'c';
                    count = parse_count(a[1] ? a + 1 : argv[++i]);
                    break;
                } else {
                    exit(1);
                }
            }
        }
    }

    if (!nfiles)
        argv[nfiles++] = "-";
    if (!headers && nfiles > 1)
        headers = 1;

    for (int i = 0; i < nfiles; i++) {
        const char *name = argv[i];
        int fd = 0;

        if (name[0] == '-' && !name[1]) {
            name = "standard input";
        } else {
            fd = open(name, O_RDONLY | O_LARGEFILE, 0);
            if (fd < 0) {
                warn("head: cannot open '", name);
                status = 1;
                continue;
            }
        }

        if (headers > 0) {
            out(gap, strlen(gap));
            out("==> ", 4);
            out(name, strlen(name));
            out(" <==\n", 5);
            gap = "\n";
        }

        if (head_fd(fd, count, bytes)) {
            warn("head: error reading '", name);
            status = 1;
        }
        if (fd) close(fd);
    }

    exit(status);
    __builtin_unreachable();
}
