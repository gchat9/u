/*
 * pty.c -- the pseudo-terminal of a window, without the C library.
 *
 * The PTY pair is what openpty() makes on Linux: the master is /dev/ptmx,
 * unlocked and numbered with ioctl(), and the slave is opened by its name.
 * The child is forked, makes the slave its controlling terminal, and execs
 * the program. Its environment is tmux's, with TERM set (setenv() did that in
 * the child); the PATH search and the /bin/sh fallback of execvp() are here
 * too. Nothing here sets errno: the calls are the kernel's, which return
 * -errno, and pty_open() only says whether it worked.
 */

#define EXPORT_IMPLEMENTATIONS 1     /* the helpers of _lib/, see _sys/_.h */
#include "pty.h"

#include "../_sys/_.h"
#include "../_lib/heap.h"
#include "../_lib/env.h"

/* envp with TERM=xterm-256color: the first TERM= there is replaced, or one is
 * added last. Built in the parent, before the fork, so the child only execs;
 * the parent frees it. */
static char **child_env(char *const *envp)
{
    static const char term[] = "TERM=xterm-256color";
    size_t n = 0, i;
    if (envp) while (envp[n]) n++;
    char **e = heap_alloc((n + 2) * sizeof *e);
    if (!e) return NULL;
    int seen = 0;
    for (i = 0; i < n; i++) {
        if (!seen && memcmp(envp[i], "TERM=", 5) == 0) {
            e[i] = (char *)term;
            seen = 1;
        } else {
            e[i] = envp[i];
        }
    }
    if (!seen) e[i++] = (char *)term;
    e[i] = NULL;
    return e;
}

/* execve() of one file. It returns only when it fails: -errno. A file the
 * kernel does not run (ENOEXEC) is a script without "#!", which execvp() gives
 * to /bin/sh with the name of the file as its first argument. */
static int try_exec(const char *file, char *const *argv, char *const *envp)
{
    int r = execve(file, argv, envp);
    if (r != -ENOEXEC) return r;

    size_t n = 0;
    while (argv[n]) n++;
    char **av = heap_alloc((n + 2) * sizeof *av);
    if (!av) return -ENOMEM;
    av[0] = (char *)"/bin/sh";
    av[1] = (char *)file;
    for (size_t i = 1; i < n; i++) av[i + 1] = argv[i];
    av[n + 1] = NULL;
    return execve("/bin/sh", av, envp);
}

/* execvp(): a name with a '/' is run as it is. Any other is looked up along
 * PATH, where an empty entry is the current directory, and /bin:/usr/bin when
 * PATH is not set (as in glibc). A file that is not there, or not reachable,
 * is the next one; any other failure ends the search. Returns when nothing ran. */
static void exec_path(const char *file, char *const *argv, char *const *envp)
{
    if (strchr(file, '/')) { try_exec(file, argv, envp); return; }

    const char *path = env_get(envp, "PATH");
    if (!path) path = "/bin:/usr/bin";

    char buf[4096];
    size_t fl = strlen(file);
    for (const char *p = path; ; ) {
        size_t dl = strcspn(p, ":");
        if (dl + 1 + fl + 1 <= sizeof buf) {
            size_t n = 0;
            if (dl) { memcpy(buf, p, dl); n = dl; }
            else    buf[n++] = '.';
            buf[n++] = '/';
            memcpy(buf + n, file, fl + 1);
            int r = try_exec(buf, argv, envp);
            if (r != -ENOENT && r != -ENOTDIR && r != -EACCES) return;
        }
        if (!p[dl]) break;
        p += dl + 1;
    }
}

/* The master and the slave of a new PTY pair, with the window size set on the
 * slave. The master is opened without O_NONBLOCK and without FD_CLOEXEC; the
 * caller sets both. */
static int open_pty(int *master, int *slave, struct winsz *ws)
{
    char name[32];
    int unlock = 0;
    unsigned num;

    int m = open("/dev/ptmx", O_RDWR | O_NOCTTY, 0);
    if (m < 0) return -1;
    if (ioctl(m, TIOCSPTLCK, &unlock) < 0 || ioctl(m, TIOCGPTN, &num) < 0) {
        close(m);
        return -1;
    }
    memcpy(name, "/dev/pts/", 9);
    name[9 + utoa(num, name + 9)] = '\0';

    int s = open(name, O_RDWR | O_NOCTTY, 0);
    if (s < 0) {
        close(m);
        return -1;
    }
    ioctl(s, TIOCSWINSZ, ws);
    *master = m;
    *slave  = s;
    return 0;
}

int pty_open(Pty *pty, int rows, int cols, char *const *argv, char *const *envp)
{
    int master, slave;
    struct winsz ws = { (uint16_t)rows, (uint16_t)cols, 0, 0 };

    if (open_pty(&master, &slave, &ws) < 0) return -1;

    /* Built before the fork: the child has the copy, the parent frees its own. */
    char **env = child_env(envp);
    if (!env) {
        close(master);
        close(slave);
        return -1;
    }

    int pid = fork();
    if (pid < 0) {
        heap_free(env);
        close(master);
        close(slave);
        return -1;
    }

    if (pid == 0) {
        /* ---- child ---- */
        close(master);

        /* Become session leader and set slave as controlling terminal */
        if (setsid() < 0) exit(1);
        if (ioctl(slave, TIOCSCTTY, 0) < 0) exit(1);

        dup2(slave, STDIN_FILENO);
        dup2(slave, STDOUT_FILENO);
        dup2(slave, STDERR_FILENO);
        if (slave > STDERR_FILENO)
            close(slave);

        if (argv) {
            exec_path(argv[0], argv, env);
        } else {
            const char *shell = env_get(env, "SHELL");
            if (!shell || shell[0] == '\0')
                shell = "/bin/bash";
            char *sargv[] = { (char *)shell, NULL };
            execve(shell, sargv, env);
        }
        exit(127);
    }

    /* ---- parent ---- */
    heap_free(env);
    close(slave);

    /* Set master non-blocking so our read loop can drain without blocking.
     * Set FD_CLOEXEC so the master is not inherited by subsequently
     * exec'd children (other windows' shells).  Without this, forking a
     * new window would leave the old master open in the new child, which
     * prevents SIGHUP from reaching the old window's shell when we close
     * our copy of that master. */
    long flags = fcntl(master, F_GETFL, 0);
    fcntl(master, F_SETFL, flags | O_NONBLOCK);
    fcntl(master, F_SETFD, FD_CLOEXEC);

    pty->master = master;
    pty->child  = pid;
    return 0;
}

void pty_close(Pty *pty)
{
    if (pty->master >= 0) {
        close(pty->master);
        pty->master = -1;
    }
}

int pty_resize(Pty *pty, int rows, int cols)
{
    struct winsz ws = { (uint16_t)rows, (uint16_t)cols, 0, 0 };
    return ioctl(pty->master, TIOCSWINSZ, &ws);
}
