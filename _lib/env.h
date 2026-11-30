#ifndef _LIB_ENV_H
#define _LIB_ENV_H

/*
 * env_get(envp, name) -- the value of name in an environment, which is an array
 * of "NAME=value" strings ending in NULL, as main() is given it; NULL if there is
 * none.  The first one counts, as getenv() has it.
 */

#include <stddef.h>
#include "str.h"
#include "mem.h"

static inline const char *env_get(char *const *envp, const char *name);

#ifdef EXPORT_IMPLEMENTATIONS

static inline const char *env_get(char *const *envp, const char *name)
{
    size_t n = strlen(name);
    for (; envp && *envp; envp++)
        if (memcmp(*envp, name, n) == 0 && (*envp)[n] == '=')
            return *envp + n + 1;
    return NULL;
}

#endif
#endif
