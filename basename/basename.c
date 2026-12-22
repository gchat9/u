#include "../_sys/_main.h"

// basename NAME [SUFFIX], -a, -s SUFFIX, -z, "--". No long options.

// Overwrites the byte after the result with the terminator, to write both at once.
static void print_base(char *path, const char *suffix, char term)
{
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/')
        n--;

    size_t start = n;
    while (start && path[start - 1] != '/')
        start--;
    if (start == n && n) // the path is "/"
        start--;

    char *base = path + start;
    n -= start;

    // A suffix is not removed if nothing would be left.
    if (suffix && *base != '/') {
        size_t s = strlen(suffix);
        if (s < n) {
            size_t i = 0;
            while (i < s && base[n - s + i] == suffix[i])
                i++;
            if (i == s)
                n -= s;
        }
    }

    base[n] = term;
    if (write_all_fd(1, base, n + 1))
        exit(1);
}

__attribute__((noreturn)) static MAIN_FRAME void main(int argc, char **argv)
{
    const char *suffix = 0;
    char term = '\n';
    int multiple = 0;
    int i = 1;

    for (; i < argc; i++) {
        char *a = argv[i];

        if (a[0] != '-' || !a[1])
            break;
        if (a[1] == '-' && !a[2]) {
            i++;
            break;
        }
        while (*++a) {
            if (*a == 'a') {
                multiple = 1;
            } else if (*a == 'z') {
                term = 0;
            } else if (*a == 's') {
                multiple = 1;
                suffix = a[1] ? a + 1 : argv[++i];
                if (!suffix) exit(1);
                break;
            } else {
                exit(1);
            }
        }
    }

    int n = argc - i;
    if (n < 1 || (!multiple && n > 2))
        exit(1);
    if (!multiple && n == 2) {
        suffix = argv[i + 1];
        argc--;
    }
    for (; i < argc; i++)
        print_base(argv[i], suffix, term);

    exit(0);
    __builtin_unreachable();
}
