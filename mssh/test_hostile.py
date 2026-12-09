#!/usr/bin/env python3
# Tests mssh against a scripted SSH server and against its trust decisions:
#     python3 mssh/test_hostile.py [--keepalive] [path/to/mssh]
#                                   (default path: ./mssh next to this file)
#
# Which algorithms the binary has is a compile-time choice (mssh_conf.h, which is read from
# beside this file): the 255-bit ones, the 384-bit ones or both.  The scenarios that need
# a family the build does not have are reported as SKIP, and the host key, the identity and
# the known_hosts that the others use are of the family there is; some more scenarios check
# that a build with one family has nothing of the other.  So all three builds are tested
# with this one script, each from its own mssh/ (or with the same mssh_conf.h as the binary).
# --keepalive also runs the keepalive scenarios, which wait out the real 150 s and
# 180 s timers: about seven minutes, so they are not part of the default run.
#
# The server (in a thread of this process) speaks real SSH-2 -- curve25519-sha256,
# ssh-ed25519, chacha20-poly1305@openssh.com, publickey auth of any key -- so that
# the packets it sends have valid MACs and mssh gets far enough to reach the code
# under test. Each scenario then does one hostile thing. Needs the Python package
# `cryptography`. Nothing is installed system-wide; everything lives in a temp dir.
import base64, fcntl, os, pty, re, select, shutil, signal, socket, struct, subprocess, sys, tempfile
import termios, threading, time
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature, encode_dss_signature
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms
from cryptography.hazmat.primitives.poly1305 import Poly1305
from cryptography.hazmat.primitives import hashes

HERE = os.path.dirname(os.path.abspath(__file__))
FLAGS = {a for a in sys.argv[1:] if a.startswith("--")}
_ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
MSSH = _ARGS[0] if _ARGS else os.path.join(HERE, "mssh")
def _algs():
    m = re.search(r"^#define\s+MSSH_ALGS\s+MSSH_ALGS_(25519|P384|BOTH)\b", open(os.path.join(HERE, "mssh_conf.h")).read(), re.M)
    if not m: sys.exit("mssh_conf.h: no MSSH_ALGS_25519, _P384 or _BOTH in the #define of MSSH_ALGS")
    return m.group(1)
ALGS = _algs(); HAVE_P384 = ALGS in ("P384", "BOTH"); HAVE_25519 = ALGS in ("25519", "BOTH")
HK_TAG = "ssh-ed25519" if HAVE_25519 else "ecdsa-sha2-nistp384"      # the host key type of the default server
SERVER_VER = b"SSH-2.0-mssh_test_server"

# ── wire helpers ────────────────────────────────────────────────────────────

def s_(b):  return struct.pack(">I", len(b)) + b
def u32(v): return struct.pack(">I", v)
def mpint(b):
    while len(b) > 1 and b[0] == 0: b = b[1:]
    if b[0] & 0x80: b = b"\0" + b
    return s_(b)
def sha256(*parts):
    h = hashes.Hash(hashes.SHA256())
    for p in parts: h.update(p)
    return h.finalize()
def sha384(*parts):
    h = hashes.Hash(hashes.SHA384())
    for p in parts: h.update(p)
    return h.finalize()
def derive(K, H, letter, sid, need, hf=None):
    hf = hf or sha256
    out = hf(K, H, letter, sid)
    while len(out) < need: out += hf(K, H, out)
    return out[:need]
def chacha(key, nonce8, ic, data):
    n16 = struct.pack("<I", ic & 0xffffffff) + struct.pack("<I", ic >> 32) + nonce8
    return Cipher(algorithms.ChaCha20(key, n16), None).encryptor().update(data)
def pub_raw(priv): return priv.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
def hostkey_blob(pk):
    if isinstance(pk, EcdsaHost): return pk.blob()
    return s_(b"ssh-ed25519") + s_(pub_raw(pk))

class EcdsaHost:
    """An ecdsa-sha2-nistp* host key (RFC 5656); the flaws are for the scenarios that want one."""
    def __init__(self, curve=ec.SECP384R1(), nm=b"nistp384", h=hashes.SHA384(), flaw=None, signer=None):
        self.k = ec.generate_private_key(curve); self.nm = nm; self.h = h; self.flaw = flaw
        self.tag = b"ecdsa-sha2-" + nm
        self.signer = signer or self.k
    def q(self):
        q = self.k.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
        if self.flaw == "off_curve": q = q[:-1] + bytes([q[-1] ^ 1])
        return q
    def blob(self):
        b = s_(self.tag) + s_(self.nm) + s_(self.q())
        return b + b"\0\0\0\0" if self.flaw == "trailing_key" else b
    def sign(self, H):
        r, s = decode_dss_signature(self.signer.sign(H, ec.ECDSA(self.h)))
        n = (r.bit_length() + 7) // 8
        be = lambda v: v.to_bytes((v.bit_length() + 7) // 8, "big")
        if self.flaw == "s_zero": return mpint(be(r)) + s_(b"")
        d = mpint(be(r)) + mpint(be(s))
        return d + b"\0\0\0\0" if self.flaw == "trailing_sig" else d
P384_KEX, C25519_KEX = "ecdh-sha2-nistp384", "curve25519-sha256"
BOTH_KEX = (P384_KEX, C25519_KEX)
def kexinit(kex=BOTH_KEX, hostkeys=("ecdsa-sha2-nistp384", "ssh-ed25519")):
    nl = lambda *n: s_(",".join(n).encode())
    return (bytes([20]) + os.urandom(16) + nl(*kex) + nl(*hostkeys)
            + nl("chacha20-poly1305@openssh.com") * 2 + nl("hmac-sha2-256") * 2
            + nl("none") * 2 + nl() * 2 + b"\0" + u32(0))

class Conn:
    def __init__(self, sock):
        self.s = sock; self.buf = b""
        self.send_seq = self.recv_seq = 0
        self.send_key = self.recv_key = None
        self.strict = False; self.sid = None; self.client_ver = b""
    def send(self, b): self.s.sendall(b)
    def read(self, n):
        while len(self.buf) < n:
            d = self.s.recv(65536)
            if not d: raise EOFError
            self.buf += d
        r, self.buf = self.buf[:n], self.buf[n:]
        return r
    def send_pkt(self, payload):
        pad = 8 - ((1 + len(payload)) % 8)
        if pad < 4: pad += 8
        body = bytes([pad]) + payload + os.urandom(pad)
        if self.send_key is None:
            self.send(u32(len(body)) + body)
        else:
            self.send_raw_enc(len(body), body)
            return
        self.send_seq = (self.send_seq + 1) & 0xffffffff
    def send_raw_enc(self, plen, body, mac_ok=True):
        k = self.send_key; nonce = struct.pack(">Q", self.send_seq)
        enc_len = chacha(k[32:], nonce, 0, u32(plen))
        enc_body = chacha(k[:32], nonce, 1, body)
        pk = Poly1305(chacha(k[:32], nonce, 0, bytes(64))[:32]); pk.update(enc_len + enc_body)
        self.send(enc_len + enc_body + (pk.finalize() if mac_ok else bytes(16)))
        self.send_seq = (self.send_seq + 1) & 0xffffffff
    def recv_pkt(self):
        if self.recv_key is None:
            pl = struct.unpack(">I", self.read(4))[0]
            body = self.read(pl)
            self.recv_seq = (self.recv_seq + 1) & 0xffffffff
            return body[1:pl - body[0]]
        k = self.recv_key; nonce = struct.pack(">Q", self.recv_seq)
        enc_len = self.read(4)
        pl = struct.unpack(">I", chacha(k[32:], nonce, 0, enc_len))[0]
        enc_body = self.read(pl); tag = self.read(16)
        pk = Poly1305(chacha(k[:32], nonce, 0, bytes(64))[:32]); pk.update(enc_len + enc_body)
        pk.finalize()                                   # raises InvalidSignature on a bad MAC
        body = chacha(k[:32], nonce, 1, enc_body)
        self.recv_seq = (self.recv_seq + 1) & 0xffffffff
        return body[1:pl - body[0]]

# ── the server's side of the protocol ───────────────────────────────────────

SEEN = {}                                  # the client's KEXINIT, by port, for the scenarios that look at it
def kex_names(kexinit_payload):
    """kex_algorithms of a KEXINIT: after the type and the cookie."""
    n = struct.unpack(">I", kexinit_payload[17:21])[0]
    return kexinit_payload[21:21 + n].decode().split(",")

def kex_server(alg, Qc, qflaw=None):
    """The server's half of the key exchange `alg`: (Q_S as sent, K as bytes for the mpint, the hash).
    qflaw makes Q_S wrong in one way, for the scenarios that want that."""
    if alg == P384_KEX:
        eph = ec.generate_private_key(ec.SECP384R1())
        Qs = eph.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
        K = eph.exchange(ec.ECDH(), ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP384R1(), Qc))
        flawed = {"offcurve": Qs[:-1] + bytes([Qs[-1] ^ 1]), "compressed": bytes([2 + (Qs[-1] & 1)]) + Qs[1:49],
                  "short": Qs[:-1], "long": Qs + b"\0", "x25519_size": os.urandom(32), "infinity": b"\0",
                  "zero": b"\4" + bytes(96), "prefix": b"\2" + Qs[1:]}
        return flawed.get(qflaw, Qs), K, sha384
    eph = X25519PrivateKey.generate(); Qs = pub_raw(eph)
    K = eph.exchange(X25519PublicKey.from_public_bytes(Qc))
    return {"long": Qs + b"\0", "short": Qs[:-1], "p384_size": os.urandom(97), "zero": bytes(32)}.get(qflaw, Qs), K, sha256

