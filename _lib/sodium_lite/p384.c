/*
 * p384.c -- ECDSA over NIST P-384 with SHA-384, small and portable; see p384.h.
 * Plain C99 with 32- and 64-bit integers only (no 128-bit types, no assembly),
 * like sodium_lite.c, so it builds the same on every architecture here.
 *
 *   Numbers are 12 limbs of 32 bits, least significant first.  The field (p)
 *   and the group order (n) share one Montgomery multiplication, and its
 *   constants (-1/m mod 2^32, R and R^2 mod m) are worked out when a call
 *   starts, from m alone: the only tables are the five numbers of the curve.
 *   Points are projective, added with the complete formulas of Renes, Costello
 *   and Batina (2015, algorithm 4, for a = -3), which have no special cases:
 *   the same code adds, doubles and handles the point at infinity, so the
 *   scalar multiplication is a plain Montgomery ladder over all 384 bits, with
 *   masks and no branch or index that depends on the scalar.  No precomputed
 *   tables: a signature takes about the time of an Ed25519 verification here.
 *   About 2.5 KB of stack at the deepest (p384_verify, in pmul, in padd).
 *
 * Nonce: k is SHA-512(counter || d || SHA-384(m) || 32 random bytes) reduced
 * mod n, so it depends on the secret key and the message even if the random
 * bytes are bad (as in EdDSA) and is also unpredictable if they are good; the
 * 512 bits make the bias of the reduction 2^-128.
 *
 * ECDH (RFC 5656, ecdh-sha2-nistp384) is the same ladder on the peer's point,
 * which is checked to be on the curve; the secret is its x coordinate.
 *
 * What is not done: a signature is not verified after it is made, so a fault in
 * the arithmetic (a flipped bit) is not caught; and there is no protection
 * against power analysis beyond the absence of secret-dependent branches and
 * memory indexes.
 *
 * tests: p384_test.py, against OpenSSL and the Wycheproof vectors.
 */
#define EXPORT_IMPLEMENTATIONS 1      /* the helpers of _lib/mem.h, as sodium_lite.c */
#include "../../_sys/_.h"
#include "sodium.h"
#include "p384.h"

typedef uint8_t  u8;
typedef uint32_t u32;
typedef uint64_t u64;

#define L 12                           /* limbs of a number: 384 bits */
typedef u32 fe[L];

static const fe P  = { 0xffffffff, 0x00000000, 0x00000000, 0xffffffff, 0xfffffffe, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };
static const fe N  = { 0xccc52973, 0xecec196a, 0x48b0a77a, 0x581a0db2, 0xf4372ddf, 0xc7634d81, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };
static const fe CB = { 0xd3ec2aef, 0x2a85c8ed, 0x8a2ed19d, 0xc656398d, 0x5013875a, 0x0314088f, 0xfe814112, 0x181d9c6e, 0xe3f82d19, 0x988e056b, 0xe23ee7e4, 0xb3312fa7 };
static const fe GX = { 0x72760ab7, 0x3a545e38, 0xbf55296c, 0x5502f25d, 0x82542a38, 0x59f741e0, 0x8ba79b98, 0x6e1d3b62, 0xf320ad74, 0x8eb1c71e, 0xbe8b0537, 0xaa87ca22 };
static const fe GY = { 0x90ea0e5f, 0x7a431d7c, 0x1d7e819d, 0x0a60b1ce, 0xb5f0b8c0, 0xe9da3113, 0x289a147c, 0xf8f41dbd, 0x9292dc29, 0x5d9e98bf, 0x96262c6f, 0x3617de4a };
static const fe ONE = { 1 };

/* ── numbers ────────────────────────────────────────────────────────────── */

