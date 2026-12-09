#!/bin/bash
# End-to-end checks of mssh against a real OpenSSH sshd (not a scripted one).
#
#   e2e_openssh.sh /path/to/mssh [dir-with-sshd-and-ssh-keygen]
#
# Needs root (sshd's privilege separation), script(1) (util-linux), and an
# OpenSSH with ssh-keygen and sshd; the sshd must be given by an absolute path, which this finds in PATH.
# Everything lives in a temporary directory; the sshd processes it starts are
# killed at the end.  Ports 22441-22453 are used.
#
# STRESS=<n> (default 600) is the number of logins in a row of the last section: the
# shared secret of a key exchange, and each r and s of a signature, has a leading zero
# byte once in 256, so a run of that size meets every shape of mpint.
#
# Which algorithms the binary has is a compile-time choice (mssh_conf.h, read from beside
# this script): the 255-bit ones, the 384-bit ones or both.  With both, the checks below
# are all of them; with one family, the checks of the section "a build with one family"
# are made instead (the others have the family that was left out in them), with the same
# servers.  Run it for each build, from the mssh/ of its mssh_conf.h.
#
# What each of the three uses is read from the server's own log (LogLevel
# DEBUG2: "kex: algorithm", "kex: host key algorithm", "Accepted publickey"):
# the point is that the 384-bit curve is used for the session key, the host
# key and the user key whenever the server allows it, and the others only when
# it does not.  Keys are made with an explicit "-b 384": what a bare
# "ssh-keygen -t ecdsa" makes depends on the OpenSSH version (256 bits until
# 10.x; 384 on the development branch).
#
# The last check, a server that allows only the post-quantum key exchange, is
# EXPECTED TO FAIL: mssh has no mlkem768x25519-sha256.  It is reported as
# such, and does not count as a failure of the script.
set -u
MSSH=$(readlink -f "$1"); BIN=${2:-}
[ -n "$BIN" ] && PATH="$BIN:$PATH"
SSHD=$(command -v sshd || ls /usr/sbin/sshd 2>/dev/null) ; KG=$(command -v ssh-keygen)
[ -x "$MSSH" ] && [ -n "$SSHD" ] && [ -n "$KG" ] || { echo "need mssh, sshd and ssh-keygen"; exit 2; }
SSHD=$(readlink -f "$SSHD")
ALGS=$(sed -n 's/^#define MSSH_ALGS MSSH_ALGS_\(25519\|P384\|BOTH\)\b.*/\1/p' "$(dirname "$(readlink -f "$0")")/mssh_conf.h")
[ -n "$ALGS" ] || { echo "mssh_conf.h: no MSSH_ALGS_25519, _P384 or _BOTH in the #define of MSSH_ALGS"; exit 2; }
echo "mssh_conf.h: MSSH_ALGS_$ALGS"
T=$(mktemp -d); trap 'kill $(cat $T/*.pid 2>/dev/null) 2>/dev/null; rm -rf $T' EXIT
getent passwd sshd >/dev/null || useradd -r -s /usr/sbin/nologin -d /nonexistent sshd 2>/dev/null
mkdir -p /run/sshd 2>/dev/null; cd $T
$KG -q -t ed25519 -N '' -f host_ed25519; $KG -q -t ed25519 -N '' -f id_ed25519
$KG -q -t ecdsa -b 384 -N '' -f host_ecdsa; $KG -q -t ecdsa -b 384 -N '' -f id_ecdsa
$KG -q -t ecdsa -b 384 -N '' -f other_ecdsa
$KG -q -t ecdsa -b 256 -N '' -f id_p256
$KG -q -N '' -f id_bare; $KG -q -N '' -f host_bare       # no -t, no -b: whatever this ssh-keygen makes by default
cat id_ed25519.pub id_ecdsa.pub > ak_all; cat id_bare.pub id_ed25519.pub > ak_bare; cp id_ecdsa.pub ak_ecdsa; cp id_ed25519.pub ak_ed
chmod 600 host_* id_* other_*
kind() { $KG -l -f "$1" | sed 's/.*(\(.*\))$/\1/; q' ; }; bits() { $KG -l -f "$1" | cut -d' ' -f1; }
bare_id=$(kind id_bare.pub)/$(bits id_bare.pub); bare_host=$(kind host_bare.pub)/$(bits host_bare.pub)
ed="127.0.0.1 $(cut -d' ' -f1,2 host_ed25519.pub)"; ec="127.0.0.1 $(cut -d' ' -f1,2 host_ecdsa.pub)"
oth="127.0.0.1 $(cut -d' ' -f1,2 other_ecdsa.pub)"

