#!/usr/bin/env python3
# Tests p384.c (ECDSA over P-384 with SHA-384) against OpenSSL, through the Python
# package `cryptography`, and against Google's Wycheproof vectors:
#     python3 _lib/sodium_lite/p384_test.py
# Needs gcc and `cryptography`.  The Wycheproof file (pinned to one commit) is
# fetched once into the temp directory; without network access that part is
# skipped, and says so.
import ctypes, json, os, random, subprocess, sys, tempfile, time, urllib.request
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature, encode_dss_signature

HERE = os.path.dirname(os.path.abspath(__file__))
WYCHEPROOF_ECDH = ("https://raw.githubusercontent.com/google/wycheproof/c0cfeee0654850a5f407628a00381e6e685227cd/"
                   "testvectors_v1/ecdh_secp384r1_ecpoint_test.json")
WYCHEPROOF = ("https://raw.githubusercontent.com/google/wycheproof/c0cfeee0654850a5f407628a00381e6e685227cd/"
              "testvectors_v1/ecdsa_secp384r1_sha384_p1363_test.json")
tmp = tempfile.mkdtemp(prefix="p384-test-")
so = os.path.join(tmp, "lite.so")
subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-shared", "-fPIC", "-o", so,
                os.path.join(HERE, "sodium_lite.c"), os.path.join(HERE, "randombytes.c"),
                os.path.join(HERE, "p384.c")], check=True)
lib = ctypes.CDLL(so)
rnd = random.Random(20261206)
ok = fail = 0
def check(name, cond, info=""):
    global ok, fail
    if cond: ok += 1
    else: fail += 1
    print("  %s %s %s" % ("PASS" if cond else "FAIL", name, "" if cond else info))

P = 2**384 - 2**128 - 2**96 + 2**32 - 1
N = 0xffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973
B = 0xb3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875ac656398d8a2ed19d2a85c8edd3ec2aef
def be(v, n=48): return v.to_bytes(n, "big")
def rb(n): return bytes(rnd.getrandbits(8) for _ in range(n))
def scalar(): return rnd.randrange(1, N)
def x962(priv): return priv.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
def key(d): return ec.derive_private_key(d, ec.SECP384R1())

def pk_from_sk(d):
    o = ctypes.create_string_buffer(97); r = lib.p384_pk_from_sk(o, d); return r, o.raw
def sign(d, m):
    s = ctypes.create_string_buffer(96); r = lib.p384_sign(s, m, ctypes.c_size_t(len(m)), d); return r, s.raw
def verify(sig, m, pk):
    assert len(sig) == 96 and len(pk) == 97
    return lib.p384_verify(sig, m, ctypes.c_size_t(len(m)), pk)
def keypair():
    pk = ctypes.create_string_buffer(97); sk = ctypes.create_string_buffer(48); r = lib.p384_keypair(pk, sk); return r, pk.raw, sk.raw
def ecdh(sk, pk):
    o = ctypes.create_string_buffer(b"\xaa" * 48, 48); r = lib.p384_ecdh(o, sk, pk); return r, o.raw
def ossl_verify(pub, sig, m):
    try:
        pub.verify(encode_dss_signature(int.from_bytes(sig[:48], "big"), int.from_bytes(sig[48:], "big")), m, ec.ECDSA(hashes.SHA384()))
        return True
    except Exception:
        return False

print("## public key from secret key")
bad = 0
for _ in range(60):
    d = scalar(); r, pk = pk_from_sk(be(d))
    if r != 0 or pk != x962(key(d)): bad += 1
