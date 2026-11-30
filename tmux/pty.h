#pragma once

typedef struct {
    int   master;   /* fd to read child output / write input           */
    int   child;    /* pid of the child (a pid_t; an int on Linux)      */
} Pty;

/*
 * Open a PTY pair, fork, and exec the program: argv, or, if argv is NULL,
 * $SHELL (from envp) or /bin/bash. The child's stdin/stdout/stderr are all on
 * the slave side, which is its controlling terminal; its environment is envp,
 * with TERM set to xterm-256color. `rows` and `cols` are set on the PTY before
 * exec. A name in argv[0] without a '/' is looked up along PATH, as execvp()
 * does. Returns 0 on success, -1 on error.
 */
int pty_open(Pty *pty, int rows, int cols, char *const *argv, char *const *envp);

/* Close the master fd (does not kill the child). */
void pty_close(Pty *pty);

/* Resize the kernel PTY window-size struct. */
int pty_resize(Pty *pty, int rows, int cols);