def handshake(c, hk, strict_on=True, before_kexinit=None, in_kex=None, sig_tag=None,
              kexinit_override=None, kex=BOTH_KEX, qflaw=None):
    """The server's side of the first key exchange; kex: the key exchanges it has, in its order
    (the one used is the first of the client's that is among them, as RFC 4253 says)."""
    sig_tag = sig_tag or getattr(hk, "tag", b"ssh-ed25519")
    cli = c.recv_pkt()
    SEEN["kexinit"] = cli
    c.strict = strict_on and b"kex-strict-c-v00@openssh.com" in cli
    srv = kexinit_override if kexinit_override is not None else kexinit(
        tuple(kex) + (("kex-strict-s-v00@openssh.com",) if c.strict else ()))
    if before_kexinit: c.send_pkt(before_kexinit)
    c.send_pkt(srv)
    alg = next((a for a in kex_names(cli) if a in kex), None) if kexinit_override is None else P384_KEX
    SEEN["kex"] = alg
    if alg is None: raise RuntimeError("no kex in common")
    ecdh = c.recv_pkt()
    if ecdh[0] != 30: raise RuntimeError("expected KEX_ECDH_INIT")
    Qc = ecdh[5:5 + struct.unpack(">I", ecdh[1:5])[0]]
    SEEN["Qc_len"] = len(Qc); SEEN["Qc"] = Qc
    Qs, Kraw, hf = kex_server(alg, Qc, qflaw)
    K = mpint(Kraw)
    hkb = hostkey_blob(hk)
    H = hf(s_(c.client_ver), s_(SERVER_VER), s_(cli), s_(srv), s_(hkb), s_(Qc), s_(Qs), K)
    if in_kex: c.send_pkt(in_kex)
    c.send_pkt(bytes([31]) + s_(hkb) + s_(Qs) + s_(s_(sig_tag) + s_(hk.sign(H))))
    c.send_pkt(bytes([21]))
    if c.strict: c.send_seq = 0
    c.sid = H
    c2s = derive(K, H, b"C", H, 64, hf); s2c = derive(K, H, b"D", H, 64, hf)
    if c.recv_pkt()[0] != 21: raise RuntimeError("expected NEWKEYS")
    c.recv_key = c2s
    if c.strict: c.recv_seq = 0
    c.send_key = s2c

def rekey(c, signer, srv_kexinit=None, kex=BOTH_KEX):
    """Server-initiated re-key: the host key advertised is the one that signs."""
    srv = srv_kexinit or kexinit(kex)
    c.send_pkt(srv)
    cli = c.recv_pkt()
    while cli[0] == 96: cli = c.recv_pkt()  # mssh's EOF, when its stdin has ended, can come first
    SEEN["rekey_kexinit"] = cli
    alg = next(a for a in kex_names(cli) if a in kex)
    ecdh = c.recv_pkt(); assert ecdh[0] == 30
    Qc = ecdh[5:5 + struct.unpack(">I", ecdh[1:5])[0]]
    Qs, Kraw, hf = kex_server(alg, Qc)
    K = mpint(Kraw)
    hkb = hostkey_blob(signer)
    H = hf(s_(c.client_ver), s_(SERVER_VER), s_(cli), s_(srv), s_(hkb), s_(Qc), s_(Qs), K)
    c.send_pkt(bytes([31]) + s_(hkb) + s_(Qs) + s_(s_(getattr(signer, "tag", b"ssh-ed25519")) + s_(signer.sign(H))))
    c.send_pkt(bytes([21]))
    if c.strict: c.send_seq = 0
    c2s = derive(K, H, b"C", c.sid, 64, hf); s2c = derive(K, H, b"D", c.sid, 64, hf)
    if c.recv_pkt()[0] != 21: raise RuntimeError("expected NEWKEYS")
    c.recv_key = c2s
    if c.strict: c.recv_seq = 0
    c.send_key = s2c

def get_s(b):
    n = struct.unpack(">I", b[:4])[0]; return b[4:4 + n], b[4 + n:]

AUTH_TRIED = []                                  # the key types of the probes the userauth below got, in order
def user_auth(alg, blob, pub, reject_others=False):
    """A userauth that checks what the client signs, as sshd does: the probe has this key, and the
    signature, over the session id and the request, verifies.  pub is the cryptography public key.
    reject_others: another key in a probe is answered with a failure, and the client may try again."""
    def auth(c):
        while True:
            m = c.recv_pkt(); assert m[0] == 50
            _, r = get_s(m[1:]); _, r = get_s(r); _, r = get_s(r); flag, r = r[0], r[1:]
            a, r = get_s(r); b, r = get_s(r)
            AUTH_TRIED.append(a)
            if reject_others and (a, b) != (alg, blob):
                c.send_pkt(bytes([51]) + s_(b"publickey") + b"\0"); continue
            break
        assert flag == 0 and a == alg and b == blob, "probe"
        c.send_pkt(bytes([60]) + s_(a) + s_(b))
        m = c.recv_pkt(); assert m[0] == 50
        _, r = get_s(m[1:]); _, r = get_s(r); _, r = get_s(r); flag, r = r[0], r[1:]
        a, r = get_s(r); b, r = get_s(r); sig, r = get_s(r)
        assert flag == 1 and a == alg and b == blob and r == b"", "request"
        signed = s_(c.sid) + m[:len(m) - 4 - len(sig)]
        name, data = get_s(sig); data, rest = get_s(data)
        assert name == alg and rest == b"", "signature framing"
        try:
            if alg == b"ssh-ed25519": pub.verify(data, signed)
            else:
                rr, d2 = get_s(data); ss, d2 = get_s(d2); assert d2 == b""
                for v in (rr, ss): assert not (v[:1] == b"\0" and len(v) > 1 and v[1] < 0x80) and not (v[:1] and v[0] >= 0x80), "mpint form"
                pub.verify(encode_dss_signature(int.from_bytes(rr, "big"), int.from_bytes(ss, "big")), signed, ec.ECDSA(hashes.SHA384()))
        except AssertionError: raise
        except Exception:
            c.send_pkt(bytes([51]) + s_(b"publickey") + b"\0"); raise RuntimeError("bad user signature")
        c.send_pkt(bytes([52]))
    return auth

def serve_session(c, auth=None):
    """After the handshake: userauth, one session channel, exec.  Returns the channel id."""
    assert c.recv_pkt()[0] == 5
    c.send_pkt(bytes([6]) + s_(b"ssh-userauth"))
    if auth: auth(c)
    else:
        assert c.recv_pkt()[0] == 50
        c.send_pkt(bytes([60]) + s_(b"ssh-ed25519") + s_(b"x"))
        assert c.recv_pkt()[0] == 50
        c.send_pkt(bytes([52]))
    m = c.recv_pkt(); assert m[0] == 90
    sender = struct.unpack(">I", m[5 + struct.unpack(">I", m[1:5])[0]:][:4])[0]
    c.send_pkt(bytes([91]) + u32(sender) + u32(0) + u32(1 << 20) + u32(32768))
    while True:
        m = c.recv_pkt()
        if m[0] != 98: continue
        tl = struct.unpack(">I", m[5:9])[0]; typ = m[9:9 + tl]; want = m[9 + tl]
        if want: c.send_pkt(bytes([99]) + u32(sender))
        if typ in (b"exec", b"shell"): return sender

def chan_data(c, ch, data): c.send_pkt(bytes([94]) + u32(ch) + s_(data))
def close_with(c, ch, status=0):
    c.send_pkt(bytes([96]) + u32(ch))
    c.send_pkt(bytes([98]) + u32(ch) + s_(b"exit-status") + b"\0" + u32(status))
    c.send_pkt(bytes([97]) + u32(ch))
    try:
        while c.recv_pkt()[0] != 97: pass
    except Exception: pass

# ── scenarios: each takes (conn, hostkey) and does the hostile part ─────────

def sc_hello(c, hk):  # the baseline: a well-behaved session
    handshake(c, hk); ch = serve_session(c)
    chan_data(c, ch, b"hello from test server\n"); close_with(c, ch, 7)

def sc_bell(c, hk):           # BELs in the output reach the terminal unchanged
    handshake(c, hk); ch = serve_session(c)
    chan_data(c, ch, b"ring\x07 twice\x07\x07 end\n"); close_with(c, ch, 0)

def sc_hello_nonstrict(c, hk):
    handshake(c, hk, strict_on=False); ch = serve_session(c)
    chan_data(c, ch, b"hello from test server\n"); close_with(c, ch, 0)

def sc_junk_banner(c, hk):
    sc_hello_nonstrict(c, hk)

def sc_bad_mac(c, hk):
    handshake(c, hk); ch = serve_session(c)
    c.send_raw_enc(0x20, bytes(0x20), mac_ok=False); time.sleep(0.5)

def sc_pl_zero(c, hk):
    handshake(c, hk); serve_session(c)
    c.send_raw_enc(0, b"")

def sc_pl_huge(c, hk):
    handshake(c, hk); serve_session(c)
    c.send_raw_enc(0x7fffffff, b"x" * 16, mac_ok=False)

def sc_bad_padding(c, hk):
    handshake(c, hk); serve_session(c)
    c.send_raw_enc(16, bytes([255]) + bytes(15)); time.sleep(0.5)

