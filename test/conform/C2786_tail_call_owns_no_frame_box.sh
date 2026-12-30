#!/usr/bin/env bash
# C2786_tail_call_owns_no_frame_box.sh — no argument of a self tail call points into the frame it discards
# (127.748).
#
# THE FAULT.  127.236 gave `mk(..)` in `<go(mk(..);n-1)` (in go) a return slot, an
#   alloca of the calling frame.  A self tail call is `musttail`: the frame is
#   gone before the callee runs, so LLVM forbids passing it an alloca.  -O0 read
#   overwritten fields (64 for 55); -O1 and -O2 were right by luck.
#   AddressSanitizer does not see it, so the answers and the IR are compared.
# WHAT IS ASSERTED.
#   1. The direct form, the form through a `let`, a sum, and a function that
#      returns a record itself print the right values at -O0, -O1 and -O2.
#   2. In the IR, no function that makes a musttail call owns a return slot,
#      while a slot the discarded frame never hands over is still used.
#   3. Error payloads, arrays, strings and closures passed the same way are right.
#   4. A self tail call 1,000,000 deep finishes.
#
# Story: 127.748
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_tailbox_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
t=$q{a:i64;b:i64};
t=$s{$one:i64;$two:i64};
t=$bad{a:i64;b:i64};
f=mk(a:i64;b:i64):$q{<$q{a:a;b:b}};
f=ms(a:i64):$s{if(a%2==0){<$s{$two:a}};<$s{$one:a}};
f=direct(p:$q;s:i64;n:i64):i64{if(n==0){<s};<direct(mk(p.a+1;p.b+1);s+p.a;n-1)};
f=bound(p:$q;s:i64;n:i64):i64{if(n==0){<s};let r=mk(p.a+1;p.b+1);<bound(r;s+p.a;n-1)};
f=summ(p:$s;s:i64;n:i64):i64{
  let v=mt p {$one:x x;$two:y y*100};
  if(n==0){<s};
  let r=ms(n);
  <summ(r;s+v;n-1)
};
f=rec(p:$q;s:i64;n:i64):$q{if(n==0){<mk(s;p.b)};<rec(mk(p.a+1;p.b+1);s+p.a;n-1)};
f=chk(n:i64):i64!$bad{if(n>0){<$bad{a:n;b:n*10}};<n};
f=errs(p:$bad;s:i64;n:i64):i64{
  if(n==0){<s+p.a+p.b};
  let r=chk(n);
  mt r {$ok:v <v;$err:e <errs(e;s+p.a+p.b;n-1)}
};
f=arrs(p:@(i64);w:$str;s:i64;n:i64):i64{
  if(n==0){<s+w.len};
  <arrs(@(n;n+1);"x\(n)";s+p.get(0)+p.get(1);n-1)
};
f=clos(g:(i64):i64;s:i64;n:i64):i64{if(n==0){<s};<clos(fn(x:i64):i64{<x+n};s+g(1);n-1)};
f=main():i64{
  io.println("direct \(direct(mk(1;1);0;10))");
  io.println("bound \(bound(mk(1;1);0;10))");
  io.println("sum \(summ(ms(3);0;10))");
  let z=rec(mk(1;1);0;10);
  io.println("record \(z.a) \(z.b)");
  io.println("error \(errs($bad{a:0;b:0};0;10))");
  io.println("array \(arrs(@(0;0);"";0;10))");
  io.println("closure \(clos(fn(x:i64):i64{<x};0;10))");
  io.println("deep \(direct(mk(0;0);0;1000000))");
  <0
};
TOKE
# summ: 3, then ms(10)..ms(2): evens 10+8+6+4+2=30 at 100 each, odds 9+7+5+3=24
want='direct 55
bound 55
sum 3027
record 55 11
error 605
array 119
closure 64
deep 499999500000'
for o in -O0 -O1 -O2; do
    if "${TKC}" ${o} --out p${o} p.tk > b.log 2>&1; then
        got="$(./p${o} 2>&1)"; rc=$?
        if [ "${rc}" -eq 0 ] && [ "${got}" = "${want}" ]; then ok "${o}: exact output"
        else bad "${o}: rc=${rc}, output differs:"; diff <(printf '%s\n' "${want}") <(printf '%s\n' "${got}") | head -8 | sed 's/^/        /'; fi
    else bad "${o}: p.tk did not build"; grep -v '"warning"' b.log | head -3 | sed 's/^/        /'; fi
done

cat > ir.tk <<'TOKE'
m=p;
t=$q{a:i64;b:i64};
f=mk(a:i64;b:i64):$q{<$q{a:a;b:b}};
f=direct(p:$q;n:i64):i64{if(n==0){<p.a};<direct(mk(p.a+1;p.b);n-1)};
f=bound(p:$q;n:i64):i64{if(n==0){<p.a};let r=mk(p.a+1;p.b);<bound(r;n-1)};
f=kept(p:$q;n:i64):i64{if(n==0){<p.a};let r=mk(p.a+1;p.b);<kept(p;n-r.a)};
f=main():i64{<direct(mk(1;1);2)+bound(mk(1;1);2)+kept(mk(1;1);2)};
TOKE
if "${TKC}" --emit-llvm ir.tk --out ir.ll > ir.log 2>&1; then
    slots() { awk -v f="@p_$1(" '/^define /{on=index($0,f)>0} on && /127\.236 return slot/{n++} END{print n+0}' ir.ll; }
    tails() { awk -v f="@p_$1(" '/^define /{on=index($0,f)>0} on && /musttail call/{n++} END{print n+0}' ir.ll; }
    for f in direct bound; do
        if [ "$(tails $f)" = 1 ] && [ "$(slots $f)" = 0 ]; then ok "$f: a musttail call and no return slot"
        else bad "$f: $(tails $f) musttail calls, $(slots $f) return slots (want 1 and 0)"; fi
    done
    if [ "$(tails kept)" = 1 ] && [ "$(slots kept)" = 1 ]; then ok "kept: a box the call is not given keeps its slot"
    else bad "kept: $(tails kept) musttail calls, $(slots kept) return slots (want 1 and 1)"; fi
else bad "ir.tk did not lower"; fi

echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
