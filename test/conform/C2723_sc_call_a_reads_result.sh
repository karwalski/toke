#!/usr/bin/env bash
# C2723_sc_call_a_reads_result.sh -- `h()()` calls the function value a task
# yielded, and `sc mk(4)()` runs one as a task (stories 127.571, 127.713).
#
# WHY.  127.713 made a call's result callable where it stands, and releases a
# closure that was made for that one call.  127.571 made `h()` a read of a
# value the TASK owns until its block ends.  Read together carelessly, `h()()`
# would release the task's closure after the first call, and the next read, or
# the end of the block, would use freed memory.
#
# WHAT THIS CHECKS:
#   1. at -O0 and -O2: `h()()` and `h()(x)`, repeated; a task of a task's
#      result; functions yielding functions (`h()()()`); narrow, f64, str and
#      fallible results; a function value taken out of the block, returned from
#      inside it, and kept in an array after its task is gone; `sc mk(4)()`
#      and `sc fs.get(i)()`;
#   2. the same program under AddressSanitizer, inline, on 1 and on 8 workers:
#      no report.  A control that uses freed memory must be reported;
#   3. the closures are released: 400,000 blocks stay small.
#
# Negative control: 613fa47e (main) refuses `sc` with E9036; bfe748cc refuses
# a task that calls a call's result, E9036.  With the sc_handle_type line taken out of fnv_owned (llvm.c)
# part 2 reports heap-use-after-free.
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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2723_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
STDLIB_DIR="${STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
# 127.785: clang, not cc: the ASan part links tkc's .ll directly, and on Linux cc is gcc.
CC="${CC:-$(command -v clang || echo cc)}"
export ASAN_OPTIONS="detect_leaks=0:abort_on_error=0:exitcode=66"