static u32 ld32be(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void st32be(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static void ld(u32 *r, const u8 *b) { for (int i = 0; i < L; i++) r[i] = ld32be(b + 4 * (L - 1 - i)); }
static void st(u8 *b, const u32 *r) { for (int i = 0; i < L; i++) st32be(b + 4 * (L - 1 - i), r[i]); }

static u32 add_(u32 *r, const u32 *a, const u32 *b) {       /* r = a + b; the carry */
    u64 c = 0;
    for (int i = 0; i < L; i++) { c += (u64)a[i] + b[i]; r[i] = (u32)c; c >>= 32; }
    return (u32)c;
}
static u32 sub_(u32 *r, const u32 *a, const u32 *b) {       /* r = a - b; the borrow */
    u32 bw = 0;
    for (int i = 0; i < L; i++) { u64 x = (u64)a[i] - b[i] - bw; r[i] = (u32)x; bw = (u32)(x >> 63); }
    return bw;
}
static void sel(u32 *r, const u32 *a, u32 mask) {           /* r = a if mask is all ones */
    for (int i = 0; i < L; i++) r[i] ^= (r[i] ^ a[i]) & mask;
}
static u32 zero(const u32 *a) {                             /* 1 if a is 0 */
    u32 o = 0;
    for (int i = 0; i < L; i++) o |= a[i];
    return ((o | (0u - o)) >> 31) ^ 1;
}
static int lt(const u32 *a, const u32 *b) { fe t; return (int)sub_(t, a, b); }   /* a < b */

/* ── arithmetic modulo m (the field or the group order), in Montgomery form ── */

typedef struct { fe m, r2, one; u32 n0; } mod;              /* one: R mod m, R = 2^384 */

/* t, which is below 2m with the carry hi as its 385th bit, to below m */
static void red(const u32 *m, u32 *t, u32 hi) {
    fe d; u32 bw = sub_(d, t, m);
    sel(t, d, 0u - (hi | (bw ^ 1)));
}
static void madd(const mod *M, u32 *r, const u32 *a, const u32 *b) { u32 c = add_(r, a, b); red(M->m, r, c); }
static void msub(const mod *M, u32 *r, const u32 *a, const u32 *b) {
    fe t; u32 bw = sub_(r, a, b);
    add_(t, r, M->m); sel(r, t, 0u - bw);
}
/* r = a*b/R mod m (the word-by-word form of the Montgomery product) */
static void mmul(const mod *M, u32 *r, const u32 *a, const u32 *b) {
    u32 t[L + 2] = { 0 };
    for (int i = 0; i < L; i++) {
        u64 c = 0; u32 q;
        for (int j = 0; j < L; j++) { c += (u64)a[j] * b[i] + t[j]; t[j] = (u32)c; c >>= 32; }
        c += t[L]; t[L] = (u32)c; t[L + 1] = (u32)(c >> 32);
        q = t[0] * M->n0;
        c = ((u64)q * M->m[0] + t[0]) >> 32;
        for (int j = 1; j < L; j++) { c += (u64)q * M->m[j] + t[j]; t[j - 1] = (u32)c; c >>= 32; }
        c += t[L]; t[L - 1] = (u32)c; t[L] = t[L + 1] + (u32)(c >> 32);
    }
    red(M->m, t, t[L]);
    for (int i = 0; i < L; i++) r[i] = t[i];
}
static void tomont(const mod *M, u32 *r, const u32 *a)   { mmul(M, r, a, M->r2); }
static void frommont(const mod *M, u32 *r, const u32 *a) { mmul(M, r, a, ONE); }

/* r = a^(m-2) = 1/a for a prime m; 0 for 0.  The exponent is public. */
static void minv(const mod *M, u32 *r, const u32 *a) {
    fe e, t;
    memcpy(e, M->m, sizeof e); e[0] -= 2;
    memcpy(t, M->one, sizeof t);
    for (int i = 383; i >= 0; i--) {
        mmul(M, t, t, t);
        if ((e[i >> 5] >> (i & 31)) & 1) mmul(M, t, t, a);
    }
    memcpy(r, t, sizeof t);
}

/* The constants, from m.  m is odd and above 2^383, so R mod m is 2^384 - m. */
static void modinit(mod *M, const u32 *m) {
    u32 x = m[0], c = 1;
    memcpy(M->m, m, sizeof M->m);
    for (int i = 0; i < 4; i++) x *= 2 - m[0] * x;          /* 1/m[0] mod 2^32: 3 bits right, then 6, 12, 24, 48 */
    M->n0 = 0 - x;
    for (int i = 0; i < L; i++) { u64 t = (u64)(u32)~m[i] + c; M->one[i] = (u32)t; c = (u32)(t >> 32); }
    memcpy(M->r2, M->one, sizeof M->r2);
    for (int i = 0; i < 384; i++) madd(M, M->r2, M->r2, M->r2);     /* R * 2^384 = R^2 */
}

/* r = the 512 bits d (big-endian) mod m, which is a bit at a time: no division */
static void red512(const mod *M, u32 *r, const u8 d[64]) {
    fe bit = { 0 };
    memset(r, 0, sizeof(fe));
    for (int i = 0; i < 512; i++) {
        bit[0] = (d[i >> 3] >> (7 - (i & 7))) & 1;
        madd(M, r, r, r);
        madd(M, r, r, bit);
    }
}

/* ── the curve y^2 = x^3 - 3x + b ───────────────────────────────────────── */

typedef struct { fe x, y, z; } pt;                          /* projective, Montgomery form */
typedef struct { mod p, n; fe b; pt g; } ctx;

static void ctxinit(ctx *C) {
    modinit(&C->p, P); modinit(&C->n, N);
    tomont(&C->p, C->b, CB);
    tomont(&C->p, C->g.x, GX); tomont(&C->p, C->g.y, GY);
    memcpy(C->g.z, C->p.one, sizeof(fe));
}

/* r = p + q, for any two points, equal or not, infinity included (RCB 2015, alg. 4) */
static void padd(const ctx *C, pt *r, const pt *p, const pt *q) {
    const mod *M = &C->p; const u32 *b = C->b;
    fe t0, t1, t2, t3, t4, x3, y3, z3;
    mmul(M, t0, p->x, q->x);   mmul(M, t1, p->y, q->y);   mmul(M, t2, p->z, q->z);
    madd(M, t3, p->x, p->y);   madd(M, t4, q->x, q->y);   mmul(M, t3, t3, t4);
    madd(M, t4, t0, t1);       msub(M, t3, t3, t4);       madd(M, t4, p->y, p->z);
    madd(M, x3, q->y, q->z);   mmul(M, t4, t4, x3);       madd(M, x3, t1, t2);
    msub(M, t4, t4, x3);       madd(M, x3, p->x, p->z);   madd(M, y3, q->x, q->z);
    mmul(M, x3, x3, y3);       madd(M, y3, t0, t2);       msub(M, y3, x3, y3);
    mmul(M, z3, b, t2);        msub(M, x3, y3, z3);       madd(M, z3, x3, x3);
    madd(M, x3, x3, z3);       msub(M, z3, t1, x3);       madd(M, x3, t1, x3);
    mmul(M, y3, b, y3);        madd(M, t1, t2, t2);       madd(M, t2, t1, t2);
    msub(M, y3, y3, t2);       msub(M, y3, y3, t0);       madd(M, t1, y3, y3);
    madd(M, y3, t1, y3);       madd(M, t1, t0, t0);       madd(M, t0, t1, t0);
    msub(M, t0, t0, t2);       mmul(M, t1, t4, y3);       mmul(M, t2, t0, y3);
    mmul(M, y3, x3, z3);       madd(M, y3, y3, t2);       mmul(M, x3, t3, x3);
    msub(M, x3, x3, t1);       mmul(M, z3, t4, z3);       mmul(M, t1, t3, t0);
    madd(M, z3, z3, t1);
    memcpy(r->x, x3, sizeof x3); memcpy(r->y, y3, sizeof y3); memcpy(r->z, z3, sizeof z3);
}

static void pswap(pt *a, pt *b, u32 bit) {
    u32 mask = 0u - bit, *x = (u32 *)a, *y = (u32 *)b;                 /* a pt is 3 * L words */
    for (int i = 0; i < 3 * L; i++) { u32 t = (x[i] ^ y[i]) & mask; x[i] ^= t; y[i] ^= t; }
}

/* r = k*p for a scalar k < 2^384 (plain, not Montgomery): the ladder over all
 * 384 bits, whatever k is. */
static void pmul(const ctx *C, pt *r, const u32 *k, const pt *p) {
    pt a, b;
    memset(&a, 0, sizeof a); memcpy(a.y, C->p.one, sizeof(fe));      /* infinity: 0 : 1 : 0 */
    b = *p;
    for (int i = 383; i >= 0; i--) {
        u32 bit = (k[i >> 5] >> (i & 31)) & 1;
        pswap(&a, &b, bit);
        padd(C, &b, &a, &b);
        padd(C, &a, &a, &a);
        pswap(&a, &b, bit);
    }
    *r = a;
    memset(&b, 0, sizeof b);
}

/* x (and y, if not NULL) of p, plain; 0 if p is the point at infinity */
static int paff(const ctx *C, u32 *x, u32 *y, const pt *p) {
    fe zi, t;
    minv(&C->p, zi, p->z);
    mmul(&C->p, t, p->x, zi); frommont(&C->p, x, t);
    if (y) { mmul(&C->p, t, p->y, zi); frommont(&C->p, y, t); }
    return !zero(p->z);
}

/* ── ECDSA ──────────────────────────────────────────────────────────────── */

/* the scalar d in 1..n-1, from bytes; 0 if it is not */
static int getsk(u32 *d, const u8 sk[48]) {
    ld(d, sk);
    return !zero(d) && lt(d, N);
}

int p384_pk_from_sk(u8 pk[P384_PK_BYTES], const u8 sk[P384_SK_BYTES]) {
    ctx C; pt q; fe d, x, y;
    int ok = getsk(d, sk);
    if (!ok) return -1;
    ctxinit(&C);
    pmul(&C, &q, d, &C.g);
    paff(&C, x, y, &q);
    pk[0] = 4; st(pk + 1, x); st(pk + 49, y);
    sodium_memzero(d, sizeof d); sodium_memzero(&q, sizeof q);
    return 0;
}

int p384_sign(u8 sig[P384_SIG_BYTES], const u8 *m, size_t mlen, const u8 sk[P384_SK_BYTES]) {
    ctx C; pt q; fe d, e, k, r, s, t, ki;
    u8 buf[1 + 48 + 48 + 32], dg[64];
    int ret = -1;
    if (!getsk(d, sk)) return -1;
    ctxinit(&C);
    sodium_lite_sha384(buf + 49, m, mlen);                  /* the hash, where the nonce wants it */
    ld(e, buf + 49); red(C.n.m, e, 0);                      /* below 2^384 < 2n */
    memcpy(buf + 1, sk, 48);
    randombytes_buf(buf + 97, 32);
    tomont(&C.n, e, e); tomont(&C.n, d, d);
    for (int ctr = 0; ctr < 16 && ret; ctr++) {             /* a second round is a 2^-380 event */
        buf[0] = (u8)ctr;
        crypto_hash_sha512(dg, buf, sizeof buf);
        red512(&C.n, k, dg);
        if (zero(k)) continue;
        pmul(&C, &q, k, &C.g);
        paff(&C, r, NULL, &q);
        red(C.n.m, r, 0);                                   /* x < p < 2n */
        if (zero(r)) continue;
        tomont(&C.n, r, r); tomont(&C.n, k, k);
        mmul(&C.n, t, r, d); madd(&C.n, t, t, e);           /* e + r*d */
        minv(&C.n, ki, k);
        mmul(&C.n, s, ki, t);
        frommont(&C.n, s, s); frommont(&C.n, r, r);
        if (zero(s)) continue;
        st(sig, r); st(sig + 48, s);
        ret = 0;
    }
    sodium_memzero(d, sizeof d); sodium_memzero(k, sizeof k); sodium_memzero(ki, sizeof ki);
    sodium_memzero(t, sizeof t); sodium_memzero(buf, sizeof buf); sodium_memzero(dg, sizeof dg);
    sodium_memzero(&q, sizeof q);
    return ret;
}

/* The public key pk as a point q (projective, Montgomery form): 0, or -1 if it
 * is not 0x04 || x || y of a point on the curve.  The group has prime order, so
 * a point on the curve is in it: there is no subgroup to check. */
static int loadpk(const ctx *C, pt *q, const u8 pk[P384_PK_BYTES]) {
    fe x, y, t, w, e;
    if (pk[0] != 4) return -1;
    ld(x, pk + 1); ld(y, pk + 49);
    if (!lt(x, P) || !lt(y, P)) return -1;
    tomont(&C->p, q->x, x); tomont(&C->p, q->y, y); memcpy(q->z, C->p.one, sizeof q->z);
    /* y^2 = x^3 - 3x + b */
    mmul(&C->p, t, q->y, q->y);
    mmul(&C->p, w, q->x, q->x); mmul(&C->p, w, w, q->x);
    madd(&C->p, e, q->x, q->x); madd(&C->p, e, e, q->x);
    msub(&C->p, w, w, e);       madd(&C->p, w, w, C->b);
    sub_(e, t, w);
    return zero(e) ? 0 : -1;
}

int p384_verify(const u8 sig[P384_SIG_BYTES], const u8 *m, size_t mlen, const u8 pk[P384_PK_BYTES]) {
    ctx C; pt q, a, b; fe r, s, e, w, u1, u2, x, t;
    u8 h[48];
    ld(r, sig); ld(s, sig + 48);
    if (zero(r) || zero(s) || !lt(r, N) || !lt(s, N)) return -1;
    ctxinit(&C);
    if (loadpk(&C, &q, pk) != 0) return -1;
    sodium_lite_sha384(h, m, mlen);
    ld(e, h); red(C.n.m, e, 0);
    tomont(&C.n, e, e); tomont(&C.n, r, r); tomont(&C.n, s, s);
    minv(&C.n, w, s);                                       /* 1/s */
    mmul(&C.n, u1, e, w); frommont(&C.n, u1, u1);           /* e/s */
    mmul(&C.n, u2, r, w); frommont(&C.n, u2, u2);           /* r/s */
    pmul(&C, &a, u1, &C.g);
    pmul(&C, &b, u2, &q);
    padd(&C, &a, &a, &b);
    if (!paff(&C, x, NULL, &a)) return -1;                  /* infinity */
    red(C.n.m, x, 0);
    frommont(&C.n, r, r);
    sub_(t, x, r);
    return zero(t) ? 0 : -1;
}

/* ── ECDH ───────────────────────────────────────────────────────────────── */

/* A fresh key pair: d is 64 random bytes mod n, redrawn if 0 (a 2^-384 event),
 * so the bias is 2^-128 and no draw is rejected for being large. */
int p384_keypair(u8 pk[P384_PK_BYTES], u8 sk[P384_SK_BYTES]) {
    ctx C; fe d; u8 raw[64]; int r;
    ctxinit(&C);
    do { randombytes_buf(raw, sizeof raw); red512(&C.n, d, raw); } while (zero(d));
    st(sk, d);
    r = p384_pk_from_sk(pk, sk);
    sodium_memzero(d, sizeof d); sodium_memzero(raw, sizeof raw);
    return r;
}

int p384_ecdh(u8 shared[P384_SK_BYTES], const u8 sk[P384_SK_BYTES], const u8 pk[P384_PK_BYTES]) {
    ctx C; pt q, r; fe d, x;
    int ret = -1;
    if (!getsk(d, sk)) return -1;
    ctxinit(&C);
    if (loadpk(&C, &q, pk) == 0) {
        pmul(&C, &r, d, &q);
        if (paff(&C, x, NULL, &r)) { st(shared, x); ret = 0; }     /* not infinity: never, for 0 < d < n */
    }
    sodium_memzero(d, sizeof d); sodium_memzero(&r, sizeof r); sodium_memzero(x, sizeof x);
    return ret;
}
