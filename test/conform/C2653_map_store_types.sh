#!/usr/bin/env bash
# C2653_map_store_types.sh -- `m.set(k;v)` is judged against the map's
# @(K:V): a wrong key or value type is E4031, no `fix` (story 127.670).
#
# THE DEFECT.  check_array_store_elem judged `a.set(0;"x")` on an @i64, and
# nothing judged a map store: `@("a":1).set("b";"x")` stored a str pointer
# where the readers load an i64, and an integer key on a str-keyed map
# reached the str hash and died at run time.
#
# Negative control: TKC=<a48914e2's toke> -- cases 1-7 red (rc=0); 8-9 green
# on both.
#
# Story: 127.670

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

# chk <src> -- "rc=<rc> <line>:<code>:<expected>:<got>... fix=<0|1>"
chk() {
    printf '%s\n' "$1" > c.tk
    "${TKC}" --check c.tk > c.out 2>&1; local rc=$?
    python3 - "${rc}" <<'PY'
import json, sys
rc = sys.argv[1]; parts = []; fix = 0
for l in open("c.out"):
    try: j = json.loads(l)
    except ValueError: continue
    if j.get("severity") != "error": continue
    parts.append("%s:%s:%s:%s" % (j["pos"]["line"], j["error_code"], j.get("expected", ""), j.get("got", "")))
    if "fix" in j: fix = 1
print(" ".join(["rc=" + rc] + parts + ["fix=%d" % fix]))
PY
}
msg() { python3 -c 'import json; print(json.loads(open("c.out").readline())["message"])' 2>/dev/null; }
# run <opt> <src> -- stdout with newlines as '|', or build-failed
run() {
    printf '%s\n' "$2" > r.tk; rm -f b
    if tk_build "${TKC}" --allow-all "$1" --out b r.tk >/dev/null 2>&1; then
        tk_run ./b 2>/dev/null | tr '\n' '|'
    else printf 'build-failed'; fi
}

one() { chk "m=a;
i=io:std.io;
$1
f=main():i64{<0};"; }

expect "1 a str value into an i64-valued map" \
  "$(one 'f=g():i64{let m=@("a":1);let n=m.set("b";"x");<n.len as i64};')" \
  "rc=1 3:E4031:i64:str fix=0"
expect "1b the message" "$(msg)" \
  "type mismatch: '.set' stores a 'str' into a map whose values are 'i64'"
expect "2 an integer key on a str-keyed mut map" \
  "$(one 'f=g():i64{let q=mut.@("a":1);q=q.set(2;3);<0};')" "rc=1 3:E4031:str:i64 fix=0"
expect "2b the message" "$(msg)" \
  "type mismatch: '.set' is given a key of type 'i64', but the map's keys are 'str'"
expect "3 both wrong: the key is reported, once" \
  "$(one 'f=g(m:@($str:i64)):i64{let n=m.set(2;"x");<0};')" "rc=1 3:E4031:str:i64 fix=0"
expect "4 no int -> float promotion (ADR-0004)" \
  "$(one 'f=g(m:@($str:f64)):i64{let n=m.set("k";1);<0};')" "rc=1 3:E4031:f64:i64 fix=0"
expect "5 a chained store is judged too" \
  "$(one 'f=g(m:@($str:i64)):i64{let n=m.set("k";1).set("j";"x");<0};')" "rc=1 3:E4031:i64:str fix=0"
expect "6 a literal that does not fit the value type" \
  "$(one 'f=g(m:@($str:u8)):i64{let n=m.set("k";300);<0};')" "rc=1 3:E4031:u8:i64 fix=0"
expect "7 an empty @() is an array, never a map" \
  "$(one 'f=g(m:@($str:@($str:i64))):i64{let n=m.set("k";@());<0};')" "rc=1 3:E4031:@(str:i64):@(?) fix=0"

for o in -O0 -O2; do
expect "8 control: matching stores, a narrowing literal, a widening u64 and an empty array ${o}" \
  "$(run "${o}" 'm=a;
i=io:std.io;
f=main():i64{
  let m=mut.@("a":1);m=m.set("b";2);m=m.set("c";m.len);
  let q=@("z":1 as u8);let r=q.set("k";200);
  let n=mut.@(1:"x");n=n.set(2;"y");
  let h0=@("k":@(1;2));let h=h0.set("j";@());
  let f0=@("k":1.5);let f=f0.set("j";2.5);
  io.println("\(m.getor("b";0)) \(m.getor("c";0)) \(r.len) \(n.getor(2;"-")) \(h.len) \(f.getor("j";0.0))");
  <0};')" "2 2 2 y 2 2.5|"
done

expect "9 control: an array store and an untyped map are judged as before" \
  "$(one 'f=g():i64{let m=mut.@();m=m.append(1);let a=@(1).set(0;"x");<0};')" "rc=1 3:E4031:i64:str fix=0"

echo "C2653: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
