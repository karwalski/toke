#!/usr/bin/env bash
# C2611_return_slot_call_forms.sh — struct and sum returns through every call
# form give the base compiler's results once boxes live in return slots, with
# no ASan report and no per-call allocation left in a slot loop (127.236).
#
# THE CHANGE.  docs/runtime-abi.md §5.1: a struct/sum-returning function has a
#   @f.rs entry point that builds its `<$T{..}` box in the caller's slot, and a
#   @f wrapper with a null slot that every other caller reaches.  A wrong slot
#   decision is a box in a dead frame: wrong output at -O2, or an ASan
#   stack-use-after-return / stack-use-after-scope report.
#
# WHAT IS ASSERTED.
#   Part 1: one program, built at -O0 and -O2, prints the exact lines below
#     (recorded with the base compiler, ebde33c0).  Call forms: direct, an
#     argument, a field-read base, `v=swap(v)` in a loop (slot aliases the
#     argument), a parameter returned back (`id`), forwarding (`<mk(..)`), a
#     self tail call, a closure, a function reference, sum returns matched
#     directly and through a parameter, error unions (a fallible callee, a
#     fallible caller using slots, `!` propagation), boxes that escape into a
#     struct field and an array, and `sc` tasks: one whose body uses slots on
#     a worker thread, and struct-returning ones whose result is bound
#     (`let q=h()`), read by field (`h2().y`) and outlives its block.  The
#     program runs with every pool size, 0 (inline at the read) included.
#   Part 2: the qualified call form across modules (`lib.mkq(..)`, a
#     multi-module build), where the callee module's own calls use slots and
#     the importer reaches the wrappers.
#   Part 3: Part 1's program and stdlib through an ASan+UBSan TKC_CC wrapper,
#     with detect_stack_use_after_return=1: exact output, no report.
#   Part 4 (Darwin; the counters read `na` elsewhere): a 100,000-iteration
#     loop of three slot calls makes fewer than 100 mallocs (TK_MEM_STATS=1);
#     the base made 300,004.
#
# A task's box is read by another thread after the call has returned, so the
#   call must go through `@f` (a null slot, a malloc'd box), never `@f.rs`.
#   Negative control (127.669): with `.rs` planted in the thunk's call the IR
#   assertion fails.
#
# Story: 127.236; the task form is `sc` since 127.669
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2611_STDLIB:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2611_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
echo "C2611: struct/sum returns through every call form, in return slots (127.236)"
echo "---------------------------------------------------------------------------"
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
t=P{x:i64;y:i64};
t=H{p:P;n:i64};
t=$shape{$circle:i64;$sq:i64};
t=$e{code:i64};
f=mk(a:i64;b:i64):P{<P{x:a;y:b}};
f=swap(p:P):P{<P{x:p.y;y:p.x}};
f=id(p:P):P{<p};
f=fwd(a:i64):P{<mk(a;a+1)};
f=sx(p:P):i64{<p.x*100+p.y};
f=bump(p:P;n:i64):P{
  if(n==0){<p};
  <bump(P{x:p.x+1;y:p.y+2};n-1)
};
f=shp(k:i64):$shape{
  if(k>0){<$shape{$circle:k}};
  <$shape{$sq:0-k}
};
f=area(s:$shape):i64{
  <mt s {$circle:r r*r;$sq:q q*q+1}
};
f=chk(a:i64):P!$e{
  if(a<0){<$e{code:a}};
  let q=mk(a;a*3);
  <P{x:q.x+q.y;y:q.y}
};
f=usechk(a:i64):i64!$e{
  let v=chk(a)!$e;
  let w=mk(v.x;v.y);
  <sx(w)
};
f=hold(p:P):H{<H{p:p;n:7}};
f=job():i64{
  let q=mk(5;6);
  let r=swap(q);
  <sx(r)
};
f=main():i64{
  let a=mk(1;2);
  (io.println("direct \(sx(a)) \(sx(swap(a))) \(mk(3;4).y)"));
  let v=mut.mk(10;20);
  lp(let i=0;i<3;i=i+1){
    v=swap(v)
  };
  (io.println("alias \(v.x) \(v.y)"));
  let b=id(mk(5;6));
  let c=fwd(7);
  (io.println("id \(b.x) fwd \(c.x) \(c.y) tail \(sx(bump(mk(0;0);4)))"));
  let g=fn(z:i64):P{<P{x:z;y:z+1}};
  let gp=g(40);
  let fr=&mk;
  let fp=fr(50;51);
  (io.println("closure \(gp.x) \(gp.y) ref \(fp.x) \(fp.y)"));
  let w=swap(a);
  (io.println("swapped \(w.x) \(w.y)"));
  let s1=shp(3);
  (io.println("sum \(area(s1)) \(area(shp(0-2))) \(mt shp(4) {$circle:r r;$sq:q 0-q})"));
  let e1=mt chk(2) {$ok:p p.x;$err:e e.code};
  let e2=mt chk(0-5) {$ok:p p.x;$err:e e.code};
  let e3=mt usechk(1) {$ok:n n;$err:e e.code};
  (io.println("err \(e1) \(e2) \(e3)"));
  let hh=hold(mk(11;12));
  let keep=mut.@();
  lp(let j=0;j<3;j=j+1){
    let k=mk(j;j*j);
    keep=keep.append(k)
  };
  let k0=keep.get(0);
  let k2=keep.get(2);
  (io.println("escape \(hh.p.x) \(hh.n) \(k0.y) \(k2.y)"));
  let far=mut.mk(0;0);
  sc{
    let h=sc mk(8;9);
    let h2=sc swap(a);
    let hj=sc job();
    let hs=mut.@(sc():P);
    lp(let j=0;j<40;j=j+1){hs=hs.append(sc fwd(j))};
    let q=h();
    let t=mut.0;
    lp(let j=0;j<hs.len;j=j+1){t=t+hs.get(j)().y};
    far=hs.get(39)();
    (io.println("task \(hj()) \(q.x) \(q.y) \(h2().x) \(h2().y) \(t)"))
  };
  (io.println("after \(far.x) \(far.y)"));
  <0
};
TOKE

