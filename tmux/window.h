#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "pty.h"
#include "../_lib/vt.h"

typedef struct {
    Pty       pty;
    VTParser  vt;
    bool      alive;
    bool      stuck;    /* the program took no input for a second: don't wait for it again */
    bool      pristine; /* default shell, no input yet → auto-close on switch-away */
    bool      bell;     /* rang the bell while not current; cleared when made current */
    char    **argv;   /* NULL = default shell; else exec argv (owned copy) */
} Window;

/* Answer the cursor-position request (CSI 6 n) the window's program has made
 * since it was last answered, if any.  Call it whenever the window's output
 * has been read, whether or not the window is on screen (see session.c). */
void window_answer_cpr(Window *w);

/* The memory of windows (window.c): the Window structure and its argv are
 * allocated and freed here, whichever file made them.  window_delete() frees
 * the structure and its argv, not the pty or the VT (the caller closes those). */
Window *window_new(void);
void    window_delete(Window *w);
char  **window_argv_dup(char *const *src);   /* deep copy; NULL if src is NULL */
char  **window_argv_alloc(size_t n);         /* a zeroed argv array of n entries */
char   *window_str_alloc(size_t n);          /* n zeroed bytes: one argv string */
void    window_argv_free(char **argv);
void    window_spec_free(char **spec);       /* the array only (its strings are argv's) */