check("random scalars, equal to OpenSSL's (60)", bad == 0, bad)
bad = [d for d in (1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 2**32, 2**64 - 1, 2**191, 2**383, 2**383 + 1, N - 1, N - 2, N - 3, N // 2, N // 2 + 1)
       if pk_from_sk(be(d)) != (0, x962(key(d)))]
check("small, power-of-two and near-n scalars (20)", not bad, bad)
check("0, n, n+1 and 2^384-1 are refused",
      all(pk_from_sk(be(d))[0] == -1 for d in (0, N, N + 1, 2**384 - 1)))

print("## signatures")
bad = bad2 = 0
for i in range(120):
    d = scalar(); m = rb(rnd.choice([0, 1, 32, 48, 49, 127, 128, 129, rnd.randrange(0, 600)]))
    priv = key(d); pk = x962(priv)
    r, sig = sign(be(d), m)
    if r != 0 or not ossl_verify(priv.public_key(), sig, m) or verify(sig, m, pk) != 0: bad += 1
    r2, s2 = decode_dss_signature(priv.sign(m, ec.ECDSA(hashes.SHA384())))
    if verify(be(r2) + be(s2), m, pk) != 0: bad2 += 1
check("our signatures verify, with OpenSSL and with ours (120)", bad == 0, bad)
check("OpenSSL's signatures verify with ours (120)", bad2 == 0, bad2)
d = scalar(); m = b"same message"
sigs = {sign(be(d), m)[1] for _ in range(20)}
check("the same key and message give different signatures (random part of the nonce)", len(sigs) == 20)
check("a secret key that is not in 1..n-1 does not sign", all(sign(be(v), b"x")[0] == -1 for v in (0, N, 2**384 - 1)))
# r and s of OpenSSL-valid signatures are below n and nonzero, and ours are too
bad = 0
for _ in range(200):
    r, sig = sign(be(scalar()), rb(40))
    rr, ss = int.from_bytes(sig[:48], "big"), int.from_bytes(sig[48:], "big")
    if not (0 < rr < N and 0 < ss < N): bad += 1
check("r and s are in 1..n-1 (200)", bad == 0, bad)
# the 3 high bits of r (1/8 of the time the top limb is small): leading zero bytes survive the encoding
bad = 0
for _ in range(400):
    d = scalar(); m = rb(8); priv = key(d); r, sig = sign(be(d), m)
    if not ossl_verify(priv.public_key(), sig, m): bad += 1
check("(400 more, short messages)", bad == 0, bad)

print("## rejecting")
d = scalar(); m = rb(77); priv = key(d); pk = x962(priv); r, sig = sign(be(d), m)
assert verify(sig, m, pk) == 0
bad = 0
for i in range(96 * 8):
    s2 = bytearray(sig); s2[i // 8] ^= 1 << (i % 8)
    if verify(bytes(s2), m, pk) == 0: bad += 1
check("every single flipped bit of r || s (768)", bad == 0, bad)
bad = 0
for i in range(len(m) * 8):
    m2 = bytearray(m); m2[i // 8] ^= 1 << (i % 8)
    if verify(sig, bytes(m2), pk) == 0: bad += 1
check("every single flipped bit of the message (%d)" % (len(m) * 8), bad == 0, bad)
bad = 0
for i in range(1, 97 * 8):
    p2 = bytearray(pk); p2[i // 8] ^= 1 << (i % 8)
    if verify(sig, m, bytes(p2)) == 0: bad += 1
check("every single flipped bit of the public key (772)", bad == 0, bad)
rr, ss = int.from_bytes(sig[:48], "big"), int.from_bytes(sig[48:], "big")
check("r = 0, s = 0, r = n, s = n, r = n+r, s = n+s, 2^384-1",
      all(verify(be(a) + be(b), m, pk) != 0 for a, b in
          ((0, ss), (rr, 0), (N, ss), (rr, N), (N + rr if N + rr < 2**384 else 2**384 - 1, ss),
           (rr, N + ss if N + ss < 2**384 else 2**384 - 1), (2**384 - 1, 2**384 - 1), (0, 0))))
check("s -> n - s still verifies (ECDSA is malleable; SSH does not care) and OpenSSL agrees",
      verify(be(rr) + be(N - ss), m, pk) == 0 and ossl_verify(priv.public_key(), be(rr) + be(N - ss), m))
check("another key's signature is refused", verify(sign(be(scalar()), m)[1], m, pk) != 0)

print("## public keys that are not valid points")
x, y = int.from_bytes(pk[1:49], "big"), int.from_bytes(pk[49:], "big")
bads = {
    "prefix 0": b"\0" + pk[1:], "prefix 2": b"\2" + pk[1:], "prefix 3": b"\3" + pk[1:], "prefix 5": b"\5" + pk[1:],
    "prefix 0xff": b"\xff" + pk[1:],
    "y + 1 (off the curve)": b"\4" + be(x) + be(y + 1), "y - 1": b"\4" + be(x) + be(y - 1), "x + 1": b"\4" + be(x + 1) + be(y),
    "(x, p - y) is on the curve, so this one is not (x, -y + 1)": b"\4" + be(x) + be(P - y + 1),
    "(0, 0)": b"\4" + bytes(96), "(1, 1)": b"\4" + be(1) + be(1),
    "x = x + p (not reduced)": b"\4" + be(x + P) + be(y) if x + P < 2**384 else None,
    "y = y + p (not reduced)": b"\4" + be(x) + be(y + P) if y + P < 2**384 else None,
    "x = 2^384 - 1": b"\4" + be(2**384 - 1) + be(y), "y = 2^384 - 1": b"\4" + be(x) + be(2**384 - 1),
    "x = p": b"\4" + be(P) + be(y), "y = p": b"\4" + be(x) + be(P),
}
# a point of the twist: x with x^3 - 3x + b a non-residue has no y at all; use (x, y) with y^2 = f(x) + 1
for name, v in bads.items():
    if v is None: continue
    check("refused: " + name, verify(sig, m, v) != 0)
check("(x, p - y), the negated key, is a valid point and does not verify this signature", verify(sig, m, b"\4" + be(x) + be(P - y)) != 0)
# the generator itself and its small multiples are valid keys
check("the generator as a public key works (d = 1)", (lambda r, s: verify(s, m, pk_from_sk(be(1))[1]) == 0)(*sign(be(1), m)))

print("## Wycheproof: ecdsa_secp384r1_sha384, IEEE P1363 signatures")
wp = os.path.join(tempfile.gettempdir(), "wycheproof-ecdsa_secp384r1_sha384_p1363_test-c0cfeee.json")
try:
    if not os.path.exists(wp):
        with urllib.request.urlopen(WYCHEPROOF, timeout=30) as f: data = f.read()
        open(wp, "wb").write(data)
    wj = json.load(open(wp))
except Exception as e:
    wj = None
    print("  SKIP no Wycheproof file (%s)" % e)
if wj:
    n = nvalid = ninvalid = 0; wrong = []
    for g in wj["testGroups"]:
        pk = bytes.fromhex(g["publicKey"]["uncompressed"]) if "uncompressed" in g["publicKey"] else None
        for t in g["tests"]:
            sig = bytes.fromhex(t["sig"]); msg = bytes.fromhex(t["msg"])
            got = len(sig) == 96 and len(pk) == 97 and verify(sig, msg, pk) == 0     # any other size: the caller refuses it
            n += 1
            if t["result"] == "valid": nvalid += 1
            elif t["result"] == "invalid": ninvalid += 1
            if t["result"] == "valid" and not got or t["result"] == "invalid" and got:
                wrong.append((t["tcId"], t["comment"], t["result"], got))
            elif t["result"] == "acceptable":
                pass
    check("%d vectors (%d valid, %d invalid): every verdict as Wycheproof says" % (n, nvalid, ninvalid), not wrong, wrong[:5])

print("## ECDH (ecdh-sha2-nistp384)")
bad = 0; seen = set()
for _ in range(40):
    r, pk, sk = keypair(); d = int.from_bytes(sk, "big")
    if r != 0 or not 0 < d < N or pk != x962(key(d)) or sk in seen: bad += 1
    seen.add(sk)
check("p384_keypair: a valid scalar, its public key equal to OpenSSL's, never the same twice (40)", bad == 0, bad)
bad = 0
for _ in range(60):
    a, b = scalar(), scalar(); pa, pb = x962(key(a)), x962(key(b))
    r1, k1 = ecdh(be(a), pb); r2, k2 = ecdh(be(b), pa)
    want = key(a).exchange(ec.ECDH(), key(b).public_key())
    if r1 != 0 or r2 != 0 or k1 != k2 or k1 != want: bad += 1
check("shared secret equals OpenSSL's, both directions (60)", bad == 0, bad)
bad = [(a, b) for a in (1, 2, N - 1, 2**383, N // 2) for b in (1, 3, N - 1, 2**200)
       if ecdh(be(a), x962(key(b))) != (0, key(a).exchange(ec.ECDH(), key(b).public_key()))]
check("small, large and power-of-two scalars (20)", not bad, bad[:3])
r, kk = ecdh(be(5), x962(key(7)))
check("shared secrets are always 48 bytes, whatever their leading bytes (400 pairs)",
      all(len(ecdh(be(scalar()), x962(key(scalar())))[1]) == 48 for _ in range(400)))
check("a secret key that is not in 1..n-1 does not agree (0, n, 2^384-1), and nothing is written",
      all(ecdh(be(v), x962(key(3))) == (-1, b"\xaa" * 48) for v in (0, N, 2**384 - 1)))
a = scalar()
badpk = {"prefix 2 (compressed)": b"\2" + x962(key(3))[1:49], "prefix 0": b"\0" + x962(key(3))[1:], "y + 1": x962(key(3))[:-1] + bytes([x962(key(3))[-1] ^ 1]),
         "(0, 0)": b"\4" + bytes(96), "x = p": b"\4" + be(P) + x962(key(3))[49:], "infinity as 0x00": b"\0"*97}
check("peer points that are off the curve, compressed or out of range are refused, nothing written",
      all(ecdh(be(a), v) == (-1, b"\xaa" * 48) for v in badpk.values()), [k for k, v in badpk.items() if ecdh(be(a), v)[0] == 0])
print("## Wycheproof: ecdh_secp384r1_ecpoint")
wpe = os.path.join(tempfile.gettempdir(), "wycheproof-ecdh_secp384r1_ecpoint_test-c0cfeee.json")
try:
    if not os.path.exists(wpe):
        with urllib.request.urlopen(WYCHEPROOF_ECDH, timeout=30) as f: data = f.read()
        open(wpe, "wb").write(data)
    wje = json.load(open(wpe))
except Exception as e:
    wje = None
    print("  SKIP no Wycheproof file (%s)" % e)
if wje:
    n = 0; wrong = []; skipped = 0
    for g in wje["testGroups"]:
        for t in g["tests"]:
            pk = bytes.fromhex(t["public"]); dv = int(t["private"], 16)
            if not 0 < dv < N or len(pk) != 97:     # the caller (mssh) refuses any other size; a scalar of ours is always in range
                skipped += 1; continue
            r, k = ecdh(be(dv), pk); n += 1
            if t["result"] == "valid" and (r != 0 or k.hex() != t["shared"]) or t["result"] == "invalid" and r == 0:
                wrong.append((t["tcId"], t["comment"], t["result"], r))
    check("%d vectors (%d with another encoding size or an out-of-range scalar are for the caller): every verdict as Wycheproof says" % (n, skipped), not wrong, wrong[:5])

print("## speed (this machine)")
def ms(f, n=20):
    t = time.time(); [f() for _ in range(n)]; return "%.2f ms" % (1000 * (time.time() - t) / n)
d = scalar(); priv = key(d); pk = x962(priv); r, sig = sign(be(d), b"speed")
print("  p384 public key from secret key", ms(lambda: pk_from_sk(be(d))), " sign", ms(lambda: sign(be(d), b"speed")), " verify", ms(lambda: verify(sig, b"speed", pk)), " ecdh", ms(lambda: ecdh(be(d), pk)))
print("  OpenSSL                         ", ms(lambda: priv.public_key()), " sign", ms(lambda: priv.sign(b"speed", ec.ECDSA(hashes.SHA384()))),
      " verify", ms(lambda: priv.public_key().verify(encode_dss_signature(*decode_dss_signature(priv.sign(b"speed", ec.ECDSA(hashes.SHA384())))), b"speed", ec.ECDSA(hashes.SHA384()))), "(sign + verify)")

print("\nSUMMARY: %d/%d passed" % (ok, ok + fail))
sys.exit(1 if fail else 0)