echo "C2723: calling the function value a task yielded (127.571, 127.713)"
echo "-------------------------------------------------------------------"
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
f=mk(n:i64):(i64):i64{<fn(x:i64):i64{<x+n}};
f=mz(n:i64):():i64{<fn():i64{<n*10}};
f=m8(n:i64):(i64):u8{<fn(x:i64):u8{<(x+n) as u8}};
f=mf(k:f64):(f64):f64{<fn(x:f64):f64{<x*k}};
f=ms(n:i64):(str):str{<fn(s:str):str{<"\(s)\(n)"}};
f=m2(n:i64):():():i64{<fn():():i64{<fn():i64{<n+1}}};
f=me(n:i64):():i64!$e{if(n>5){<$e{c:n}};<fn():i64{<n+2}};
f=w0():i64{<70};
f=w1():i64{<71};
f=two(n:i64):i64!$e{sc{let h=sc me(n);let g=h()!$e;<g()+g()};<0};
f=out(n:i64):(i64):i64{sc{let h=sc mk(n);<h()};<fn(x:i64):i64{<0}};
f=main():i64{
  sc{
    let h=sc mk(4);
    let v=h()(1);let g=h();
    io.println("\(h()(3)) \(h()(30)) \(v+1) \(g(5)) \(g(6)) \(h()(7))")
  };
  sc{let h=sc mz(4);let k=sc h()();io.println("\(h()()) \(k()) \(h()())")};
  sc{let h=sc m2(6);let z=h()();io.println("\(h()()()) \(z()) \(h()()())")};
  sc{let h=sc m8(200);let v=h()(50);io.println("\(h()(50)) \(v) \(v+10) \(h()(50)+10)")};
  sc{let h=sc mf(2.5);let k=sc ms(5);io.println("\(h()(2.0)) \(k()("s")) \(k()("t"))")};
  sc{let a=sc mz(4)();let b=sc mk(2)(7);io.println("\(a()) \(b()) \(a())")};
  let fs=@(&w0;&w1;mz(8));
  sc{let a=sc fs.get(1)();let b=sc fs.get(2)();io.println("\(a()) \(b()) \(fs.get(2)())")};
  mt two(4){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  mt two(8){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.c)")};
  let p=mut.mk(0);
  let ks=mut.@(mk(100));
  sc{let h=sc mk(40);p=h();ks=ks.append(h());io.println("\(p(2)) \(h()(2))")};
  io.println("\(p(3)) \(ks.get(1)(4)) \(ks.get(0)(4)) \(out(9)(1))");
  <0
};
TOKE
cat > want <<'T'
7 34 6 9 10 11
40 40 40
7 7 7
250 250 4 4
5 s5 t5
40 9 40
71 80 80
ok 12
E 8
42 42
43 44 104 10
T
judge "h()(), h()()() and sc mk(4)()" a.tk

# asan_build <src.tk> <out>: the program from its own IR, every function marked
# sanitize_address, and the runtime, under AddressSanitizer
asan_build() {
  "${TKC}" --allow-all --emit-llvm "$1" --out as.ll >ll.out 2>&1 || return 1
  "${TKC}" --allow-all --emit-deps "$1" >deps.out 2>&1
  sed 's/^attributes #0 = {/attributes #0 = { sanitize_address/; s/^\(define .*\) nounwind {/\1 nounwind sanitize_address {/' as.ll > as2.ll
  # shellcheck disable=SC2046
  "${CC}" -std=c99 -D_GNU_SOURCE -g -O1 -fsanitize=address -w -Wno-override-module -I"${STDLIB_DIR}" -I/opt/homebrew/include \
    as2.ll $(sed -n '1,/^---/p' deps.out | grep '\.c$') -o "$2" -L/opt/homebrew/lib -lm -lpthread >cc.out 2>&1
}
cat > ctl.c <<'CEOF'
#include <stdlib.h>
int main(int c, char **v) { (void)v; volatile char *p = malloc(8); free((void *)p); return p[c]; }
CEOF
if ! "${CC}" -g -O0 -fsanitize=address -w ctl.c -o ctl >/dev/null 2>&1 || ! "${CC}" -x ir -c /dev/null -o ir.o >/dev/null 2>&1; then
  echo "  SKIP: ${CC} cannot build IR with -fsanitize=address here"
else
  ./ctl >/dev/null 2>&1
  if [ $? -eq 66 ]; then pass "control: a use after free is reported"; else fail "control: ASan reported nothing"; fi
  if ! asan_build a.tk as; then fail "ASan build: $(head -c 200 ll.out) $(head -c 400 cc.out)"
  else
    for n in 0 1 8; do
      TK_SC_WORKERS="${n}" ./as >got 2>asan.err; rc=$?
      if [ "${rc}" -eq 0 ] && cmp -s want got && ! grep -q 'ERROR: AddressSanitizer' asan.err; then
        pass "no ASan report, TK_SC_WORKERS=${n}"
      else fail "TK_SC_WORKERS=${n} rc=${rc} $(grep -m1 -A6 'ERROR: AddressSanitizer' asan.err | head -c 600) $(diff want got | head -c 200)"; fi
    done
  fi
fi

# Each block makes a closure, calls it and starts one more as a task: held,
# they would be 100 MB and more.
cat > m.tk <<'TOKE'
m=pm;
f=mk(k:i64):():i64{<fn():i64{<k}};
f=main():i64{
  let t=mut.0;
  lp(let j=0;j<400000;j=j+1){sc{let h=sc mk(j);let k=sc mk(1)();t=t+h()()+h()()-2*j+k()}};
  if(t==400000){<0};
  <1
};
TOKE
maxrss_kb() {   # BIN -> peak RSS in KiB, or empty
  if [ "$(uname)" = "Darwin" ]; then
    /usr/bin/time -l "$1" 2>&1 >/dev/null | awk '/maximum resident set size/{print int($1/1024)}'
  elif [ -x /usr/bin/time ]; then
    /usr/bin/time -v "$1" 2>&1 >/dev/null | awk -F': ' '/Maximum resident set size/{print $2}'
  fi
}
if ! "${TKC}" m.tk --out mb >m.out 2>&1; then fail "loop build: $(head -c 300 m.out)"
else
  export TK_SC_WORKERS=0
  ./mb; rc=$?; kb="$(maxrss_kb ./mb)"
  if [ "${rc}" -eq 0 ] && [ "${kb:-0}" -lt 20480 ]; then pass "400,000 blocks release their closures"
  else fail "400,000 blocks: rc=${rc}, ${kb} KiB"; fi
fi

echo ""
echo "C2723: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
