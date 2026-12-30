#!/usr/bin/env bash
# C2724_fallible_fnval_result_type.sh -- a `T!E` function called through a value
# returns a T in T's own register, and its result has T's width when bound
# (stories 127.730, 127.713).
#
# THE DEFECT.  The indirect call took its return type from the function value's
# type and had no answer for an error union, so a callee returning f64, f32,
# bool or a narrow integer beside an error was called as one returning an i64:
# `let g=gs.get(0);let z=mt g(0){$ok:v v;$err:e 0.0}` printed 0 at -O0 and the
# bits of 1.5 at -O2 for an ok 1.5, and a u8 of 250 printed 4294967290.  A
# function bound by name (`let g=&f`) knows its callee and was right.
#
# Separately, `let v=mk(200)(50)` left v untyped (127.713), so a u8 of 250
# printed -6; so did the `$ok` binding of `mt fs.get(0)(0)`.
#
# WHAT THIS CHECKS, at -O0 and -O2: f64, f32, bool, str, record, array, void,
# i64, u8, u16, i8 and u32 results, ok and error, through an element called
# where it stands and through a binding of one, by `!`, `mt` and `let`.
#
# Negative control: 613fa47e and 67040b26 (the merge without the two fixes)
# fail at both levels.
#
# Story: 127.730
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2724_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2724: a fallible function called through a value (127.730, 127.713)"
echo "--------------------------------------------------------------------"
# judge <label> <file> : ./want is the expected text, at -O0 and -O2
judge() {
  local label="$1" src="$2" o rc
  for o in -O0 -O2; do
    rm -f prog
    if ! "${TKC}" --allow-all "${o}" "${src}" --out prog >bld.out 2>&1; then
      fail "${label} ${o}: build: $(grep -v '"warning"' bld.out | head -c 400)"; continue; fi
    ./prog >got 2>&1; rc=$?
    if [ "${rc}" -ne 0 ] || ! cmp -s want got; then
      fail "${label} ${o}: rc=${rc}: $(diff want got | head -c 500)"
    else pass "${label} ${o}"; fi
  done
}

cat > a.tk <<'TOKE'
m=pa;
i=io:std.io;
t=$e{c:i64};
t=$r{a:i64;b:str};
f=f8(x:i64):f64!$e{if(x>2){<$e{c:x}};<1.5};
f=f4(x:i64):f32!$e{if(x>2){<$e{c:x}};<2.5 as f32};
f=fb(x:i64):bool!$e{if(x>2){<$e{c:x}};<x==1};
f=fs(x:i64):str!$e{if(x>2){<$e{c:x}};<"s\(x)"};
f=fv(x:i64):void!$e{if(x>2){<$e{c:x}};io.println("void \(x)")};
f=fi(x:i64):i64!$e{if(x>2){<$e{c:x}};<x};
f=u1(x:i64):u8!$e{if(x>2){<$e{c:x}};<(250+x) as u8};
f=u2(x:i64):u16!$e{if(x>2){<$e{c:x}};<65000 as u16};
f=i1(x:i64):i8!$e{if(x>2){<$e{c:x}};<(0-6) as i8};
f=u4(x:i64):u32!$e{if(x>2){<$e{c:x}};<4000000000 as u32};
f=fr(x:i64):$r!$e{if(x>2){<$e{c:x}};<$r{a:x;b:"b\(x)"}};
f=fa(x:i64):@(i64)!$e{if(x>2){<$e{c:x}};<@(x;7)};
f=m8(n:i64):(i64):u8{<fn(x:i64):u8{<(x+n) as u8}};
f=go(n:i64):i64!$e{
  let a=@(&f8);let a4=@(&f4);let b=@(&fb);let c=@(&fs);let d=@(&fv);let g=@(&fi);
  let u=@(&u1);let u6=@(&u2);let s=@(&i1);let w=@(&u4);let r=@(&fr);let l=@(&fa);
  io.println("\(a.get(0)(1)!$e) \(a4.get(0)(1)!$e) \(b.get(0)(1)!$e) \(b.get(0)(2)!$e) \(c.get(0)(1)!$e) \(g.get(0)(0)!$e)");
  io.println("\(u.get(0)(0)!$e) \(u6.get(0)(0)!$e) \(s.get(0)(0)!$e) \(w.get(0)(0)!$e)");
  d.get(0)(1)!$e;
  let q=r.get(0)(2)!$e;let k=l.get(0)(2)!$e;
  io.println("\(q.a) \(q.b) \(k.len) \(k.get(1))");
  let x=a.get(0);let y=x(1)!$e;let z=mt x(0){$ok:v v;$err:e 0.0};
  let xb=b.get(0);let yb=mt xb(2){$ok:v v;$err:e true};
  io.println("\(y+1.0) \(z) \(yb)");
  let xu=u.get(0);let yu=mt xu(0){$ok:v v;$err:e 0};let zu=mt u.get(0)(1){$ok:v v;$err:e 0};
  io.println("\(yu) \(yu+10) \(zu) \(zu+10)");
  mt u.get(0)(0){$ok:v io.println("ok \(v) \(v+10)");$err:e io.println("E \(e.c)")};
  mt a.get(0)(9){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  mt b.get(0)(9){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  mt d.get(0)(9){$ok:v io.println("ok");$err:e io.println("E \(e.c)")};
  mt u.get(0)(9){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  a.get(0)(n)!$e;
  <1
};
f=main():i64{
  mt go(1){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  mt go(5){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  let v=m8(200)(50);
  io.println("\(v) \(v+10) \(m8(200)(50)+10)");
  <0
};
TOKE
one='1.5 2.5 true false s1 0
250 65000 -6 4000000000
void 1
2 b2 2 7
2.5 1.5 false
250 4 251 5
ok 250 4
E 9
E 9
E 9
E 9'
printf '%s\nok 1\n%s\nE 5\n250 4 4\n' "${one}" "${one}" > want
judge "every result type, in place and bound" a.tk

echo ""
echo "C2724: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