def sc_truncated_str(c, hk):   # CHANNEL_DATA claiming 1 GiB in a 9-byte payload
    handshake(c, hk); ch = serve_session(c)
    payload = bytes([94]) + u32(ch) + u32(0x40000000)
    pad = 8 - ((1 + len(payload)) % 8)
    if pad < 4: pad += 8
    c.send_raw_enc(1 + len(payload) + pad, bytes([pad]) + payload + os.urandom(pad))

def sc_disconnect_text(c, hk):
    handshake(c, hk)
    c.send_pkt(bytes([1]) + u32(2) + s_(b"\x1b]0;evil\x07\x1b[31mred\x00") + s_(b""))
    time.sleep(0.5)

def sc_auth_banner_text(c, hk):
    handshake(c, hk); ch = serve_session(c)
    chan_data(c, ch, b"ok\n"); close_with(c, ch, 0)

def sc_rekey_ok(c, hk):
    handshake(c, hk); ch = serve_session(c)
    chan_data(c, ch, b"pre\n"); rekey(c, hk); chan_data(c, ch, b"post-rekey\n"); close_with(c, ch, 3)

def sc_rekey_hostkey_change(c, hk):
    handshake(c, hk); ch = serve_session(c)
    chan_data(c, ch, b"before\n")
    rekey(c, EcdsaHost() if isinstance(hk, EcdsaHost) else Ed25519PrivateKey.generate())   # a different host key than the one accepted, of the same algorithm
    time.sleep(0.5)

def sc_ignore_before_kexinit_strict(c, hk):
    handshake(c, hk, before_kexinit=bytes([2]) + s_(b"x"))

def sc_ignore_before_kexinit_nonstrict(c, hk):
    handshake(c, hk, strict_on=False, before_kexinit=bytes([2]) + s_(b"x")); ch = serve_session(c)
    chan_data(c, ch, b"hello from test server\n"); close_with(c, ch, 0)

def sc_ignore_in_kex_strict(c, hk):
    handshake(c, hk, in_kex=bytes([2]) + s_(b"x"))

def sc_short_kexinit(c, hk):  # a 10-byte KEXINIT: the strict-KEX scan must not read past it
    handshake(c, hk, kexinit_override=bytes([20]) + bytes(9))

def ident_auth(env, which, reject_others=False):
    if which == "ecdsa":
        pub = env.ek.public_key()
        q = pub.public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
        return user_auth(b"ecdsa-sha2-nistp384", s_(b"ecdsa-sha2-nistp384") + s_(b"nistp384") + s_(q), pub, reject_others)
    return user_auth(b"ssh-ed25519", hostkey_blob(env.ck), env.ck.public_key(), reject_others)

AUTH = {}                                       # the userauth the scenarios below use, set by the test
def sc_auth(c, hk):
    handshake(c, hk); ch = serve_session(c, AUTH["auth"])
    chan_data(c, ch, b"hello from test server\n"); close_with(c, ch, 7)

def sc_rekey_other_algorithm(c, hk):   # the host key accepted was ECDSA; the re-key shows an ed25519 one
    handshake(c, hk); ch = serve_session(c)
    chan_data(c, ch, b"before\n")
    rekey(c, Ed25519PrivateKey.generate())
    time.sleep(0.5)

def sc_ecdsa_wrong_sig_tag(c, hk): handshake(c, hk, sig_tag=b"ssh-ed25519")
def sc_ecdsa_wrong_signer(c, hk):  handshake(c, EcdsaHost(signer=ec.generate_private_key(ec.SECP384R1())))

def sc_sig_algorithm(c, hk):  # a valid ed25519 signature, labelled as another algorithm
    handshake(c, hk, sig_tag=b"rsa-sha2-512")

def sc_stall(c, hk):          # the banner, then nothing at all: a server that stops
    time.sleep(60)

def sc_idle_session(c, hk):   # a session that is quiet for a while once it is running
    handshake(c, hk); ch = serve_session(c)
    time.sleep(4)
    chan_data(c, ch, b"hello from test server\n"); close_with(c, ch, 7)

def sc_hold_session(c, hk):   # a session that stays up, with nothing to say
    handshake(c, hk); ch = serve_session(c)
    time.sleep(30)

def sc_banner_flood(c, hk):   # never sends SSH-2.0: the client must give up, not wait forever
    try:
        c.s.sendall(b"junk line\r\n" * 300000)
        time.sleep(30)
    except OSError:
        pass

# ── keepalive: the server goes quiet once the session runs ──────────────────
# rec collects what the server saw: when the keepalive came (seconds since the
# session began), its request, and when mssh closed the connection.

def ka_request(m):
    """(name, want_reply) of a GLOBAL_REQUEST payload."""
    nl = struct.unpack(">I", m[1:5])[0]
    return m[5:5 + nl], m[5 + nl]

def wait_keepalive(c, rec):
    """Read until the keepalive request arrives; other packets from mssh (its EOF, say) are skipped."""
    while True:
        m = c.recv_pkt()
        if m[0] == 80:
            rec["at"] = time.time() - rec["t0"]
            rec["req"] = ka_request(m)
            return

def sc_keepalive_dead(c, hk, rec):    # never answers: mssh sends the keepalive at 150 s, gives up at 180 s
    c.s.settimeout(None)
    handshake(c, hk); serve_session(c)
    rec["t0"] = time.time()
    wait_keepalive(c, rec)
    try:
        while True: c.recv_pkt()          # no reply; wait for mssh to close the connection
    except Exception: pass
    rec["end"] = time.time() - rec["t0"]

def sc_keepalive_reset(c, hk, rec):   # data at 20 s moves the keepalive to 170 s; answering it moves the limit on
    c.s.settimeout(None)
    handshake(c, hk); ch = serve_session(c)
    rec["t0"] = time.time()
    time.sleep(20); chan_data(c, ch, b"tick\n")
    wait_keepalive(c, rec)
    c.send_pkt(bytes([82]))               # REQUEST_FAILURE: what sshd answers an unknown request
    time.sleep(max(0.0, rec["t0"] + 250 - time.time()))   # past 200 s: only the answer keeps the session up
    chan_data(c, ch, b"hello from test server\n"); close_with(c, ch, 7)

# ── the test driver ─────────────────────────────────────────────────────────

def key_file(path, keytype, fields, pubblob, mode=0o600):
    """An unencrypted openssh-key-v1 file made by hand, so that its parts can be wrong."""
    priv = u32(0x12345678) * 2 + s_(keytype) + fields + s_(b"test")
    priv += bytes(range(1, 8 - len(priv) % 8 + 1)) if len(priv) % 8 else b""
    raw = b"openssh-key-v1\0" + s_(b"none") + s_(b"none") + s_(b"") + u32(1) + s_(pubblob) + s_(priv)
    b64 = base64.b64encode(raw).decode()
    open(path, "w").write("-----BEGIN OPENSSH PRIVATE KEY-----\n" +
                          "".join(b64[i:i + 70] + "\n" for i in range(0, len(b64), 70)) + "-----END OPENSSH PRIVATE KEY-----\n")
    os.chmod(path, mode)

class Env:
    def __init__(self):
        self.dir = tempfile.mkdtemp(prefix="mssh-test-")
        self.edhk = Ed25519PrivateKey.generate()                 # an Ed25519 host key, and identity
        self.ck = Ed25519PrivateKey.generate()
        self.ed_key = os.path.join(self.dir, "id_ed25519")
        self._write_key(self.ed_key, self.ck, 0o600)
        # an ECDSA identity (nistp384), and one of the curve that is not used
        self.ek = ec.generate_private_key(ec.SECP384R1())
        self.ekey = os.path.join(self.dir, "id_ecdsa"); self._write_key(self.ekey, self.ek, 0o600)
        self.ek256 = os.path.join(self.dir, "id_ecdsa256"); self._write_key(self.ek256, ec.generate_private_key(ec.SECP256R1()), 0o600)
        # ECDSA host keys: p384 (and with flaws), and p256, which the client does not offer
        self.ehk = {"p384": EcdsaHost(), "p256": EcdsaHost(ec.SECP256R1(), b"nistp256", hashes.SHA256())}
        for flaw in ("s_zero", "off_curve", "trailing_key", "trailing_sig"):
            self.ehk["p384_" + flaw] = EcdsaHost(flaw=flaw)
        self.ekh = {}
        for name, k in self.ehk.items():
            self.ekh[name] = os.path.join(self.dir, "known_hosts_" + name)
            self.write_kh(self.ekh[name], ["127.0.0.1 %s %s" % (k.tag.decode(), base64.b64encode(
                s_(k.tag) + s_(k.nm) + s_(k.k.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint))).decode())])
        # What the scenarios use unless they say otherwise: the host key, the identity and the known_hosts
        # of the Ed25519 family where the client has it (as it always was), else of the P-384 one.
        self.ed_kh = os.path.join(self.dir, "known_hosts")
        self.write_kh(self.ed_kh, [self.kh_line(hk=self.edhk)])
        if HAVE_25519: self.hk, self.key, self.kh = self.edhk, self.ed_key, self.ed_kh
        else:          self.hk, self.key, self.kh = self.ehk["p384"], self.ekey, self.ekh["p384"]
    def _write_key(self, path, k, mode):
        open(path, "wb").write(k.private_bytes(serialization.Encoding.PEM,
                               serialization.PrivateFormat.OpenSSH, serialization.NoEncryption()))
        os.chmod(path, mode)
    def kh_line(self, host="127.0.0.1", hk=None):
        hk = hk or self.hk
        return "%s %s %s" % (host, hk.tag.decode() if isinstance(hk, EcdsaHost) else "ssh-ed25519", base64.b64encode(hostkey_blob(hk)).decode())
    def write_kh(self, path, lines):
        open(path, "w").write("\n".join(lines) + "\n")
    def cleanup(self): shutil.rmtree(self.dir, ignore_errors=True)

