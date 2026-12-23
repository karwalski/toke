#!/usr/bin/env bash
# C2610_return_slot_sites.sh — which call sites build a struct/sum box in a
# return slot owned by the caller, and which keep the malloc'd box (127.236).
#
# THE CHANGE.  A same-module, non-fallible function returning a struct or sum
#   is emitted as @f.rs(i8* slot, ...) (the body) plus @f(...), a wrapper that
#   passes a null slot.  A `<$T{..}` return of the function's own type builds
#   its box in the slot when there is one (@__tk_rs_box), malloc otherwise.
#   A call site passes a slot (an alloca of its frame) only when the box
#   cannot outlive the frame or reach a second name: docs/runtime-abi.md §5.1.
#
# WHAT IS ASSERTED (--emit-llvm, one caller function per pattern).
#   Slot: a let read only by field, an argument at a read-only parameter, the
#     base of a field read, a `mut` rebound by `v=swap(v)`, a sum `mt`
#     scrutinee, a let inside a fallible function, and `<mk(a)` forwarding
#     the caller's own slot.
#   Heap (the call goes to the @f wrapper): the let is returned, copied into
#     another name, stored in a struct literal, appended to an array,
#     captured by a closure, passed to a parameter that returns it (`id`);
#     a fallible callee; an indirect call through a function value.
#   Shape: every @f wrapper passes `i8* null`; a .rs body writes its box with
#     every field value computed before the first store.
#   The program's exit status is the base compiler's (22).
#
# Negative control (measured 2026-12-23, scratch tkc whose rs_bad() always
#   answered "no bad use"): this script fails 7 rows (hRet, hAlias, hLit, hArr,
#   hClos, hRetParam and the exit status, 8 for 22; hFallible and hRef do not
#   depend on the analysis), and C2611 fails Parts 1 and 3: the boxes appended
#   to an array share one slot, so `escape 11 7 0 4` prints `escape 11 7 4 4`.
#   Against the base ebde33c0 this script fails 10 rows (no entry points) and
#   C2611 fails the task-wrapper row and Part 4 (300,004 mallocs).
#
# Story: 127.236
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2610_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
echo "C2610: return-slot call sites -- slot where the box cannot escape, heap otherwise (127.236)"
echo "--------------------------------------------------------------------------------------------"
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

cat > p.tk <<'TOKE'
m=p;
t=P{x:i64;y:i64};
t=H{p:P;n:i64};
t=$shape{$circle:i64;$sq:i64};
t=$e{code:i64};
f=mk(a:i64):P{<P{x:a;y:a+1}};
f=swap(p:P):P{<P{x:p.y;y:p.x}};
f=id(p:P):P{<p};
f=sx(p:P):i64{<p.x+p.y};
f=shp(k:i64):$shape{<$shape{$circle:k}};
f=chk(a:i64):P!$e{<P{x:a;y:a}};
f=sLet(a:i64):i64{let q=mk(a);<q.x+q.y};
f=sArg(a:i64):i64{<sx(mk(a))};
f=sField(a:i64):i64{<mk(a).y};
f=sMut(a:i64):i64{
  let v=mut.mk(a);
  lp(let i=0;i<3;i=i+1){v=swap(v)};
  <v.x
};
f=sFwd(a:i64):P{<mk(a)};
f=sSum(a:i64):i64{<mt shp(a) {$circle:r r;$sq:q q}};
f=sErr(a:i64):i64!$e{let q=mk(a);<q.x};
f=hRet(a:i64):P{let q=mk(a);<q};
f=hAlias(a:i64):i64{let q=mk(a);let r=q;<r.x};
f=hLit(a:i64):i64{let q=mk(a);let h=H{p:q;n:1};<h.p.x};
f=hArr(a:i64):i64{let q=mk(a);let xs=mut.@();xs=xs.append(q);<xs.len};
f=hClos(a:i64):i64{let q=mk(a);let g=fn():i64{<q.x};<g()};
f=hRetParam(a:i64):i64{<sx(id(mk(a)))};
f=hFallible(a:i64):i64{<mt chk(a) {$ok:p p.x;$err:e e.code}};
f=hRef(a:i64):i64{let g=&mk;let q=g(a);<q.x};
f=main():i64{
  <sLet(1)+sArg(1)+sField(1)+sMut(1)+sFwd(1).x+sSum(1)+hRet(1).x+hAlias(1)+hLit(1)+hArr(1)+hClos(1)+hRetParam(1)+hFallible(1)+hRef(1)
};
TOKE

