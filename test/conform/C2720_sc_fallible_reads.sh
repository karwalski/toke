#!/usr/bin/env bash
# C2720_sc_fallible_reads.sh — `h()` of a fallible task behaves in `!`, `mt`
# and a later `r!$e` exactly as the direct call does, for the result shapes
# whose raise and return were fixed on two branches at once (stories 127.571,
# 127.637, 127.664, 127.665, 127.681, 127.682, 127.683, 127.700, 127.722).
#
# WHY.  127.571 (sc lowering) and waves HH/II (`!` on narrow, void and bound
# unions; error boxes of their own) both rewrote the propagation and the
# error-box code.  This is the program that would show either half lost.
#
# WHAT THIS CHECKS, with 0, 1 and 8 workers, the same text each time:
#   1. tasks of `str!$str` and `i64!$i64` (the ok value and the raised one,
#      an error of 0 included);
#      `let r=h(); r!$e` and `h()!$e` on void and u8 results, and on a std
#      void union (sse.emitdata); a sum error's payloads by variant;
#   2. an `$err:e` binding, and `e.msg`, passed to a task in a loop: each
#      task sees its own error although the starting thread raises five more;
#   3. the same for std.toml's errors, whose messages live in the runtime's
#      buffer, with the tasks sleeping while 60 later errors are raised.
#
# Negative control: d33336ae stops at E9036, and 127.571's own branch before
# the merge (35ade737) stops part 1 at RT005: there `r!$e` on a bound void
# union read the filler (127.665).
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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2720_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2720: a fallible task's h() propagates and matches as the call does (127.571)"
echo "------------------------------------------------------------------------------"
# judge <label> <src> : ./want is the expected text
judge() {
  local label="$1" src="$2" n rc
  if ! "${TKC}" --allow-all "${src}" -o prog >bld.out 2>&1; then
    fail "${label}: build: $(grep -v '"warning"' bld.out | head -c 400)"; return; fi
  for n in 0 1 8; do
    TK_SC_WORKERS="${n}" ./prog >got 2>&1; rc=$?
    if [ "${rc}" -ne 0 ] || ! cmp -s want got; then
      fail "${label}: TK_SC_WORKERS=${n} rc=${rc}: $(diff want got | head -c 400)"; return; fi
  done
  pass "${label}"
}