def free_port():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close(); return p

def run_server_scenario(env, scen, port, prefix=b"", banner=True, hk=None):
    ls = socket.socket(); ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("127.0.0.1", port)); ls.listen(1)
    def serve():
        try:
            s, _ = ls.accept(); s.settimeout(60)
            c = Conn(s)
            if banner:                      # the normal version exchange, optionally after junk lines
                s.sendall(prefix + SERVER_VER + b"\r\n")
                line = b""
                while not line.endswith(b"\n"): line += c.read(1)
                c.client_ver = line.rstrip(b"\r\n")
            scen(c, hk or env.hk)
        except (EOFError, OSError, AssertionError, RuntimeError, Exception):
            pass
        finally:
            try: s.close()
            except Exception: pass
            ls.close()
    t = threading.Thread(target=serve, daemon=True); t.start()
    return t

def mssh_cmd(env, port, extra=(), host="root@127.0.0.1", command=("true",), kh=None, identity=True):
    """identity: True for the ed25519 key of the test, a path for another, None for none (the default one)."""
    key = env.key if identity is True else identity
    return [MSSH, "-o", "UserKnownHostsFile=" + (kh or env.kh), *(("-i", key) if key else ()), "-p", str(port),
            *extra, host, *command]

def run(cmd, stdin_data=None, timeout=20, new_session=False, home=None):
    try:
        p = subprocess.run(cmd, input=stdin_data, capture_output=True, timeout=timeout,
                           start_new_session=new_session,
                           env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0", **({"HOME": home} if home else {})))
        return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as e:
        return "HANG", "", ""

def sc_hello_kex(kex, qflaw=None):
    def sc(c, hk):
        handshake(c, hk, kex=kex, qflaw=qflaw); ch = serve_session(c)
        chan_data(c, ch, b"hello from test server\n"); close_with(c, ch, 7)
    return sc
def sc_rekey_kex(kex):
    def sc(c, hk):
        handshake(c, hk, kex=kex); ch = serve_session(c)
        chan_data(c, ch, b"pre\n"); rekey(c, hk, kex=kex); chan_data(c, ch, b"post-rekey\n"); close_with(c, ch, 3)
    return sc
def sc_rekey_no_kex(first, second):
    def sc(c, hk):
        handshake(c, hk, kex=first); ch = serve_session(c)
        chan_data(c, ch, b"pre\n"); rekey(c, hk, kex=second); time.sleep(0.5)
    return sc

# name -> (server scenario, expected rc, expected text in stdout+stderr, stdin for the prompt)
SERVER_TESTS = [
    ("hello",                           sc_hello,                         7,    "hello from test server", None),
    ("BEL passes through to the terminal", sc_bell,                        0,    "ring\x07 twice\x07\x07 end", None),
    ("hello, non-strict server",        sc_hello_nonstrict,               0,    "hello from test server", None),
    ("junk lines before the banner",    sc_junk_banner,                   0,    "hello from test server", {"prefix": b"welcome\r\nto nothing\r\n"}),
    ("bad MAC",                         sc_bad_mac,                       1,    "MAC verification FAILED", None),
    ("packet length 0",                 sc_pl_zero,                       1,    "bad encrypted packet length", None),
    ("packet length 2^31-1",            sc_pl_huge,                       1,    "bad encrypted packet length", None),
    ("bad padding length",              sc_bad_padding,                   1,    "bad padding length", None),
    ("string length beyond packet",     sc_truncated_str,                 1,    "buf underflow", None),
    ("disconnect text sanitized",       sc_disconnect_text,               1,    "Server disconnected: ?]0;evil?", None),
    ("auth banner, session runs",       sc_auth_banner_text,              0,    "ok", None),
    ("re-key, same host key",           sc_rekey_ok,                      3,    "post-rekey", None),
    ("re-key, host key changed",        sc_rekey_hostkey_change,          1,    "host key changed during re-key", None),
    ("IGNORE before KEXINIT, strict",   sc_ignore_before_kexinit_strict,  1,    "strict KEX violation", None),
    ("IGNORE before KEXINIT, non-strict", sc_ignore_before_kexinit_nonstrict, 0, "hello from test server", None),
    ("IGNORE during KEX, strict",       sc_ignore_in_kex_strict,          1,    "strict KEX violation", None),
    ("KEXINIT too short to parse",      sc_short_kexinit,                 1,    "KEXINIT too short", None),
    ("signature labelled rsa-sha2-512", sc_sig_algorithm,                 1,    "not " + HK_TAG, None),
    ("never sends the SSH version",     sc_banner_flood,                  1,    "SSH version line", {"banner": False}),
    # ecdsa-sha2-nistp384 host keys: the same, and the ways its encodings can be wrong
    ("ECDSA host key, hello",           sc_hello,                         7,    "hello from test server", {"hk": "p384"}),
    ("ECDSA host key, re-key, same key", sc_rekey_ok,                     3,    "post-rekey", {"hk": "p384"}),
    ("ECDSA host key, re-key shows ed25519", sc_rekey_other_algorithm,    1,    "not of an algorithm we offered", {"hk": "p384"}),
    ("ECDSA host key, signature labelled ssh-ed25519", sc_ecdsa_wrong_sig_tag, 1, "not ecdsa-sha2-nistp384", {"hk": "p384"}),
    ("ECDSA host key, signed by another key", sc_ecdsa_wrong_signer,      1,    "signature FAILED", {"hk": "p384"}),
    ("ECDSA host key, s = 0",           sc_hello,                         1,    "signature FAILED", {"hk": "p384_s_zero"}),
    ("ECDSA host key, point off the curve", sc_hello,                     1,    "signature FAILED", {"hk": "p384_off_curve"}),
    ("ECDSA host key, data after the key", sc_hello,                      1,    "trailing data", {"hk": "p384_trailing_key"}),
    ("ECDSA host key, data after r and s", sc_hello,                      1,    "bad ecdsa signature", {"hk": "p384_trailing_sig"}),
    ("ECDSA host key on nistp256",      sc_hello,                         1,    "not of an algorithm we offered", {"hk": "p256"}),
    # the server's ephemeral key, wrong in each way (nistp384 key exchange, then curve25519)
    ("nistp384 KEX, server key off the curve",     sc_hello_kex((P384_KEX,), "offcurve"),     1, "not a point of the curve", None),
    ("nistp384 KEX, server key (0, 0)",            sc_hello_kex((P384_KEX,), "zero"),         1, "not a point of the curve", None),
    ("nistp384 KEX, server key with prefix 2, 97 bytes", sc_hello_kex((P384_KEX,), "prefix"), 1, "not a point of the curve", None),
    ("nistp384 KEX, server key compressed",        sc_hello_kex((P384_KEX,), "compressed"),   1, "bad server ephemeral key length", None),
    ("nistp384 KEX, server key one byte short",    sc_hello_kex((P384_KEX,), "short"),        1, "bad server ephemeral key length", None),
    ("nistp384 KEX, server key one byte long",     sc_hello_kex((P384_KEX,), "long"),         1, "bad server ephemeral key length", None),
    ("nistp384 KEX, server key of 32 bytes",       sc_hello_kex((P384_KEX,), "x25519_size"),  1, "bad server ephemeral key length", None),
    ("nistp384 KEX, server key the point at infinity as one 0 byte", sc_hello_kex((P384_KEX,), "infinity"), 1, "bad server ephemeral key length", None),
    ("curve25519 KEX, server key of 97 bytes",     sc_hello_kex((C25519_KEX,), "p384_size"),  1, "bad server ephemeral key length", None),
    ("curve25519 KEX, server key one byte short",  sc_hello_kex((C25519_KEX,), "short"),      1, "bad server ephemeral key length", None),
    ("curve25519 KEX, server key of small order (0)", sc_hello_kex((C25519_KEX,), "zero"),    1, "curve25519 scalarmult failed", None),
    # the key exchanges and session, with a valid ECDSA host key (the host key is P-384 and so is the key exchange)
    ("nistp384 KEX with an ECDSA host key",        sc_hello_kex((P384_KEX,)),                 7, "hello from test server", {"hk": "p384"}),
    ("curve25519 KEX with an ECDSA host key",      sc_hello_kex((C25519_KEX,)),               7, "hello from test server", {"hk": "p384"}),
]

def hostkey_list(kexinit_payload):
    """server_host_key_algorithms of a KEXINIT: after the type, the cookie and kex_algorithms."""
    i = 17; i += 4 + struct.unpack(">I", kexinit_payload[i:i + 4])[0]
    return kexinit_payload[i + 4:i + 4 + struct.unpack(">I", kexinit_payload[i:i + 4])[0]].decode()

def t_hostkey_order(env):
    """The host key types that known_hosts has for the host come first in the KEXINIT, the 384-bit curve before Ed25519
    in each group; others' entries do not count."""
    ed, ec_ = env.kh_line(), env.kh_line()
    k = env.ehk["p384"]
    eline = "127.0.0.1 %s %s" % (k.tag.decode(), base64.b64encode(k.blob()).decode())
    other = "127.0.0.2 %s %s" % (k.tag.decode(), base64.b64encode(k.blob()).decode())
    D, E = "ssh-ed25519", "ecdsa-sha2-nistp384"
    cases = [("nothing known", [], E + "," + D), ("only another host known", [other], E + "," + D),
             ("ed25519 known", [ed], D + "," + E), ("ecdsa known", [eline], E + "," + D), ("both known", [eline, ed], E + "," + D)]
    bad = []
    for name, lines, want in cases:
        kh = os.path.join(env.dir, "kh_order_%d" % time.monotonic_ns()); env.write_kh(kh, lines)
        port = free_port(); SEEN.clear()
        t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
        run(mssh_cmd(env, port, kh=kh), stdin_data=b"", timeout=15, new_session=True); t.join(1)
        got = hostkey_list(SEEN["kexinit"]) if "kexinit" in SEEN else None
        if got != want: bad.append((name, got))
    return not bad, bad

def auth_session(env, which, identity=True, home=None, kh=None, reject=False):
    """One session against a server that checks the user's signature; (rc, out, err).
    reject: it answers a probe of another key with a failure (AUTH_TRIED has the probes)."""
    AUTH_TRIED.clear()
    AUTH["auth"] = ident_auth(env, which, reject)
    port = free_port(); t = run_server_scenario(env, sc_auth, port)
    r = run(mssh_cmd(env, port, identity=identity, kh=kh), timeout=15, home=home)
    t.join(0.1); return r

def t_ecdsa_identity(env):
    """An ECDSA identity authenticates: the server checks the signature, and the public key it was sent."""
    rc, out, err = auth_session(env, "ecdsa", env.ekey)
    return (rc == 7 and "hello from test server" in out), (rc, err.strip()[-120:])

def t_ecdsa_identity_many(env):
    """24 signatures, all in the mpint form (no needless zero, one where the top bit is set) and valid."""
    bad = [r for r in (auth_session(env, "ecdsa", env.ekey) for _ in range(24)) if r[0] != 7]
    return not bad, bad[:1]

def home_files(env, files):
    """A home directory with ~/.ssh/<name> for each name: (source file, mode)."""
    h = tempfile.mkdtemp(prefix="home-", dir=env.dir); os.makedirs(h + "/.ssh")
    for n, (src, mode) in files.items():
        shutil.copy(src, "%s/.ssh/%s" % (h, n)); os.chmod("%s/.ssh/%s" % (h, n), mode)
    return h
def home_with(env, *names):
    return home_files(env, {n: (env.key if n == "id_ed25519" else env.ekey, 0o600) for n in names})
P384_T, ED_T = b"ecdsa-sha2-nistp384", b"ssh-ed25519"

def t_default_identity_ecdsa(env):
    """No identity given, no id_ed25519, an id_ecdsa: that is used."""
    rc, out, err = auth_session(env, "ecdsa", None, home=home_with(env, "id_ecdsa"))
    return (rc == 7), (rc, err.strip()[-120:])

def t_default_identity_prefers_ecdsa(env):
    """No identity given, both files: id_ecdsa (the 384-bit curve) is the first key offered."""
    rc, out, err = auth_session(env, "ecdsa", None, home=home_with(env, "id_ed25519", "id_ecdsa"), reject=True)
    return (rc == 7 and AUTH_TRIED == [P384_T]), (rc, AUTH_TRIED, err.strip()[-120:])

def t_default_identity_falls_back(env):
    """Both files, the server knows only the ed25519 key: that is what gets in, after the ECDSA one is turned down."""
    rc, out, err = auth_session(env, "ed25519", None, home=home_with(env, "id_ed25519", "id_ecdsa"), reject=True)
    return (rc == 7 and AUTH_TRIED == [P384_T, ED_T]), (rc, AUTH_TRIED, err.strip()[-120:])

def t_identity_explicit_no_fallback(env):
    """-i names the one key, and only that one is offered, though the default ones are there."""
    rc, out, err = auth_session(env, "ed25519", env.ekey, home=home_with(env, "id_ed25519", "id_ecdsa"), reject=True)
    return (rc == 1 and AUTH_TRIED == [P384_T] and "server rejected our key type" in err), (rc, AUTH_TRIED, err.strip()[-120:])

def t_default_identity_only_ed25519_refused(env):
    """Only id_ed25519 and the server turns it down: the server's refusal, after one try."""
    rc, out, err = auth_session(env, "ecdsa", None, home=home_with(env, "id_ed25519"), reject=True)
    return (rc == 1 and AUTH_TRIED == [ED_T] and "server rejected our key type" in err), (rc, AUTH_TRIED, err.strip()[-120:])

def t_default_identity_p256_passed_over(env):
    """An id_ecdsa that is a P-256 key is no key here: id_ed25519 is used, with nothing said."""
    h = home_files(env, {"id_ecdsa": (env.ek256, 0o600), "id_ed25519": (env.key, 0o600)})
    rc, out, err = auth_session(env, "ed25519", None, home=h)
    return (rc == 7 and "not used" not in err), (rc, err.strip()[-120:])

def t_default_identity_p256_alone(env):
    """A P-256 id_ecdsa and nothing else: it is the one told about (not a missing id_ed25519)."""
    rc, out, err = run(mssh_cmd(env, free_port(), identity=None), timeout=15, home=home_files(env, {"id_ecdsa": (env.ek256, 0o600)}))
    return (rc == 1 and "id_ecdsa: unsupported key type" in err and "connect" not in err), (rc, err.strip()[-120:])

def t_default_identity_unsafe_passed_over(env):
    """An id_ecdsa that others can read is warned about and passed over for id_ed25519, which works as it did."""
    h = home_files(env, {"id_ecdsa": (env.ekey, 0o644), "id_ed25519": (env.key, 0o600)})
    rc, out, err = auth_session(env, "ed25519", None, home=h)
    return (rc == 7 and "id_ecdsa: unprotected private key file" in err and "(not used)" in err), (rc, err.strip()[-160:])

def t_default_identity_none(env):
    """No identity given, no file: the error is about the last of the default files (id_ed25519, as it always was; id_ecdsa where that is the only one)."""
    rc, out, err = run(mssh_cmd(env, free_port(), identity=None), timeout=15, home=home_with(env))
    last = "id_ed25519" if HAVE_25519 else "id_ecdsa"
    return (rc == 1 and last + ": No such file" in err), (rc, err.strip()[-120:])

def t_identity_kinds_refused(env):
    """A nistp256 key (another type string), an RSA one, an ECDSA key whose public part is not d*G, and ones with d = 0, d too long, d negative are refused, before connecting."""
    q = env.ek.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
    d = env.ek.private_numbers().private_value; dm = lambda v: (lambda b: s_((b"\0" if b[0] & 0x80 else b"") + b))(v.to_bytes(48, "big").lstrip(b"\0"))   # an mpint
    wrong_q = q[:-1] + bytes([q[-1] ^ 1])
    cases = []
    def mk(name, keytype, fields, want):
        path = os.path.join(env.dir, "key_" + name); key_file(path, keytype, fields, b""); cases.append((path, want, name))
    mk("rsa", b"ssh-rsa", s_(b"x"), "unsupported key type")
    mk("wrong_q", b"ecdsa-sha2-nistp384", s_(b"nistp384") + s_(wrong_q) + dm(d), "do not match")
    mk("d_zero", b"ecdsa-sha2-nistp384", s_(b"nistp384") + s_(q) + s_(b""), "do not match")
    mk("short_q", b"ecdsa-sha2-nistp384", s_(b"nistp384") + s_(q[:96]) + dm(d), "bad ecdsa key")
    mk("big_d", b"ecdsa-sha2-nistp384", s_(b"nistp384") + s_(q) + s_(b"\1" * 49), "bad ecdsa key")
    mk("negative_d", b"ecdsa-sha2-nistp384", s_(b"nistp384") + s_(q) + s_(b"\x80" + bytes(47)), "bad ecdsa key")
    cases.append((env.ek256, "unsupported key type", "nistp256"))
    bad = []
    for path, want, name in cases:
        rc, out, err = run(mssh_cmd(env, free_port(), identity=path), timeout=15)
        if not (rc == 1 and want in err and "connect" not in err): bad.append((name, rc, err.strip()[-100:]))
    return not bad, bad

def t_unreadable_known_hosts(env):
    """known_hosts exists but cannot be read: this must be an error, not a first-use prompt."""
    d = os.path.join(env.dir, "kh_is_a_directory"); os.makedirs(d, exist_ok=True)
    port = free_port(); t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port, kh=d), stdin_data=b"yes\n", timeout=15)
    return (rc == 1 and "cannot read" in err and "continue connecting" not in err), (rc, err.strip()[-120:])

