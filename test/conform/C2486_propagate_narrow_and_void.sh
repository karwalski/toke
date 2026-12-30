#!/usr/bin/env bash
# C2486_propagate_narrow_and_void.sh — `!` on a fallible call whose ok type is
# a narrow integer builds, and `!` on one that returns void propagates the
# failure (stories 127.681, 127.682; both found by 127.571's task thunks,
# whose body is a propagation).
#
# THE DEFECTS.  127.681: `bad(x)!$e` with `bad():u8!$e` in a function that
# itself returned a narrow integer emitted `ret i8* null` on the error path, so
# clang refused the module (E9003).  127.682: `fv(x)!$e` with
# `fv():void!$e` checked nothing at all, and the caller went on as if it had
# succeeded; a std `void!$e` call (sse.emitdata) was judged by its status
# word, 0 for ok, read the wrong way round: every success was re-raised and
# every failure ignored.
#
# WHAT THIS CHECKS: the ok and the error path of each, through one and two
# levels of `!`, and the payload an `mt` then reads.
#
# Negative control: on ebde33c0 check 1 fails to build (E9003), check 2 prints
# `after` and ok for each failure, check 3 exits on RT005.
#
# Story: 127.681, 127.682
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2486_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2486: '!' on narrow-integer and void fallible calls (127.681, 127.682)"
echo "-----------------------------------------------------------------------"
judge() {
  if ! "${TKC}" --allow-all "$2" -o prog >bld.out 2>&1; then
    fail "$1: build: $(grep -v '"warning"' bld.out | head -c 400)"; return; fi
  ./prog >got 2>&1; local rc=$?
  if [ "${rc}" -eq 0 ] && cmp -s want got; then pass "$1"
  else fail "$1: rc=${rc} $(diff want got | head -c 400)"; fi
}
cat > n.tk <<'TOKE'
m=n;
i=io:std.io;
t=$e{code:i64};
f=b8(x:i64):u8!$e{if(x<0){<$e{code:x}};<200 as u8};
f=b16(x:i64):i16!$e{if(x<0){<$e{code:x}};<(0-300) as i16};
f=b32(x:i64):i32!$e{if(x<0){<$e{code:x}};<(0-7) as i32};
f=p8(x:i64):u8!$e{let v=b8(x)!$e;<v};
f=p16(x:i64):i16!$e{<b16(x)!$e};
f=p32(x:i64):i32!$e{<b32(x)!$e};
f=w(x:i64):i64!$e{let v=b32(x)!$e;<(v as i64)+1};
f=main():i64{
  io.println(mt p8(1){$ok:v "\(v)";$err:e "err\(e.code)"});
  io.println(mt p8(0-1){$ok:v "\(v)";$err:e "err\(e.code)"});
  io.println(mt p16(1){$ok:v "\(v)";$err:e "err\(e.code)"});
  io.println(mt p16(0-2){$ok:v "\(v)";$err:e "err\(e.code)"});
  io.println(mt p32(1){$ok:v "\(v)";$err:e "err\(e.code)"});
  io.println(mt p32(0-3){$ok:v "\(v)";$err:e "err\(e.code)"});
  io.println(mt w(1){$ok:v "\(v)";$err:e "err\(e.code)"});
  io.println(mt w(0-4){$ok:v "\(v)";$err:e "err\(e.code)"});
  <0
};
TOKE
printf '200\nerr-1\n-300\nerr-2\n-7\nerr-3\n-6\nerr-4\n' > want
judge "u8, i16 and i32 results through '!'" n.tk

cat > v.tk <<'TOKE'
m=v;
i=io:std.io;
t=$e{code:i64};
f=fv(x:i64):void!$e{if(x<0){<$e{code:x}};io.println("fv \(x)")};
f=k(x:i64):void!$e{fv(x)!$e;io.println("after")};
f=j(x:i64):i64!$e{k(x)!$e;<x};
f=main():i64{
  io.println(mt k(1){$ok:o "ok";$err:e "err\(e.code)"});
  io.println(mt k(0-1){$ok:o "ok";$err:e "err\(e.code)"});
  io.println(mt j(2){$ok:o "ok\(o)";$err:e "err\(e.code)"});
  io.println(mt j(0-2){$ok:o "ok\(o)";$err:e "err\(e.code)"});
  <0
};
TOKE
printf 'fv 1\nafter\nok\nerr-1\nfv 2\nafter\nok2\nerr-2\n' > want
judge "a user void!\$e through one and two levels of '!'" v.tk

cat > s.tk <<'TOKE'
m=s;
i=io:std.io;
i=e:std.sse;
f=k(open:bool):i64!$sseerr{let c=$ssectx{id:0 as u64;open:open};e.emitdata(c;"hey")!$sseerr;<7};
f=main():i64{
  io.println(mt k(true){$ok:o "ok\(o)";$err:x "err \(x.msg)"});
  io.println(mt k(false){$ok:o "ok\(o)";$err:x "err \(x.msg)"});
  <0
};
TOKE
printf 'data: hey\n\nok7\nerr sse.emitdata: context is closed\n' > want
judge "a std void!\$e (sse.emitdata): ok goes on, a failure propagates" s.tk

echo ""
echo "C2486: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