cfg() {  # port hostkeys authkeys extra...
  local port=$1 hk=$2 ak=$3; shift 3
  { echo "Port $port"; echo "ListenAddress 127.0.0.1"
    for k in $hk; do echo "HostKey $T/host_$k"; done
    echo "AuthorizedKeysFile $T/$ak"; echo "PermitRootLogin yes"; echo "PasswordAuthentication no"
    echo "UsePAM no"; echo "StrictModes no"; echo "PidFile $T/$port.pid"; echo "LogLevel DEBUG2"
    for l in "$@"; do echo "$l"; done; } > sshd_$port
  $SSHD -f $T/sshd_$port -E $T/log_$port
}
cfg 22441 "ed25519 ecdsa" ak_all
cfg 22442 "ecdsa"         ak_all
cfg 22443 "ed25519"       ak_ecdsa "PubkeyAcceptedAlgorithms ecdsa-sha2-nistp384"
cfg 22444 "ecdsa"         ak_ecdsa "PubkeyAcceptedAlgorithms ecdsa-sha2-nistp384"
cfg 22445 "ed25519 ecdsa" ak_all "RekeyLimit 64K"
cfg 22446 "ed25519 ecdsa" ak_all "KexAlgorithms mlkem768x25519-sha256"
cfg 22447 "ed25519 ecdsa" ak_all "KexAlgorithms curve25519-sha256"
cfg 22448 "ed25519 ecdsa" ak_ed
cfg 22449 "ed25519 ecdsa" ak_all "KexAlgorithms ecdh-sha2-nistp256"
cfg 22450 "ed25519 ecdsa" ak_all "KexAlgorithms curve25519-sha256" "RekeyLimit 64K"
cfg 22451 "ed25519 ecdsa" ak_all "KexAlgorithms ecdh-sha2-nistp384" "RekeyLimit 64K"
cfg 22452 "ed25519"       ak_all "KexAlgorithms ecdh-sha2-nistp384"
cfg 22453 "bare ed25519"  ak_bare "MaxStartups 1000:30:2000"
sleep 1
for p in $(seq 22441 22453); do      # a port in use would make a server not start, and the checks fail for no reason
  [ $p = 22446 ] && continue ; [ $p = 22453 ] && continue         # (the post-quantum one cannot start on an OpenSSH that has none: expected, see the end)
  grep -q "listening on 127.0.0.1 port $p" $T/log_$p 2>/dev/null || { echo "sshd is not listening on port $p (in use?): see $T/log_$p"; exit 2; }
done