cat > a.tk <<'TOKE'
m=pa;
i=io:std.io;
i=s:std.str;
i=sse:std.sse;
t=$e{code:i64;msg:str};
t=$v{$bad:str;$num:i64};
f=tt(x:i64):str!$str{if(x<0){<$err("neg")};<"ok \(x)"};
f=nn(x:i64):i64!$i64{if(x<0){<$err(0)};<x};
f=rr(x:i64):$e!$e{if(x<0){<$err($e{code:9;msg:"m9"})};<$e{code:x;msg:"m\(x)"}};
f=vv(x:i64):void!$e{if(x<0){<$e{code:x;msg:"v\(x)"}}};
f=u8f(x:i64):u8!$e{if(x<0){<$e{code:x;msg:"u"}};<200 as u8};
f=sv(x:i64):bool!$v{if(x==1){<$v{$bad:"b\(x)"}};if(x==2){<$v{$num:77}};<false};
f=show(e:$e):str{<"\(e.code):\(e.msg)"};
f=bad(x:i64):i64!$e{<$e{code:x;msg:"b\(x)"}};
f=wv(x:i64):i64!$e{sc{let h=sc vv(x);let r=h();r!$e;h()!$e};<5};
f=wu(x:i64):u8!$e{let q=mut.0 as u8;sc{let h=sc u8f(x);let r=h();q=r!$e};<q};
f=em(o:bool):i64!$sseerr{let c=$ssectx{id:1;open:o};sc{let h=sc sse.emitdata(c;"x");h()!$sseerr};<1};
f=main():i64{
  sc{
    let a=sc tt(3);let b=sc tt(0-3);let c=sc nn(0);let d=sc nn(0-1);
    mt a(){$ok:v io.println("A \(v)");$err:e io.println("AE \(e)")};
    mt b(){$ok:v io.println("B \(v)");$err:e io.println("BE \(e)")};
    mt c(){$ok:v io.println("C \(v)");$err:e io.println("CE \(e)")};
    mt d(){$ok:v io.println("D \(v)");$err:e io.println("DE \(e)")};
  };
  mt wv(1){$ok:v io.println("wv \(v)");$err:e io.println("wv E \(e.msg)")};
  mt wv(0-1){$ok:v io.println("wv \(v)");$err:e io.println("wv E \(e.msg)")};
  mt wu(1){$ok:v io.println("wu \(v)");$err:e io.println("wu E \(e.msg)")};
  mt wu(0-7){$ok:v io.println("wu \(v)");$err:e io.println("wu E \(e.code)")};
  mt em(false){$ok:v io.println("em \(v)");$err:e io.println("em E \(e.msg)")};
  mt em(true){$ok:v io.println("em \(v)");$err:e io.println("em E \(e.msg)")};
  sc{
    let hs=mut.@(sc():str);
    lp(let i=1;i<6;i=i+1){
      hs=mt bad(i){$ok:v hs;$err:e hs.append(sc show(e))};
    };
    lp(let i=0;i<hs.len;i=i+1){io.println(hs.get(i)())};
  };
  sc{
    let hs=mut.@(sc():str);
    lp(let i=1;i<4;i=i+1){
      let r=bad(i);
      hs=mt r{$ok:v hs;$err:e hs.append(sc s.concat(e.msg;"!"))};
    };
    lp(let i=0;i<hs.len;i=i+1){io.println(hs.get(i)())};
  };
  sc{
    let hs=mut.@(sc():bool!$v);
    lp(let i=1;i<4;i=i+1){hs=hs.append(sc sv(i))};
    lp(let i=0;i<hs.len;i=i+1){mt hs.get(i)(){$ok:v io.println("sv \(v)");$err:e mt e{$bad:m io.println("bad \(m)");$num:n io.println("num \(n)")}}};
  };
  <0
};
TOKE
cat > want <<'T'
A ok 3
BE neg
C 0
DE 0
wv 5
wv E v-1
wu 200
wu E -7
em E sse.emitdata: context is closed
data: x

em 1
1:b1
2:b2
3:b3
4:b4
5:b5
b1!
b2!
b3!
bad b1
num 77
sv false
T
judge "str!\$str, i64!\$i64, void, u8 and sum errors; \$err:e passed to tasks" a.tk

cat > b.tk <<'TOKE'
m=po;
i=io:std.io;
i=toml:std.toml;
i=s:std.str;
i=time:std.time;
f=slow(m:str;n:i64):str{time.sleepms(n);<"[\(m)]"};
f=pp(e:$tomlerr;n:i64):str{time.sleepms(n);<"P \(e.msg)"};
f=load(q:str):str!$tomlerr{let v=toml.load(q)!$tomlerr;<"ok"};
f=main():i64{
  sc{
    let hs=mut.@(sc():str);
    lp(let i=0;i<20;i=i+1){
      hs=mt toml.load("a=1\nx\(i) y"){$ok:v hs;$err:e hs.append(sc pp(e;5))};
      hs=mt toml.load("a=1\n\nz\(i) y"){$ok:v hs;$err:e hs.append(sc slow(e.msg;3))};
      let r=load("q\(i) =");
      hs=mt r{$ok:v hs;$err:e hs.append(sc pp(e;1))};
    };
    lp(let i=0;i<hs.len;i=i+1){io.println(hs.get(i)())};
  };
  <0
};
TOKE
for i in 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19; do
  printf "P line 2: expect '='\n[line 3: expect '=']\nP line 1: missing value\n"
done > want
judge "60 std.toml errors passed to sleeping tasks" b.tk

echo ""
echo "C2720: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
