#!/usr/bin/env bash
# C2722_sc_read_keeps_unsigned.sh -- a task's unsigned narrow result keeps its
# sign and its width however `h()` is read (stories 127.571, 127.632).
#
# WHY.  `h()!$e` of a u8 of 250 printed -6: `!` widened every narrow result by
# its sign bit.  127.632 fixed that for a direct call on one branch while
# 127.571 added the read of a task's handle on another; only the two together
# have both, and no test on either pinned the read.
#
# WHAT THIS CHECKS, at -O0 and -O2: for u8, u16 and u32 results, fallible and
# not, `h()!$e` in place, bound, through `let r=h();r!$e`, by `mt` and widened
# to an i64 result, and that arithmetic on each wraps at the type's width; an
# i8 beside them stays negative; the error of each still arrives, and a u8
# error is one too (127.721 (a)).
#
# Negative control: bfe748cc (127.571-572 before the merge) crashes in same(),
# and without it prints -6, -536 and -294967296; 613fa47e (main) refuses `sc`
# with E9036.
#
# Story: 127.571
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2722_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2722: a task's unsigned narrow result read by h() (127.571, 127.632)"
echo "---------------------------------------------------------------------"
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
f=a8(x:i64):u8!$e{if(x>2){<$e{c:x}};<(250+x) as u8};
f=a16(x:i64):u16!$e{if(x>2){<$e{c:x}};<65000 as u16};
f=a32(x:i64):u32!$e{if(x>2){<$e{c:x}};<4000000000 as u32};
f=s8(x:i64):i8!$e{if(x>2){<$e{c:x}};<(0-6) as i8};
f=p8(x:i64):u8{<250 as u8};
f=wide(x:i64):i64!$e{sc{let h=sc a8(x);let q=h()!$e;<q};<0};
f=same(x:i64):u8!$e{sc{let h=sc a8(x);<mt h(){$ok:v v;$err:e e}};<0};
f=e8(x:i64):i64!u8{if(x>2){<$err(200 as u8)};<x};
f=all():i64!$e{
  sc{
    let h=sc a8(0);
    let q=h()!$e;let w=h()!$e+100;
    io.println("\(q) \(h()!$e) \(w) \(q+100)");
    let r=h();let z=r!$e;
    io.println("\(z) \(z+10)");
    let y=mt h(){$ok:v v;$err:e 0};
    io.println("\(y) \(y+10)");
    let g=sc p8(0);let j=g();
    io.println("\(g()) \(j) \(g()+10) \(j+10)")
  };
  sc{let h=sc a16(0);let q=h()!$e;io.println("\(h()!$e) \(q) \(q+1000)")};
  sc{let h=sc a32(0);let q=h()!$e;io.println("\(h()!$e) \(q) \(q+1000000000)")};
  sc{let h=sc s8(0);let q=h()!$e;io.println("\(h()!$e) \(q)")};
  sc{let h=sc e8(7);io.println(mt h(){$ok:v "ok";$err:e "\(e) \(e+100) \(~e)"})};
  <0
};
f=main():i64{
  mt all(){$ok:v io.println("ok");$err:e io.println("E \(e.c)")};
  mt wide(1){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  mt wide(7){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  mt same(1){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  mt same(8){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  <0
};
TOKE
cat > want <<'T'
250 250 94 94
250 4
250 4
250 250 4 4
65000 65000 464
4000000000 4000000000 705032704
-6 -6
200 44 55
ok
ok 251
E 7
ok 251
E 8
T
judge "u8, u16, u32 and i8 results, read every way" a.tk

echo ""
echo "C2722: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