pass=0; fail=0
run() { # port knownhosts-lines identity command -> output (last line)
  local port=$1 kh=$2 id=$3; shift 3
  printf '%s\n' "$kh" > $T/kh; [ -z "$kh" ] && : > $T/kh
  if [ "$id" = default ]; then "$MSSH" -p $port -o UserKnownHostsFile=$T/kh root@127.0.0.1 "$@" 2>&1 </dev/null | tail -1
  else "$MSSH" -p $port -o UserKnownHostsFile=$T/kh -i $id root@127.0.0.1 "$@" 2>&1 </dev/null | tail -1; fi
}
check() { # name wanted got
  if [ "$3" = "$2" ] || { [ "${2:0:1}" = "~" ] && [[ "$3" == *"${2:1}"* ]]; }; then pass=$((pass+1)); printf '  PASS %s\n' "$1"
  else fail=$((fail+1)); printf '  FAIL %s  (wanted %q, got %q)\n' "$1" "$2" "$3"; fi
}
# what the server of this port negotiated the last time: "kex hostkey user-key-type"
used() { local l=$T/log_$1
  echo "$(grep -h 'kex: algorithm:' $l | grep -v preauth= | tail -1 | sed 's/.*algorithm: //; s/ .*//') $(grep -h 'kex: host key algorithm:' $l | tail -1 | sed 's/.*algorithm: //; s/ .*//') $(grep -h 'Accepted publickey' $l | tail -1 | sed 's/.*ssh2: //; s/ .*//')"; }
P384="ecdh-sha2-nistp384 ecdsa-sha2-nistp384 ECDSA"
login() { : > $T/log_$1; run "$@"; }     # port kh id cmd: with a fresh log
# nothing known about the host, and the user says "yes" to the question: port id cmd
# (the question is asked on the terminal, as ssh does, so there is one: script(1) from util-linux makes it)
runy() { local port=$1 id=$2; shift 2; : > $T/kh; : > $T/log_$port
  printf 'yes\n' | script -qec "$MSSH -p $port -o UserKnownHostsFile=$T/kh -i $id root@127.0.0.1 '$*'" /dev/null 2>&1 | tr -d '\r' | tail -1; }

if [ "$ALGS" = BOTH ]; then
echo "## the 384-bit curve for all three, whenever the server has it"
check "nothing known, P-384 identity: the login works"          OK "$(runy 22441 id_ecdsa 'echo OK')"
check "server has both host keys, nothing known: session key, host key and user key are all P-384" "$P384" "$(used 22441)"
check "server with only a P-384 host key and an ECDSA identity" OK "$(runy 22442 id_ecdsa 'echo OK')"
check "...all P-384 there too" "$P384" "$(used 22442)"
check "server with everything but the identity (ed25519): P-384 session key and host key, ED25519 user key" "ecdh-sha2-nistp384 ecdsa-sha2-nistp384 ED25519" "$(runy 22441 id_ed25519 true >/dev/null; used 22441)"

echo "## the others, when the server does not have it"
check "server with only curve25519-sha256: it is used"       OK "$(runy 22447 id_ecdsa 'echo OK')"
check "...host key and identity are still P-384"             "curve25519-sha256 ecdsa-sha2-nistp384 ECDSA" "$(used 22447)"
check "server with only an ed25519 host key"                 OK "$(runy 22443 id_ecdsa 'echo OK')"
check "...the host key is ed25519, the rest P-384"           "ecdh-sha2-nistp384 ssh-ed25519 ECDSA" "$(used 22443)"
check "server with no key exchange of ours (nistp256 only): said so, not a hang or a reset" "~no key exchange algorithm in common" "$(runy 22449 id_ecdsa 'echo OK')"