if ! "${TKC}" --emit-llvm p.tk --out p.ll > ir.log 2>&1; then
    bad "p.tk did not lower"; grep -v '"warning"' ir.log | head -4 | sed 's/^/        /'
    echo "Results: ${PASS} passed, ${FAIL} failed"; exit 1
fi

body() {   # $1 = toke function name: its .rs body or its plain body
    awk -v f="$1" '$0 ~ "^define .*@p_"f"(\\.rs)?\\(" {on=1} on {print} on && /^}/ {on=0}' p.ll
}
nslot()  { body "$1" | grep -cE 'call fastcc i64 @p_[A-Za-z]+\.rs\(i8\* %t[0-9]+'; }
nfwd()   { body "$1" | grep -cE 'call fastcc i64 @p_[A-Za-z]+\.rs\(i8\* %__rs\.arg'; }
nplain() { body "$1" | grep -cE 'call fastcc i64 @p_(mk|swap|shp|id|chk)\('; }
expect() {   # name slot fwd plain why
    local s f p; s=$(nslot "$1"); f=$(nfwd "$1"); p=$(nplain "$1")
    if [ "$s" = "$2" ] && [ "$f" = "$3" ] && [ "$p" = "$4" ]; then ok "$1: $5"
    else bad "$1: $5 -- want slot=$2 fwd=$3 heap=$4, got slot=$s fwd=$f heap=$p"; fi
}
expect sLet      1 0 0 "a let read only by field owns a slot"
expect sArg      1 0 0 "an argument at a read-only parameter owns a slot"
expect sField    1 0 0 "the base of a field read owns a slot"
expect sMut      2 0 0 "a mut rebound by v=swap(v) and its init own slots"
expect sFwd      0 1 0 "<mk(a) forwards the caller's slot"
expect sSum      1 0 0 "a sum mt scrutinee owns a slot"
expect sErr      1 0 0 "a let inside a fallible function owns a slot"
expect hRet      0 0 1 "a returned let keeps the heap box"
expect hAlias    0 0 1 "a let copied into another name keeps the heap box"
expect hLit      0 0 1 "a let stored in a struct literal keeps the heap box"
expect hArr      0 0 1 "a let appended to an array keeps the heap box"
expect hClos     0 0 1 "a let captured by a closure keeps the heap box"
expect hRetParam 1 0 1 "an argument at a parameter that returns it keeps the heap box (id's own result: slot)"
expect hFallible 0 0 1 "a fallible callee has no slot entry point"
if body hRef | grep '\.rs(' >/dev/null; then bad "hRef: an indirect call named a .rs entry point"
else ok "hRef: a call through a function value uses the wrapper"; fi

# Every wrapper passes a null slot; no .rs entry point for chk or main.
nw=$(grep -cE '^  %__rs\.r = call fastcc i64 @p_[A-Za-z]+\.rs\(i8\* null' p.ll)
nd=$(grep -cE '^define internal fastcc i64 @p_[A-Za-z]+\.rs\(i8\* %__rs\.arg' p.ll)
if [ "${nw}" -gt 0 ] && [ "${nw}" = "${nd}" ] && ! grep -qE '@p_chk\.rs|@tk_main\.rs' p.ll; then
    ok "${nd} .rs entry points, each with a null-slot wrapper; none for a fallible fn or main"
else bad "entry points ${nd}, null-slot wrappers ${nw} (or a .rs for chk/main)"; fi

# swap's .rs body: both field reads happen before the box is taken.
sb=$(body swap)
if printf '%s\n' "${sb}" | awk '/load i64/ {l++} /@__tk_rs_box/ {if (l < 2) bad=1; seen=1} /^  store i64/ && !seen {bad=1} END {exit (bad || !seen)}'; then
    ok "swap.rs reads p.y and p.x before it takes the slot box"
else bad "swap.rs stores into its box before reading both fields"; fi

if "${TKC}" --out p p.tk > b.log 2>&1; then
    ./p; rc=$?
    if [ "${rc}" -eq 22 ]; then ok "exit status 22 (the base compiler's)"
    else bad "exit status ${rc}, want 22"; fi
else bad "p.tk did not build"; fi

echo "--------------------------------------------------------------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