def t_piped_answer_is_refused(env):
    """Unknown host, answer piped on stdin, no terminal: nobody can have answered."""
    kh = os.path.join(env.dir, "kh_%d" % time.monotonic_ns()); port = free_port()
    t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port, kh=kh), stdin_data=b"yes\n", timeout=15, new_session=True)
    return (rc == 1 and "Host key verification failed" in err and "hello" not in out), (rc, err.strip()[-120:])

def pty_session(env, args, answer, timeout=15, delay=0):
    """Run mssh on a pseudo-terminal, type `answer` at the host-key question.  Returns (status, transcript)."""
    pid, fd = pty.fork()
    if pid == 0:
        os.execv(MSSH, args)
    buf = b""; answered = False; end = time.time() + timeout
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.5)
        if fd in r:
            try: data = os.read(fd, 4096)
            except OSError: break
            if not data: break
            buf += data
        if not answered and b"continue connecting" in buf:
            time.sleep(delay)
            os.write(fd, answer); answered = True
    try: os.close(fd)
    except OSError: pass
    _, st = os.waitpid(pid, 0)
    return os.waitstatus_to_exitcode(st), buf.decode("utf-8", "replace")

def t_typed_yes_on_terminal(env):
    """The question is answered at the keyboard (a terminal), with yes: connects."""
    kh = os.path.join(env.dir, "kh_%d" % time.monotonic_ns()); port = free_port()
    t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    rc, tr = pty_session(env, mssh_cmd(env, port, kh=kh), b"yes\n")
    return (rc == 7 and "hello from test server" in tr), (rc, tr[-160:])

