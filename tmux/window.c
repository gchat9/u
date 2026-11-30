/*
 * window.c -- the memory of a window: its Window structure and the argv it
 * runs, without the C library.  session.c (a session received from another
 * instance) and main.c (windows made here) both allocate and free them, so
 * the allocation is here, in one place that knows their sizes.  The heap is
 * the program's one (_lib/heap.c).
 */

#define EXPORT_IMPLEMENTATIONS 1     /* the helpers of _lib/, see _sys/_.h */
#include "window.h"

#include "../_sys/_.h"
#include "../_lib/heap.h"

Window *window_new(void)
{
    return heap_calloc(1, sizeof(Window));
}

char **window_argv_alloc(size_t n)
{
    return heap_calloc(n, sizeof(char *));
}

char *window_str_alloc(size_t n)
{
    return heap_calloc(1, n);
}

void window_argv_free(char **argv)
{
    if (!argv) return;
    for (int i = 0; argv[i]; i++) heap_free(argv[i]);
    heap_free(argv);
}

void window_delete(Window *w)
{
    if (!w) return;
    window_argv_free(w->argv);
    heap_free(w);
}

/* Deep-copy a NULL-terminated argv array; NULL if src is NULL or there is no
 * memory for the copy. */
char **window_argv_dup(char *const *src)
{
    if (!src) return NULL;
    size_t n = 0;
    while (src[n]) n++;
    char **dst = window_argv_alloc(n + 1);
    if (!dst) return NULL;
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(src[i]) + 1;
        dst[i] = window_str_alloc(len);
        if (!dst[i]) {                       /* free what was copied: the NULL stops it */
            window_argv_free(dst);
            return NULL;
        }
        memcpy(dst[i], src[i], len);
    }
    return dst;
}

/* The array of window specs parse_args() makes: its strings are argv's, not
 * copies, so only the array is freed. */
void window_spec_free(char **spec)
{
    heap_free(spec);
}
