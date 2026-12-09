/*
 * mssh_conf.h — compile-time options of the SSH client (mssh.c), which both
 * mssh/ and xmssh/ are built from.
 *
 * This is the one place to configure them: edit the value below, and see what
 * is not default with "git diff".  After a change run "make -C mssh" (and
 * "make -C xmssh", if you use that): the header is a dependency of the build,
 * so what it changes is rebuilt, and nothing else needs doing.
 */
#pragma once

/* ================================================================== */
/* Algorithms                                                           */
/* ================================================================== */

/* Which public-key algorithms the client has.  They are used for all three
 * of the key exchange (the session key), the server's host key and the
 * user's own key (the identity), and the choice is one for the three:
 *
 *   MSSH_ALGS_25519  curve25519-sha256 (the session key), ssh-ed25519 (the
 *                    host key and the identity, ~/.ssh/id_ed25519); this is
 *                    what the client was before it had the 384-bit curve.
 *                    The P-384 code is not in the program.
 *
 *   MSSH_ALGS_P384   ecdh-sha2-nistp384, ecdsa-sha2-nistp384 (~/.ssh/id_ecdsa,
 *                    which must be a 384-bit key) with SHA-384: nothing of
 *                    the 255-bit curve.  A server that has no such key
 *                    exchange or host key (OpenSSH's defaults have them; some
 *                    other servers have only curve25519 and ed25519) cannot be
 *                    connected to, and the client says so.
 *                    The Ed25519 code is not in the program.
 *
 *   MSSH_ALGS_BOTH   both; the 384-bit curve is what is offered first for the
 *                    session key, the host key and the identity, and the
 *                    255-bit one is for a server that has no such key
 *                    exchange or host key, or an identity (a host key that
 *                    known_hosts has an entry of for the host comes first,
 *                    not to ask again about another one).  The default.
 */
#define MSSH_ALGS_25519 1
#define MSSH_ALGS_P384  2
#define MSSH_ALGS_BOTH  3

#define MSSH_ALGS MSSH_ALGS_BOTH

/* ------------------------------------------------------------------ */
/* What follows is derived from the choice above; nothing to edit.      */
/* ------------------------------------------------------------------ */

#if MSSH_ALGS != MSSH_ALGS_25519 && MSSH_ALGS != MSSH_ALGS_P384 && MSSH_ALGS != MSSH_ALGS_BOTH
#error "mssh_conf.h: MSSH_ALGS must be MSSH_ALGS_25519, MSSH_ALGS_P384 or MSSH_ALGS_BOTH"
#endif

/* 1 or 0, usable both in #if and in plain C, where a condition on them is
 * known when compiling: the code of the family left out is not generated. */
#define MSSH_HAVE_P384  (MSSH_ALGS == MSSH_ALGS_P384  || MSSH_ALGS == MSSH_ALGS_BOTH)
#define MSSH_HAVE_25519 (MSSH_ALGS == MSSH_ALGS_25519 || MSSH_ALGS == MSSH_ALGS_BOTH)