def t_typed_no_on_terminal(env):
    """...and with no: refused, with a message, and the host is not recorded."""
    kh = os.path.join(env.dir, "kh_%d" % time.monotonic_ns()); port = free_port()
    t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    rc, tr = pty_session(env, mssh_cmd(env, port, kh=kh), b"no\n")
    return (rc == 1 and "Host key verification failed" in tr and not os.path.exists(kh)), (rc, tr[-160:])

def t_bracketed_host_refused(env):
    """Brackets are glob characters in a ProxyCommand: a host name with them is refused."""
    rc, out, err = run(mssh_cmd(env, free_port(), extra=("-o", "ProxyCommand=false"), host="root@[a]"), timeout=15)
    return (rc == 1 and "invalid host name" in err), (rc, err.strip()[-120:])

def t_proxy_command(env):
    """ProxyCommand: the connection is the command's stdin and stdout (fork, socketpair, execve)."""
    relay = os.path.join(env.dir, "relay.py")
    open(relay, "w").write(
        "import os, select, socket, sys\n"
        "s = socket.create_connection((\"127.0.0.1\", int(sys.argv[1])))\n"
        "in_open = True\n"
        "while True:\n"
        "    rd, _, _ = select.select([s] + ([0] if in_open else []), [], [])\n"
        "    if 0 in rd:\n"
        "        b = os.read(0, 65536)\n"
        "        if not b: in_open = False; s.shutdown(socket.SHUT_WR)\n"
        "        else: s.sendall(b)\n"
        "    if s in rd:\n"
        "        b = s.recv(65536)\n"
        "        if not b: break\n"
        "        os.write(1, b)\n")
    port = free_port(); t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    cmd = mssh_cmd(env, port, extra=("-o", "ProxyCommand=%s %s %%p" % (sys.executable, relay)))
    rc, out, err = run(cmd, timeout=15)
    return (rc == 7 and "hello from test server" in out), (rc, err.strip()[-120:])

def pty_start(args):
    """mssh on a pseudo-terminal of 24 x 80, started as the leader of its session."""
    pid, fd = pty.fork()
    if pid == 0:
        os.execv(MSSH, args)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    return pid, fd

def pty_read(fd, secs):
    buf = b""; end = time.time() + secs
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.1)
        if fd in r:
            try: d = os.read(fd, 4096)
            except OSError: break
            if not d: break
            buf += d
    return buf

def pty_wait(pid, timeout):
    """The exit status (-N: killed by signal N) or \"HANG\"."""
    end = time.time() + timeout
    while time.time() < end:
        p, st = os.waitpid(pid, os.WNOHANG)
        if p: return os.waitstatus_to_exitcode(st)
        time.sleep(0.05)
    os.kill(pid, signal.SIGKILL); os.waitpid(pid, 0)
    return "HANG"

def t_sigwinch_survives(env):
    """A window size change in a running session is handled (the handler returns through the
    signal trampoline: on i386 and armhf that needs SA_SIGINFO) and the session goes on."""
    port = free_port(); t = run_server_scenario(env, sc_idle_session, port); time.sleep(0.2)
    pid, fd = pty_start(mssh_cmd(env, port, extra=("-t",)))
    out = pty_read(fd, 1.0)
    for i in range(5):
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30 + i, 100 + i, 0, 0))
        out += pty_read(fd, 0.1)
    out += pty_read(fd, 6)
    rc = pty_wait(pid, 10)
    return (rc == 7 and b"hello from test server" in out), (rc, out[-100:])

def t_fatal_signal_restores_terminal(env):
    """SIGTERM, SIGHUP, SIGINT and SIGQUIT end the client by that signal, with the terminal
    out of raw mode again."""
    bad = []
    for sig in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT, signal.SIGQUIT):
        port = free_port(); t = run_server_scenario(env, sc_hold_session, port); time.sleep(0.2)
        pid, fd = pty_start(mssh_cmd(env, port, extra=("-t",)))
        pty_read(fd, 1.0)
        raw = not (termios.tcgetattr(fd)[3] & (termios.ICANON | termios.ECHO))
        os.kill(pid, sig)
        rc = pty_wait(pid, 5)
        lflag = termios.tcgetattr(fd)[3]
        if not (raw and rc == -sig and (lflag & termios.ICANON) and (lflag & termios.ECHO)):
            bad.append((signal.Signals(sig).name, "raw" if raw else "NOT raw", rc, hex(lflag)))
        os.close(fd)
    return not bad, bad

def t_connect_timeout_wraparound(env):
    """A number that does not fit in a long is out of range, not a small one (long is 32 bits
    on i386 and armhf: 4294967297 must not come out as 1)."""
    bad = []
    for v in ("4294967297", "4294967296", "99999999999", "18446744073709551617"):
        rc, out, err = run(mssh_cmd(env, free_port(), extra=("-o", "ConnectTimeout=" + v)), timeout=15)
        if not (rc == 1 and "bad ConnectTimeout" in err): bad.append((v, rc, err.strip()[-60:]))
    return not bad, bad

def t_malformed_known_hosts_line(env):
    """A malformed line before the right entry is skipped; the right entry is used."""
    kh = os.path.join(env.dir, "kh_malformed_%d" % time.monotonic_ns())
    env.write_kh(kh, ["127.0.0.1 %s AAAAC3NzaC1lZDI1NTE5" % HK_TAG, env.kh_line()])
    port = free_port(); t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port, kh=kh), timeout=15)
    return (rc == 7 and "hello from test server" in out), (rc, err.strip()[-120:])

def t_key_mode_refused(env):
    """A private key readable by others is refused, as OpenSSH does."""
    os.chmod(env.key, 0o644)
    try:
        rc, out, err = run(mssh_cmd(env, free_port()), timeout=15)
    finally:
        os.chmod(env.key, 0o600)
    return (rc == 1 and "unprotected private key" in err), (rc, err.strip()[-120:])

def t_handshake_stall_times_out(env):
    """A server that stops during the handshake is given up on after ConnectTimeout."""
    port = free_port(); t = run_server_scenario(env, sc_stall, port); time.sleep(0.2)
    t0 = time.time()
    rc, out, err = run(mssh_cmd(env, port, extra=("-o", "ConnectTimeout=2")), timeout=20)
    dt = time.time() - t0
    return (rc == 1 and "timed out" in err and dt < 10), (rc, round(dt, 1), err.strip()[-120:])

def t_idle_session_not_timed(env):
    """The limit ends with the handshake: a quiet running session is not cut off."""
    port = free_port(); t = run_server_scenario(env, sc_idle_session, port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port, extra=("-o", "ConnectTimeout=2")), timeout=30)
    return (rc == 7 and "hello from test server" in out), (rc, err.strip()[-120:])

def t_question_not_timed(env):
    """Time spent answering the host key question does not count against the limit."""
    kh = os.path.join(env.dir, "kh_%d" % time.monotonic_ns()); port = free_port()
    t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    rc, tr = pty_session(env, mssh_cmd(env, port, extra=("-o", "ConnectTimeout=2"), kh=kh), b"yes\n", delay=3)
    return (rc == 7 and "hello from test server" in tr), (rc, tr[-160:])

def t_connect_stall_times_out(env):
    """A connection that cannot be established (the listener's queue is full) is given up on."""
    ls = socket.socket(); ls.bind(("127.0.0.1", 0)); ls.listen(0); port = ls.getsockname()[1]
    held = []
    for _ in range(3):                      # fill the accept queue; nobody accepts
        c = socket.socket(); c.setblocking(False)
        try: c.connect(("127.0.0.1", port))
        except BlockingIOError: pass
        held.append(c)
    time.sleep(0.3)
    t0 = time.time()
    rc, out, err = run(mssh_cmd(env, port, extra=("-o", "ConnectTimeout=2")), timeout=20)
    dt = time.time() - t0
    for c in held: c.close()
    ls.close()
    return (rc == 1 and "connect to 127.0.0.1" in err and dt < 10), (rc, round(dt, 1), err.strip()[-120:])

def t_bad_connect_timeout(env):
    rc, out, err = run(mssh_cmd(env, free_port(), extra=("-o", "ConnectTimeout=soon")), timeout=15)
    return (rc == 1 and "bad ConnectTimeout" in err), (rc, err.strip()[-120:])

def t_keepalive_then_give_up(env):
    """Silence: a keepalive at 150 s, and the connection given up on at 180 s, as a closed one would be."""
    rec = {}; port = free_port()
    t = run_server_scenario(env, lambda c, hk: sc_keepalive_dead(c, hk, rec), port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port), timeout=240)
    t.join(10)
    good = (rc == 1 and "timed out" in err and "sent nothing for 180 seconds" in err
            and rec.get("req") == (b"keepalive@openssh.com", 1)
            and 145 <= rec.get("at", 0) <= 160 and 170 <= rec.get("end", 0) <= 195)
    return good, (rc, {k: round(v, 1) if isinstance(v, float) else v for k, v in rec.items()},
                  err.strip()[-160:])