echo "## host keys"
check "ed25519 host key, ed25519 identity (as before)"       OK "$(run 22441 "$ed" id_ed25519 'echo OK')"
check "known_hosts has only ed25519: that key is shown, not a new one asked about" "ecdh-sha2-nistp384 ssh-ed25519 ED25519" "$(login 22441 "$ed" id_ed25519 true >/dev/null; used 22441)"
check "known_hosts has only ECDSA: the server shows that"    OK "$(run 22441 "$ec" id_ed25519 'echo OK')"
check "known_hosts has both"                                 OK "$(run 22441 "$ed"$'\n'"$ec" id_ed25519 'echo OK')"
check "...and then P-384 is the one shown"                   "ecdh-sha2-nistp384 ecdsa-sha2-nistp384 ED25519" "$(login 22441 "$ed"$'\n'"$ec" id_ed25519 true >/dev/null; used 22441)"
printf '%s\n' "$oth" > kh      # the warning is two lines: look at all of it
check "ECDSA key differs from the one known: refused"        "~HOST KEY MISMATCH" "$("$MSSH" -p 22442 -o UserKnownHostsFile=$T/kh -i id_ed25519 root@127.0.0.1 'echo OK' 2>&1 </dev/null)"
# both are known, so the P-384 key is the one asked for, as OpenSSH does (its order, the 384-bit curve first), and it is the wrong one
printf '%s\n%s\n' "$ed" "$oth" > kh2
check "...also when ed25519 is known and ECDSA differs, on a server that has both: the differing one is shown, and refused" "~HOST KEY MISMATCH" "$("$MSSH" -p 22441 -o UserKnownHostsFile=$T/kh2 -i id_ed25519 root@127.0.0.1 'echo OK' 2>&1 </dev/null | tr '\n' ' ')"
runy 22441 id_ed25519 true >/dev/null
check "first connection, 'yes': the P-384 key is the one stored" "ecdsa-sha2-nistp384" "$(cut -d' ' -f2 $T/kh | head -1)"
check "...and a re-run asks nothing" OK "$(run 22441 "$(cat $T/kh)" id_ed25519 'echo OK')"

echo "## identities"
check "ECDSA identity"                                       OK "$(run 22441 "$ed" id_ecdsa 'echo OK')"
check "ECDSA identity, server takes only ECDSA user keys"    OK "$(run 22443 "$ed" id_ecdsa 'echo OK')"
check "ed25519 identity there: refused"                      "server rejected our key type" "$(run 22443 "$ed" id_ed25519 'echo OK')"
check "ECDSA host key and ECDSA identity together"           OK "$(run 22444 "$ec" id_ecdsa 'echo OK')"
n=0; for i in $(seq 100); do [ "$(run 22444 "$ec" id_ecdsa 'echo OK')" = OK ] && n=$((n+1)); done
check "100 logins in a row with ECDSA (the signatures differ in length)" 100 "$n"
check "a nistp256 identity: told it is not used"             "~id_p256: unsupported key type" "$(run 22441 "$ed" id_p256 'echo OK')"

echo "## default identity"
H=$T/home; mkdir -p $H/.ssh; cp id_ecdsa $H/.ssh/id_ecdsa
check "only ~/.ssh/id_ecdsa: it is used"                     OK "$(HOME=$H run 22441 "$ed" default 'echo OK')"
cp id_ed25519 $H/.ssh/id_ed25519; : > log_22441
HOME=$H run 22441 "$ed" default 'echo OK' >/dev/null
check "both: ~/.ssh/id_ecdsa is the one used (P-384)"        "~ECDSA" "$(grep -h 'Accepted publickey' log_22441 | tail -1)"
check "both, the server knows only the ed25519 one: it is the fallback" "ecdh-sha2-nistp384 ssh-ed25519 ED25519" "$(HOME=$H login 22448 "$ed" default 'echo OK' >/dev/null; used 22448)"
check "...and the login worked"                              OK "$(HOME=$H run 22448 "$ed" default 'echo OK')"
cp id_p256 $H/.ssh/id_ecdsa
check "id_ecdsa is a P-256 key, id_ed25519 a good one: ed25519 is used, silently" OK "$(HOME=$H run 22441 "$ed" default 'echo OK')"
chmod 644 $H/.ssh/id_ecdsa
check "id_ecdsa is readable by others: warned about, id_ed25519 used" "~OK" "$(HOME=$H "$MSSH" -p 22441 -o UserKnownHostsFile=$T/kh root@127.0.0.1 'echo OK' 2>&1 </dev/null | tr '\n' ' ')"
cp id_ecdsa $H/.ssh/id_ecdsa; chmod 600 $H/.ssh/id_ecdsa
rm -f $H/.ssh/id_ed25519
check "only a P-256 id_ecdsa: its own message"               "~id_ecdsa: unsupported key type" "$(cp id_p256 $H/.ssh/id_ecdsa; HOME=$H run 22441 "$ed" default 'echo OK')"
check "only id_ed25519"                                      OK "$(rm -f $H/.ssh/id_ecdsa; cp id_ed25519 $H/.ssh/id_ed25519; HOME=$H run 22441 "$ed" default 'echo OK')"
rm -f $H/.ssh/id_*
check "neither: the message is about id_ed25519"             "~id_ed25519: No such file" "$(HOME=$H run 22441 "$ed" default 'echo OK')"
cp id_ecdsa $H/.ssh/id_ecdsa
check "id_ecdsa that the server does not know, no other: the server's refusal" "~server rejected our key type" "$(HOME=$H run 22448 "$ed" default 'echo OK')"

