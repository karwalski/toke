#!/usr/bin/env bash
# C2485_sc_sharing_tsan.sh — sc tasks share arrays, maps, strings and closures
# with their parent and each other without a data race (story 127.571;
# ADR-0017 D5.4, proof obligations O1 and O2; memory-model 3.2).
#
# WHY.  O1: a binding passed to a task is aliased by it, so the parent's
# append and `.set` may not write in place while the task reads.  O2: the
# counts two threads change at once are changed atomically.
#
# WHAT THIS CHECKS: a program whose parent appends to and stores into the
# array and map its running tasks read, whose tasks share a closure and raise
# errors, is built from its own IR (every function marked sanitize_thread) and
# the runtime under ThreadSanitizer: no report, and the right output.  A
# control program with a deliberate race must be reported, or the check says
# nothing.  SKIPPED, with a notice, where the compiler has no TSan runtime.
#
# Negative control: with NODE_SC_TASK_EXPR removed from la_bad_use (llvm.c)
# the parent's append writes the block the tasks read, and TSan reports it.
#
# Story: 127.571
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
STDLIB_DIR="${STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
# 127.785: clang, not cc: this links tkc's .ll directly, and on Linux cc is gcc.
CC="${CC:-$(command -v clang || echo cc)}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2485_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2485: values shared with sc tasks under ThreadSanitizer (127.571)"
echo "------------------------------------------------------------------"
cat > ctl.c <<'CEOF'
#include <pthread.h>
int g;
static void *r(void *a) { for (int i = 0; i < 1000; i++) g++; return a; }
int main(void) { pthread_t t; pthread_create(&t, 0, r, 0); r(0); pthread_join(t, 0); return 0; }
CEOF
if ! "${CC}" -g -O0 -fsanitize=thread ctl.c -o ctl -lpthread >/dev/null 2>&1; then
  echo "  SKIP: ${CC} cannot link -fsanitize=thread here"; exit 0; fi
TSAN_OPTIONS="exitcode=66 abort_on_error=0" ./ctl >/dev/null 2>&1
if [ $? -eq 66 ]; then pass "control: a deliberate race is reported"; else fail "control: TSan reported nothing"; fi

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
t=$e{code:i64;why:str};
f=sum(a:@i64):i64{let t=mut.0;lp(let k=0;k<20;k=k+1){lp(let i=0;i<a.len;i=i+1){t=t+a.get(i)}};<t};
f=msum(a:@(str:i64)):i64{let t=mut.0;lp(let k=0;k<50;k=k+1){t=t+a.getor("a";0)+a.len};<t};
f=grow(a:@i64):@i64{let b=mut.a;lp(let i=0;i<20;i=i+1){b=b.append(i)};<b};
f=bad(i:i64):i64!$e{if(i%2==1){<$e{code:i;why:"odd \(i)"}};<i};
f=app(g:(i64):i64;x:i64):i64{<g(x)};
f=main():i64{
  let ok=mut.0;
  lp(let r=0;r<10;r=r+1){
    let b=mut.@();lp(let i=0;i<50;i=i+1){b=b.append(i)};
    let n=mut.@("a":1;"b":2);
    let add=fn(q:i64):i64{<q+r};
    sc{
      let h=sc sum(b);let h2=sc sum(b);let hm=sc msum(n);let g=sc grow(b);
      let c1=sc add(1);let c2=sc app(add;2);
      let e1=sc bad(3);let e2=sc bad(5);
      lp(let i=0;i<20;i=i+1){b=b.append(i);b=b.set(0;77);n=n.set("a";i);n=n.set("k\(i)";i)};
      let v1=mt e1(){$ok:v 0;$err:e e.code};let v2=mt e2(){$ok:v 0;$err:e e.code};
      if(h()==24500&&h2()==24500&&hm()==150&&g().len==70&&c1()==r+1&&c2()==r+2&&v1==3&&v2==5){ok=ok+1};
    };
  };
  io.println("\(ok)");
  <0
};
TOKE
"${TKC}" --emit-llvm p.tk -o p.ll >ll.out 2>&1
"${TKC}" --emit-deps p.tk >deps.out 2>&1
sed 's/^attributes #0 = {/attributes #0 = { sanitize_thread/; s/^\(define .*\) nounwind {/\1 nounwind sanitize_thread {/' p.ll > pt.ll
srcs="$(sed -n '1,/^---/p' deps.out | grep '\.c$' | tr '\n' ' ')"
# 127.785: the link flags the program asks for, and tkc's own C settings; strptime
# and others are hidden by glibc's headers without _GNU_SOURCE.
libs="$(sed '1,/^---/d' deps.out | tr '\n' ' ')"
# shellcheck disable=SC2086
if ! "${CC}" -std=c99 -D_GNU_SOURCE -g -O1 -fsanitize=thread -w -Wno-override-module -I"${STDLIB_DIR}" -I/opt/homebrew/include \
     pt.ll ${srcs} -o pt -L/opt/homebrew/lib ${libs} -lm -lpthread >cc.out 2>&1; then
  fail "TSan build: $(head -c 200 ll.out) $(head -c 400 cc.out)"
else
  for n in "" 3; do
    TK_SC_WORKERS="${n}" TSAN_OPTIONS="exitcode=66 abort_on_error=0" ./pt >got 2>tsan.out; rc=$?
    if [ "${rc}" -eq 0 ] && [ "$(cat got)" = 10 ] && ! grep -q 'WARNING: ThreadSanitizer' tsan.out; then
      pass "no race reported, 10 of 10 rounds right, TK_SC_WORKERS='${n}'"
    else fail "TK_SC_WORKERS='${n}' rc=${rc} got=$(cat got) $(grep -A12 'WARNING' tsan.out | head -c 900)"; fi
  done
fi

echo ""
echo "C2485: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