def t_keepalive_restarted_by_data(env):
    """Data restarts the count (keepalive at 170 s, not 150 s); answering the keepalive restarts it again."""
    rec = {}; port = free_port()
    t = run_server_scenario(env, lambda c, hk: sc_keepalive_reset(c, hk, rec), port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port), timeout=300)
    t.join(10)
    good = (rc == 7 and "tick" in out and "hello from test server" in out
            and 165 <= rec.get("at", 0) <= 178 and rec.get("req") == (b"keepalive@openssh.com", 1))
    return good, (rc, {k: round(v, 1) if isinstance(v, float) else v for k, v in rec.items()},
                  err.strip()[-160:])

KEEPALIVE_TESTS = [
    ("silent server: keepalive at 150 s, give up at 180 s", t_keepalive_then_give_up),
    ("data and answers restart the count",                   t_keepalive_restarted_by_data),
]

# ── key exchange: which one, how it fails ───────────────────────────────────

def kex_session(env, scen, **kw):
    SEEN.clear(); port = free_port()
    t = run_server_scenario(env, scen, port); time.sleep(0.2)
    r = run(mssh_cmd(env, port, **kw), timeout=15); t.join(0.5); return r

def t_kex_offered(env):
    """The client offers the 384-bit key exchange first, then curve25519, then the strict-KEX marker."""
    kex_session(env, sc_hello_kex(BOTH_KEX))
    got = kex_names(SEEN["kexinit"]) if "kexinit" in SEEN else None
    return got == [P384_KEX, C25519_KEX, "kex-strict-c-v00@openssh.com"], got

def t_kex_choice(env):
    """The key exchange used is the first of the client's that the server has, whatever the server's own order;
    the session works with each (hash, key sizes and all), and the client's ephemeral key is a point of the curve."""
    bad = []; qs = set()
    for name, srv, want, qlen in [("both", BOTH_KEX, P384_KEX, 97), ("server prefers curve25519", (C25519_KEX, P384_KEX), P384_KEX, 97),
                                  ("only nistp384", (P384_KEX,), P384_KEX, 97), ("only curve25519", (C25519_KEX,), C25519_KEX, 32)]:
        rc, out, err = kex_session(env, sc_hello_kex(srv))
        if not (rc == 7 and SEEN.get("kex") == want and SEEN.get("Qc_len") == qlen and "hello from test server" in out):
            bad.append((name, rc, SEEN.get("kex"), err.strip()[-80:]))
    return not bad, bad

def t_kex_client_key_fresh(env):
    """Two sessions: different ephemeral keys, both valid points of P-384 (checked by OpenSSL, which raises on an invalid one)."""
    seen = []
    for _ in range(3):
        SEEN.clear(); port = free_port()
        def sc(c, hk):
            handshake(c, hk, kex=(P384_KEX,)); ch = serve_session(c); close_with(c, ch, 7)
        t = run_server_scenario(env, sc, port); time.sleep(0.2)
        run(mssh_cmd(env, port), timeout=15); t.join(0.5)
        seen.append(SEEN.get("Qc"))
    ok = all(q and len(q) == 97 and q[0] == 4 for q in seen) and len(set(seen)) == 3
    if ok:
        for q in seen: ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP384R1(), q)
    return ok, [q[:6] if q else q for q in seen]

def t_kex_none_common(env):
    """A server with none of the client's key exchanges: said so at once."""
    rc, out, err = kex_session(env, sc_hello_kex(("ecdh-sha2-nistp256", "diffie-hellman-group14-sha256")))
    return (rc == 1 and "no key exchange algorithm in common" in err), (rc, err.strip()[-100:])

def t_kex_name_must_match_whole(env):
    """Names that only contain ours (a prefix, a suffix) are not ours."""
    rc, out, err = kex_session(env, sc_hello_kex(("xcurve25519-sha256", "curve25519-sha256x", "ecdh-sha2-nistp3840")))
    return (rc == 1 and "no key exchange algorithm in common" in err), (rc, err.strip()[-100:])

def t_rekey_kex(env):
    """A re-key offers only the key exchange in use, and works with each: the session id of a first exchange
    (48 bytes of SHA-384, or 32 of SHA-256) goes into the keys of the later one."""
    bad = []
    for kex, want in [((P384_KEX,), P384_KEX), ((C25519_KEX,), C25519_KEX), (BOTH_KEX, P384_KEX)]:
        rc, out, err = kex_session(env, sc_rekey_kex(kex))
        offered = kex_names(SEEN["rekey_kexinit"]) if "rekey_kexinit" in SEEN else None
        if not (rc == 3 and "post-rekey" in out and offered == [want]): bad.append((kex, rc, offered, err.strip()[-80:]))
    return not bad, bad

def t_rekey_kex_gone(env):
    """A re-key where the server no longer has the key exchange in use: refused, not another one taken."""
    bad = []
    for first, second in [((P384_KEX,), (C25519_KEX,)), ((C25519_KEX,), (P384_KEX,))]:
        rc, out, err = kex_session(env, sc_rekey_no_kex(first, second))
        if not (rc == 1 and "no key exchange algorithm in common" in err): bad.append((first, rc, err.strip()[-80:]))
    return not bad, bad


def t_binary_matches_config(env):
    """The binary is the one that mssh_conf.h says: the names of the algorithms of a family left out are not in it,
    and those of the family that is in are.  (A wrapper script, as when the binary runs under an emulator, is not looked into.)"""
    data = open(MSSH, "rb").read()
    if data[:2] == b"#!": return True, "wrapper: not checked"
    want = {b"ecdsa-sha2-nistp384": HAVE_P384, b"ecdh-sha2-nistp384": HAVE_P384, b"ssh-ed25519": HAVE_25519, b"curve25519-sha256": HAVE_25519}
    bad = [n.decode() + (" is not in it" if w else " is in it") for n, w in want.items() if (n in data) != w]
    return not bad, bad

# ── a build with one family of algorithms only: what it offers, and what it takes no notice of ──
OWN_KEX, OTHER_KEX = (P384_KEX, C25519_KEX) if HAVE_P384 else (C25519_KEX, P384_KEX)
def other_hk(env):  return env.edhk if not HAVE_25519 else env.ehk["p384"]            # a host key of the family left out
def other_id(env):  return env.ed_key if not HAVE_25519 else env.ekey                 # and an identity of it
OWN_ID, OTHER_ID = ("id_ecdsa", "id_ed25519") if not HAVE_25519 else ("id_ed25519", "id_ecdsa")

def t_single_offers(env):
    """Only the algorithms there are are offered, though known_hosts has a key of the other family for the host too."""
    kh = os.path.join(env.dir, "kh_single_%d" % time.monotonic_ns()); env.write_kh(kh, [env.kh_line(), env.kh_line(hk=other_hk(env))])
    port = free_port(); SEEN.clear()
    t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    run(mssh_cmd(env, port, kh=kh), stdin_data=b"", timeout=15, new_session=True); t.join(1)
    if "kexinit" not in SEEN: return False, "no KEXINIT"
    kx, hk = kex_names(SEEN["kexinit"]), hostkey_list(SEEN["kexinit"])
    return (kx == [OWN_KEX, "kex-strict-c-v00@openssh.com"] and hk == HK_TAG), (kx, hk)

def t_single_other_known_hosts_only(env):
    """known_hosts has only a key of the family left out for the host: that is no key known, and the question (here, refused) is asked."""
    kh = os.path.join(env.dir, "kh_single_other_%d" % time.monotonic_ns()); env.write_kh(kh, [env.kh_line(hk=other_hk(env))])
    port = free_port(); t = run_server_scenario(env, sc_hello, port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port, kh=kh), stdin_data=b"yes\n", timeout=15, new_session=True)
    return (rc == 1 and "Host key verification failed" in err and "MISMATCH" not in err and "hello" not in out), (rc, err.strip()[-120:])

def t_single_other_identity_default(env):
    """Only a default identity file of the family left out: it is not looked at; the error is about the one there is."""
    h = home_files(env, {OTHER_ID: (other_id(env), 0o600)})
    rc, out, err = run(mssh_cmd(env, free_port(), identity=None), timeout=15, home=h)
    return (rc == 1 and OWN_ID + ": No such file" in err and "connect" not in err), (rc, err.strip()[-120:])

def t_single_other_identity_explicit(env):
    """-i with a key of the family left out: refused, before connecting, saying which keys are used."""
    rc, out, err = run(mssh_cmd(env, free_port(), identity=other_id(env)), timeout=15)
    return (rc == 1 and "unsupported key type (%s keys are used)" % HK_TAG in err and "connect" not in err), (rc, err.strip()[-120:])

def t_single_server_lacks_kex(env):
    """A server that has only the key exchange of the family left out: said so, naming the one the client has."""
    rc, out, err = kex_session(env, sc_hello_kex((OTHER_KEX,)))
    return (rc == 1 and "no key exchange algorithm in common: the server has no " + OWN_KEX in err), (rc, err.strip()[-120:])

def t_hostkey_none_common(env):
    """A server whose host key algorithms have none of ours (RSA only): told at once, which is what sshd does not do (it just closes)."""
    def sc(c, hk): handshake(c, hk, kexinit_override=kexinit(BOTH_KEX + ("kex-strict-s-v00@openssh.com",), hostkeys=("rsa-sha2-512", "ssh-rsa")))
    port = free_port(); t = run_server_scenario(env, sc, port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port), timeout=15)
    return (rc == 1 and "no host key algorithm in common: the server has no" in err), (rc, err.strip()[-120:])