echo "## re-key (a server that re-keys every 64 KiB: 3 MB through it)"
rk() { : > $T/log_$1; printf '%s\n' "$2" > $T/kh
  "$MSSH" -p $1 -o UserKnownHostsFile=$T/kh -i $3 root@127.0.0.1 'head -c 3000000 /dev/zero | tr "\0" a' </dev/null 2>/dev/null | wc -c; }
nre() { grep 'KEXINIT sent' $T/log_$1 | grep -vc preauth; }
check "P-384 key exchange, host key P-384: all of it arrives" 3000000 "$(rk 22451 "$ec" id_ecdsa)"
[ "$(nre 22451)" -gt 5 ] && check "...and the server re-keyed ($(nre 22451) times)" yes yes || check "...and the server re-keyed ($(nre 22451) times)" yes no
check "curve25519, ed25519 host key (a session id of 32 bytes): all of it arrives" 3000000 "$(rk 22450 "$ed" id_ed25519)"
[ "$(nre 22450)" -gt 5 ] && check "...and the server re-keyed ($(nre 22450) times)" yes yes || check "...and the server re-keyed ($(nre 22450) times)" yes no
check "server with both: ed25519 known, P-384 key exchange: all of it arrives" 3000000 "$(rk 22445 "$ed" id_ed25519)"
[ "$(nre 22445)" -gt 5 ] && check "...and the server re-keyed ($(nre 22445) times)" yes yes || check "...and the server re-keyed ($(nre 22445) times)" yes no