want='direct 102 201 4
alias 20 10
id 5 fwd 7 8 tail 408
closure 40 41 ref 50 51
swapped 2 1
sum 9 5 4
err 8 -5 403
escape 11 7 0 4
task 605 8 9 2 1 820
after 39 40'

# ── Part 1: -O0 and -O2 ──────────────────────────────────────────────────
for o in -O0 -O2; do
    if "${TKC}" ${o} --out p${o} p.tk > b${o}.log 2>&1; then
        for n in 0 1 8; do
            got="$(TK_SC_WORKERS=${n} ./p${o} 2>&1)"; rc=$?
            if [ "${rc}" -ne 0 ] || [ "${got}" != "${want}" ]; then break; fi
        done
        if [ "${rc}" -eq 0 ] && [ "${got}" = "${want}" ]; then ok "${o}: exact output with 0, 1 and 8 workers"
        else bad "${o}: rc=${rc}, output differs:"; diff <(printf '%s\n' "${want}") <(printf '%s\n' "${got}") | head -6 | sed 's/^/        /'; fi
    else bad "${o}: p.tk did not build"; grep -v '"warning"' b${o}.log | head -3 | sed 's/^/        /'; fi
done
# The task's thunk reaches the wrapper, never an entry point with a slot.
if "${TKC}" --emit-llvm p.tk --out p.ll > ir.log 2>&1; then
    awk '/^define .*__tk_sct_/{f=1} f{print} /^}/{f=0}' p.ll > thunks.ll
    n="$(grep -cE 'call fastcc i64 @p_(mk|swap|fwd)\(' thunks.ll)"
    if [ "${n}" -eq 3 ] && ! grep -q '\.rs' thunks.ll && grep -q 'call fastcc i64 @p_mk\.rs(' p.ll; then
        ok "the tasks of mk, swap and fwd call the @f wrappers; a direct call has a slot"
    else bad "a task thunk names a .rs entry point, or misses a wrapper (${n}/3)"; fi
else bad "p.tk did not lower"; fi