def t_hostkey_list_names_match_whole(env):
    """Names that only contain ours are not ours."""
    def sc(c, hk): handshake(c, hk, kexinit_override=kexinit(BOTH_KEX, hostkeys=("xssh-ed25519", "ssh-ed25519x", "ecdsa-sha2-nistp3840")))
    port = free_port(); t = run_server_scenario(env, sc, port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port), timeout=15)
    return (rc == 1 and "no host key algorithm in common" in err), (rc, err.strip()[-120:])

def t_single_server_other_hostkey_list(env):
    """A server that lists only the other family's host key algorithm: told, naming ours."""
    other = "ecdsa-sha2-nistp384" if HAVE_25519 else "ssh-ed25519"
    def sc(c, hk): handshake(c, hk, kexinit_override=kexinit(BOTH_KEX, hostkeys=(other,)))
    port = free_port(); t = run_server_scenario(env, sc, port); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port), timeout=15)
    return (rc == 1 and "no host key algorithm in common: the server has no " + HK_TAG in err), (rc, err.strip()[-120:])

def t_single_server_other_hostkey(env):
    """A server whose host key is of the family left out: not accepted, however good its signature."""
    port = free_port(); t = run_server_scenario(env, sc_hello, port, hk=other_hk(env)); time.sleep(0.2)
    rc, out, err = run(mssh_cmd(env, port), timeout=15)
    return (rc == 1 and "not of an algorithm we offered" in err), (rc, err.strip()[-120:])

CLIENT_TESTS = [
    ("the binary is the one mssh_conf.h says", t_binary_matches_config),
    ("no host key algorithm in common is told", t_hostkey_none_common),
    ("host key algorithm names match whole", t_hostkey_list_names_match_whole),
    ("KEXINIT offers the known host key types first", t_hostkey_order),
    ("ECDSA identity authenticates",         t_ecdsa_identity),
    ("ECDSA identity, 24 signatures",        t_ecdsa_identity_many),
    ("default identity: id_ecdsa if no id_ed25519", t_default_identity_ecdsa),
    ("default identity: id_ecdsa first",     t_default_identity_prefers_ecdsa),
    ("default identity: falls back to id_ed25519 when the server turns id_ecdsa down", t_default_identity_falls_back),
    ("-i: that key only, no fallback",       t_identity_explicit_no_fallback),
    ("default identity: only id_ed25519, turned down", t_default_identity_only_ed25519_refused),
    ("default identity: a P-256 id_ecdsa is passed over", t_default_identity_p256_passed_over),
    ("default identity: a P-256 id_ecdsa alone is told", t_default_identity_p256_alone),
    ("default identity: an unsafe id_ecdsa is warned of and passed over", t_default_identity_unsafe_passed_over),
    ("key exchanges offered: nistp384 first", t_kex_offered),
    ("key exchange chosen like RFC 4253 says, both work", t_kex_choice),
    ("client's ephemeral P-384 key is fresh and valid", t_kex_client_key_fresh),
    ("no key exchange in common is told",     t_kex_none_common),
    ("key exchange names match whole",        t_kex_name_must_match_whole),
    ("re-key: only the key exchange in use, both work", t_rekey_kex),
    ("re-key: the key exchange gone is refused", t_rekey_kex_gone),
    ("default identity: none is about id_ed25519", t_default_identity_none),
    ("unsupported and broken identities are refused", t_identity_kinds_refused),
    ("known_hosts unreadable is an error",   t_unreadable_known_hosts),
    ("ProxyCommand reaches the server",      t_proxy_command),
    ("window size change is survived",       t_sigwinch_survives),
    ("fatal signals restore the terminal",   t_fatal_signal_restores_terminal),
    ("ConnectTimeout does not wrap around",  t_connect_timeout_wraparound),
    ("first use: answer piped, refused",     t_piped_answer_is_refused),
    ("first use: typed yes connects",        t_typed_yes_on_terminal),
    ("first use: typed no refused",          t_typed_no_on_terminal),
    ("host name with brackets refused",      t_bracketed_host_refused),
    ("malformed known_hosts line skipped",   t_malformed_known_hosts_line),
    ("private key readable by others refused", t_key_mode_refused),
    ("handshake stall times out",            t_handshake_stall_times_out),
    ("running session is not timed",         t_idle_session_not_timed),
    ("host key question is not timed",       t_question_not_timed),
    ("connect stall times out",              t_connect_stall_times_out),
    ("bad ConnectTimeout refused",           t_bad_connect_timeout),
    # a build with one family only
    ("one family: only its algorithms are offered", t_single_offers),
    ("one family: known_hosts with the other's host key only is no key known", t_single_other_known_hosts_only),
    ("one family: the other's default identity file is not looked at", t_single_other_identity_default),
    ("one family: the other's identity with -i is refused", t_single_other_identity_explicit),
    ("one family: a server with only the other's key exchange is told", t_single_server_lacks_kex),
    ("one family: a server with the other's host key is refused", t_single_server_other_hostkey),
    ("one family: a server that lists only the other's host key algorithm is told", t_single_server_other_hostkey_list),
]

# What a scenario needs of the build, where it is not every one: "p384" or "25519" (that family is in), "both" (both are),
# "single" (only one is: for the scenarios of what a build lacks).  The others run on every build, on its own family.
NEEDS = {}
for _n, *_ in SERVER_TESTS:
    if _n.startswith("ECDSA host key") and "nistp256" not in _n: NEEDS[_n] = "p384"
    elif _n.startswith("nistp384 KEX"):                         NEEDS[_n] = "p384"
    elif _n.startswith("curve25519 KEX"):                       NEEDS[_n] = "25519"
NEEDS["curve25519 KEX with an ECDSA host key"] = "both"
for _n in ("ECDSA identity authenticates", "ECDSA identity, 24 signatures", "default identity: id_ecdsa if no id_ed25519",
           "default identity: a P-256 id_ecdsa alone is told", "client's ephemeral P-384 key is fresh and valid",
           "unsupported and broken identities are refused"):
    NEEDS[_n] = "p384"
NEEDS["default identity: only id_ed25519, turned down"] = "25519"
for _n in ("KEXINIT offers the known host key types first", "default identity: id_ecdsa first",
           "default identity: falls back to id_ed25519 when the server turns id_ecdsa down", "-i: that key only, no fallback",
           "default identity: a P-256 id_ecdsa is passed over", "default identity: an unsafe id_ecdsa is warned of and passed over",
           "key exchanges offered: nistp384 first", "key exchange chosen like RFC 4253 says, both work",
           "re-key: only the key exchange in use, both work", "re-key: the key exchange gone is refused"):
    NEEDS[_n] = "both"
for _n, _ in CLIENT_TESTS:
    if _n.startswith("one family:"): NEEDS[_n] = "single"
def skipped(name):
    """Why a scenario is not run on this build, or None."""
    need = NEEDS.get(name)
    if need == "p384" and not HAVE_P384: return "needs the P-384 algorithms"
    if need == "25519" and not HAVE_25519: return "needs the 255-bit algorithms"
    if need == "both" and ALGS != "BOTH": return "needs both families"
    if need == "single" and ALGS == "BOTH": return "for a build with one family"
    return None

def main():
    if not os.path.exists(MSSH):
        print("no mssh binary at", MSSH, "(build it first)"); return 2
    env = Env(); ok = fail = nskip = 0
    print("## hostile server   (mssh_conf.h: MSSH_ALGS_%s)" % ALGS)
    for name, scen, want_rc, want_txt, opts in SERVER_TESTS:
        why = skipped(name)
        if why: nskip += 1; print("  SKIP %s  (%s)" % (name, why)); continue
        port = free_port()
        opts = dict(opts or {}); which = opts.pop("hk", None)
        t = run_server_scenario(env, scen, port, hk=env.ehk[which] if which else None, **opts)
        time.sleep(0.2)
        rc, out, err = run(mssh_cmd(env, port, kh=env.ekh[which] if which else None), timeout=15)
        good = (rc == want_rc) and (want_txt in out + err)
        ok, fail = (ok + 1, fail) if good else (ok, fail + 1)
        print("  %s %s  (rc=%s%s)" % ("PASS" if good else "FAIL", name, rc,
              "" if good else ", wanted %s and %r; stderr: %s" % (want_rc, want_txt, err.strip()[-160:])))
        t.join(0.1)
    print("## trust decisions on the client")
    for name, fn in CLIENT_TESTS:
        why = skipped(name)
        if why: nskip += 1; print("  SKIP %s  (%s)" % (name, why)); continue
        good, detail = fn(env)
        ok, fail = (ok + 1, fail) if good else (ok, fail + 1)
        print("  %s %s  %s" % ("PASS" if good else "FAIL", name, "" if good else detail))
    if "--keepalive" in FLAGS:
        print("## keepalive (slow: waits out the real timers)")
        for name, fn in KEEPALIVE_TESTS:
            good, detail = fn(env)
            ok, fail = (ok + 1, fail) if good else (ok, fail + 1)
            print("  %s %s  %s" % ("PASS" if good else "FAIL", name, "" if good else detail))
    env.cleanup()
    print("\nSUMMARY: %d/%d passed%s" % (ok, ok + fail, ", %d skipped (not for this build)" % nskip if nskip else ""))
    return 1 if fail else 0

if __name__ == "__main__":
    sys.exit(main())
