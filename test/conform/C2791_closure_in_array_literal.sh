#!/usr/bin/env bash
# C2791_closure_in_array_literal.sh — a closure held by a local is an element of
# an array literal, not an array to spread (127.734).
#
# THE FAULT.  `let h=fn..;let q=@(h)` took h for an array, because a closure's
#   slot is a pointer with no layout tag, and copied from memory that is none:
#   exit 139, after a clean --check.
# WHAT IS ASSERTED.  Exact output at -O0 and -O2, and under ASan: one closure,
#   several, a parameter, a capture, mixed with literals and references, an
#   array of them returned after its bindings are gone; an array in a
#   literal is one element of it, also in the in-place `u=u+@(b)`.
#
# Story: 127.734
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_closarr_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
f=dbl(k:i64):i64{<k*2};
f=pack(a:(i64):i64;n:i64):@((i64):i64){let h=fn(k:i64):i64{<k+n};let g=h;<@(a;h;g;&dbl)};
f=main():i64{
  let h=fn(k:i64):i64{<k+1};
  let q=@(h);
  io.println("one \(q.get(0)(6)) \(q.len)");
  let n=100;
  let c=fn(k:i64):i64{<k+n};
  let r=@(h;c;fn(k:i64):i64{<k*k};&dbl);
  let s=mut.0;
  lp(let i=0;i<r.len;i=i+1){let g=r.get(i);s=s+g(5)};
  io.println("mixed \(r.len) \(s)");
  let p=pack(h;30);
  io.println("made \(p.len) \(p.get(0)(1)) \(p.get(1)(1)) \(p.get(2)(1)) \(p.get(3)(1))");
  let ap=fn(f:(i64):i64):i64{let w=@(f);<w.get(0)(9)};
  io.println("param \(ap(h)) \(ap(c))");
  let b=@(1;2);
  let t=@(b);
  let u=mut.@(@(0));u=u+@(b);
  io.println("nested \(t.len) \(t.get(0).get(1)) \(u.len) \(u.get(1).len)");
  io.println("still \(h(1)) \(c(1))");
  <0
};
TOKE
# mixed: 6 + 105 + 25 + 10 = 146
want='one 7 1
mixed 4 146
made 4 2 31 31 2
param 10 109
nested 1 2 2 2
still 2 101'
chk() { if [ "$2" -eq 0 ] && [ "$3" = "${want}" ]; then ok "$1"; else bad "$1: rc=$2"; diff <(printf '%s\n' "${want}") <(printf '%s\n' "$3") | head -8 | sed 's/^/        /'; fi; }
for o in -O0 -O2; do
    if "${TKC}" ${o} --out p.x p.tk > b.log 2>&1; then got="$(./p.x 2>&1)"; rc=$?; chk "${o}: exact output" "${rc}" "${got}"
    else bad "${o}: p.tk did not build"; grep -v '"warning"' b.log | head -2 | cut -c1-250; fi
done
CLANG="$(command -v clang || true)"
if [ -z "${CLANG}" ]; then bad "clang not on PATH for the ASan wrapper"; else
    printf '#!/bin/sh\nexec "%s" "$@" -fsanitize=address -fno-omit-frame-pointer\n' "${CLANG}" > asancc; chmod +x asancc
    if TKC_CC="${WORK}/asancc" "${TKC}" --out pa p.tk > b.log 2>&1; then
        got="$(ASAN_OPTIONS=detect_leaks=0 ./pa 2>&1)"; rc=$?; chk "ASan: exact output, no report" "${rc}" "${got}"
    else bad "p.tk did not build under ASan"; tail -2 b.log | cut -c1-250; fi
fi
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