echo "## the defaults of the OpenSSH at hand (bare ssh-keygen keys: identity $bare_id, host key $bare_host)"
# the server of port 22453 has every default but its host keys (the bare one and ed25519) and its authorized keys
hk_known="$ed"; hk_name=ssh-ed25519          # a bare key that mssh cannot use (RSA, a 256-bit ECDSA): the server's ed25519 one
case $bare_host in
  ECDSA/384)  hk_known="127.0.0.1 $(cut -d' ' -f1,2 host_bare.pub)"; hk_name=ecdsa-sha2-nistp384 ;;
  ED25519/*)  hk_known="127.0.0.1 $(cut -d' ' -f1,2 host_bare.pub)" ;;
esac
uk=id_ed25519; uk_type=ED25519                # likewise for the identity
case $bare_id in
  ECDSA/384)  uk=id_bare; uk_type=ECDSA ;;
  ED25519/*)  uk=id_bare ;;
esac
check "bare keys, a server with all its defaults: login works" OK "$(login 22453 "$hk_known" $uk 'echo OK')"
check "...384-bit curve for the session key, for the host key and the user key where ssh-keygen made one" "ecdh-sha2-nistp384 $hk_name $uk_type" "$(used 22453)"
n=0; STRESS=${STRESS:-600}
for i in $(seq $STRESS); do [ "$(run 22453 "$hk_known" $uk 'echo OK')" = OK ] && n=$((n+1)); done
check "$STRESS logins in a row: every shape of mpint (shared secret, r, s)" $STRESS "$n"

else
echo "## a build with one family: its algorithms, and nothing of the other"
if [ "$ALGS" = P384 ]; then
  own_kh=$ec;  own_id=id_ecdsa;   own_idf=id_ecdsa;   own_hk=ecdsa-sha2-nistp384; own_kex=ecdh-sha2-nistp384; own_uk=ECDSA
  oth_kh=$ed;  oth_id=id_ed25519; oth_idf=id_ed25519; oth_kex=curve25519-sha256;  p_nokex=22447; p_nohk=22452; p_rekey=22451
else
  own_kh=$ed;  own_id=id_ed25519; own_idf=id_ed25519; own_hk=ssh-ed25519;         own_kex=curve25519-sha256;  own_uk=ED25519
  oth_kh=$ec;  oth_id=id_ecdsa;   oth_idf=id_ecdsa;   oth_kex=ecdh-sha2-nistp384; p_nokex=22452; p_nohk=22442; p_rekey=22450
fi
check "nothing known, its own identity: the login works"     OK "$(runy 22441 $own_id 'echo OK')"
check "server with both host keys: its key exchange, host key and user key, all three" "$own_kex $own_hk $own_uk" "$(used 22441)"
check "...and what is stored for the host is its key type"   "$own_hk" "$(cut -d' ' -f2 $T/kh | head -1)"
check "...and a re-run asks nothing"                         OK "$(run 22441 "$(cat $T/kh)" $own_id 'echo OK')"
check "the other family's identity with -i: refused, saying which keys are used" "~unsupported key type ($own_hk keys are used)" "$(run 22441 "$own_kh" $oth_id 'echo OK')"
H=$T/home; mkdir -p $H/.ssh; cp $oth_id $H/.ssh/$oth_idf
check "only the other family's default identity file: not looked at, the error is about its own" "~$own_idf: No such file" "$(HOME=$H run 22441 "$own_kh" default 'echo OK')"
check "known_hosts has only the other family's key for the host: no key known, the question is asked (and refused here)" "~Host key verification failed" "$(run 22441 "$oth_kh" $own_id 'echo OK')"
check "server with only the other family's key exchange: said so, naming ours" "~the server has no $own_kex" "$(runy $p_nokex $own_id 'echo OK')"
check "server with only the other family's host key: said so, naming ours (sshd itself just closes the connection)" "~no host key algorithm in common: the server has no $own_hk" "$(run $p_nohk "$own_kh" $own_id 'echo OK')"
rk1() { : > $T/log_$1; printf '%s\n' "$2" > $T/kh
  "$MSSH" -p $1 -o UserKnownHostsFile=$T/kh -i $3 root@127.0.0.1 'head -c 3000000 /dev/zero | tr "\0" a' </dev/null 2>/dev/null | wc -c; }
check "re-key (3 MB through a server that re-keys every 64 KiB): all of it arrives" 3000000 "$(rk1 $p_rekey "$own_kh" $own_id)"
[ "$(grep 'KEXINIT sent' $T/log_$p_rekey | grep -vc preauth)" -gt 5 ] && check "...and the server re-keyed more than 5 times" yes yes || check "...and the server re-keyed more than 5 times" yes no
n=0; STRESS=${STRESS:-600}
for i in $(seq $STRESS); do [ "$(run 22441 "$own_kh" $own_id 'echo OK')" = OK ] && n=$((n+1)); done
check "$STRESS logins in a row: every shape of mpint (shared secret, r, s)" $STRESS "$n"
fi

echo "## known limitation (expected to fail)"
lim_kh=$ed; lim_id=id_ed25519; [ "$ALGS" = P384 ] && { lim_kh=$ec; lim_id=id_ecdsa; }
r=$(run 22446 "$lim_kh" $lim_id 'echo OK')
if [ "$r" = OK ]; then echo "  (unexpectedly works: mssh now has a post-quantum key exchange?)"
else echo "  EXPECTED-FAIL server that allows only mlkem768x25519-sha256: '$r'"; fi
echo; echo "SUMMARY: $pass/$((pass+fail)) passed"; [ $fail -eq 0 ]
