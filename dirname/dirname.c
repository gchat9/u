#include "../_sys/_main.h"

// dirname [-z] [--] NAME...

__attribute__((noreturn)) static MAIN_FRAME void main(int argc, char **argv)
{
    char term = '\n';
    int options = 1, names = 0;

    for (int i = 1; i < argc; i++) {
        char *a = argv[i];

        if (!options || a[0] != '-' || !a[1]) {
            argv[names++] = a;
        } else if (a[1] == '-' && !a[2]) {
            options = 0;
        } else {
            while (*++a) {
                if (*a != 'z') exit(1);
                term = 0;
            }
        }
    }
    if (!names)
        exit(1);

    for (int i = 0; i < names; i++) {
        char *p = argv[i];
        size_t n = strlen(p);

        while (n > 1 && p[n - 1] == '/') // trailing slashes
            n--;
        while (n && p[n - 1] != '/')     // the last component
            n--;
        while (n > 1 && p[n - 1] == '/') // the slashes before it
            n--;

        char dot[2] = { '.', term };
        if (n) {
            p[n] = term;
            n++;
        } else {
            p = dot;
            n = 2;
        }
        if (write_all_fd(1, p, n))
            exit(1);
    }

    exit(0);
    __builtin_unreachable();
}