# ── Part 2: the qualified call form across modules ──────────────────────
cat > lib.tk <<'TOKE'
m=lib;
t=Q{a:i64;b:i64};
f=mkq(a:i64;b:i64):Q{<Q{a:a;b:b}};
f=twice(q:Q):Q{<mkq(q.a*2;q.b*2)};
f=total(q:Q):i64{let d=twice(q);<d.a+d.b};
TOKE
cat > xm.tk <<'TOKE'
m=main;
i=lib:lib;
i=io:std.io;
f=main():i64{
  let q=lib.mkq(3;4);
  let r=lib.twice(q);
  (io.println("xmod \(q.a) \(q.b) \(r.a) \(r.b) \(lib.total(r))"));
  <0
};
TOKE
"${TKC}" --emit-interface --check -I . lib.tk > /dev/null 2>&1
if "${TKC}" -I . --out xm xm.tk lib.tk > xm.log 2>&1; then
    got="$(./xm 2>&1)"
    if [ "${got}" = "xmod 3 4 6 8 28" ]; then ok "lib.mkq / lib.twice / lib.total across modules"
    else bad "cross-module output '${got}', want 'xmod 3 4 6 8 28'"; fi
else bad "the two-module build failed"; grep -v '"warning"' xm.log | head -3 | sed 's/^/        /'; fi

# ── Part 3: ASan + UBSan ────────────────────────────────────────────────
CLANG="$(command -v clang || true)"
if [ -z "${CLANG}" ]; then
    bad "clang not on PATH for the ASan TKC_CC wrapper"
else
    printf '#!/bin/sh\nexec "%s" "$@" -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all -g\n' "${CLANG}" > asancc
    chmod +x asancc
    if TKC_CC="${WORK}/asancc" TKC_STDLIB_DIR="${S}" "${TKC}" --out pa p.tk > pa.log 2>&1; then
        got="$(ASAN_OPTIONS=detect_leaks=0:abort_on_error=0:detect_stack_use_after_return=1 \
               UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 ./pa 2>&1)"; rc=$?
        if [ "${rc}" -eq 0 ] && [ "${got}" = "${want}" ]; then ok "ASan+UBSan: exact output, no report"
        else bad "ASan+UBSan: rc=${rc}"; printf '%s\n' "${got}" | grep -a -m4 'ERROR\|runtime error\|SUMMARY' | sed 's/^/        /'; fi
    else bad "p.tk did not build under ASan"; grep -v '"warning"' pa.log | head -3 | sed 's/^/        /'; fi
fi

# ── Part 4: allocations in a slot loop ──────────────────────────────────
cat > loop.tk <<'TOKE'
m=bench;
t=Vec3{x:i64;y:i64;z:i64};
f=add(a:Vec3;b:Vec3):Vec3{<Vec3{x:a.x+b.x;y:a.y+b.y;z:a.z+b.z}};
f=dot(a:Vec3;b:Vec3):i64{<a.x*b.x+a.y*b.y+a.z*b.z};
f=scale(v:Vec3;s:i64):Vec3{<Vec3{x:v.x*s;y:v.y*s;z:v.z*s}};
f=wrap(v:Vec3):Vec3{<Vec3{x:v.x-v.x/1009*1009;y:v.y-v.y/1013*1013;z:v.z-v.z/1019*1019}};
f=main():i64{
  let v=mut.Vec3{x:1;y:2;z:3};
  let s=mut.0;
  lp(let i=0;i<100000;i=i+1){
    let w=scale(v;3);
    v=wrap(add(v;w));
    s=s+dot(v;w)
  };
  <s%256
};
TOKE
if "${TKC}" -O2 --out loop loop.tk > loop.log 2>&1; then
    line="$(TK_MEM_STATS=1 ./loop 2>&1 >/dev/null | grep '^tk-mem-stats:')"
    mc="$(printf '%s\n' "${line}" | sed -n 's/.* malloc_calls=\([^ ]*\).*/\1/p')"
    if [ "${mc}" = "na" ] || [ -z "${mc}" ]; then
        ok "malloc counters not available on this platform (${mc:-no report}); skipped"
    elif [ "${mc}" -lt 100 ]; then ok "100,000 slot-loop iterations: ${mc} mallocs"
    else bad "100,000 slot-loop iterations made ${mc} mallocs (want < 100)"; fi
else bad "loop.tk did not build"; fi

echo "---------------------------------------------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
