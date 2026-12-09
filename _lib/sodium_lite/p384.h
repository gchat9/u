#pragma once
/*
 * p384.h -- ECDSA over NIST P-384 with SHA-384, as SSH's ecdsa-sha2-nistp384
 * uses it (RFC 5656, FIPS 186-5); implemented by p384.c.  Not in libsodium:
 * the client takes it for the host keys, identities and key exchange that
 * OpenSSH now prefers.  Needs sodium.h for SHA-384 and the random bytes.
 *
 * Keys and signatures are plain big-endian byte strings:
 *   secret key  48 bytes, the scalar d, 0 < d < n
 *   public key  97 bytes, 0x04 || x || y: the SEC1 uncompressed point, which
 *               is also what SSH sends as Q
 *   signature   96 bytes, r || s, 48 bytes each (SSH sends them as two mpints)
 * The message is hashed here (SHA-384); callers pass the message itself.
 */
#include <stddef.h>
#include <stdint.h>

#define P384_SK_BYTES  48
#define P384_PK_BYTES  97
#define P384_SIG_BYTES 96

/* pk = d*G; -1 if sk is not in 1..n-1 */
int p384_pk_from_sk(uint8_t pk[P384_PK_BYTES], const uint8_t sk[P384_SK_BYTES]);

/* Signs m; 0, or -1 if sk is not in 1..n-1.  The nonce is a hash of the key,
 * the message and 32 random bytes, so it is neither repeated nor predictable
 * even if the random bytes are bad. */
int p384_sign(uint8_t sig[P384_SIG_BYTES], const uint8_t *m, size_t mlen,
              const uint8_t sk[P384_SK_BYTES]);

/* 0 if sig is a valid signature of m under pk, else -1.  pk must be a point on
 * the curve (checked), and r and s must be in 1..n-1. */
int p384_verify(const uint8_t sig[P384_SIG_BYTES], const uint8_t *m, size_t mlen,
                const uint8_t pk[P384_PK_BYTES]);

/* A fresh ECDH key pair (the ephemeral key of ecdh-sha2-nistp384): sk uniformly
 * random in 1..n-1 from randombytes_buf(), pk = sk*G.  0, or -1 if it cannot be made. */
int p384_keypair(uint8_t pk[P384_PK_BYTES], uint8_t sk[P384_SK_BYTES]);

/* ECDH: shared = x coordinate of sk*pk, 48 bytes big-endian (what SSH makes an
 * mpint of, RFC 5656 §4).  -1, and shared is not written, if sk is not in
 * 1..n-1 or pk is not 0x04 || x || y of a point on the curve (compressed points
 * are not accepted, as by OpenSSH). */
int p384_ecdh(uint8_t shared[P384_SK_BYTES], const uint8_t sk[P384_SK_BYTES], const uint8_t pk[P384_PK_BYTES]);
