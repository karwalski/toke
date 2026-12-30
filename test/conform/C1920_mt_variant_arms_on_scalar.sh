#!/usr/bin/env bash
# C1920_mt_variant_arms_on_scalar.sh — a `mt` whose arms name variants, over
# a value known to be a plain integer, is refused at --check (story 138.37,
# loke T-66).
#
# THE DEFECT.  `f=h(e:i64):$r{<mt e {$notfound:v ..;$permission:v ..;$io:v
# ..}}` passed `--check` (rc 0) and the build stopped with E9005 "match has 3
# arms, but the sum type of the matched value is not established"; at 2 arms
# the build stopped with the 2-arm E9005, and a u8 subject gave invalid IR.  A
# check-only target never saw it.  3.2.0 closed the same class for an unknown
# label (E3011, 127.292) and a record subject (E4080, 127.367).
#
# NOW.  E4031 at the first variant label, `expected` "a sum type", `got` the
# scalar type, and no `fix` (a sum-typed value or integer-literal arms may have
# been meant).  Judged only where the checker is certain the subject is a
# non-union scalar (a parameter or immutable `let` of a scalar type, a literal,
# a call returning a scalar) -- the predicate 127.202 uses for `$ok`/`$err`
# over a scalar.
#
# Negative controls kept: a sum match, a string-tag match over a str, a
# type-named `$i64:v` arm, a `mut` scrutinee (never judged), and a match on a
# T!E call still check clean.
#
# Negative control: v3.2.0 (ea7ddf22) — cases 1-4 check clean (rc 0).
#
# SHADOWING (Z218 round 3).  The subject's binder is found lexically: a
# closure parameter, a body `let` or a loop-init `let` of the same name as an
# i64 function parameter shadows it, so a sum-typed shadow is not judged by
# the parameter's annotation.  The round-2 predicate read the function's
# parameter list first and refused all three (false E4031); each must check
# clean and run.  The same predicate drives 127.202's `$ok`/`$err` refusal:
# a `let e=str.toint(..)` shadowing `e:i64` drew a false E4031 on base
# b518b41c and must check clean and run too (story 138.56).
# Negative control: the round-2 head 1254e614 fails the five shadow cases
# (shclosure, shlet, shloop, shnested, shresult: false E4031).
#
# Story: 138.37, 138.56, 138.57

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
[ -x "${TKC}" ] || { echo "FAIL: tkc binary not found at ${TKC}"; exit 1; }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c1920_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

echo "C1920: variant arms on a scalar subject are refused at --check"

# refused NAME LINE:COL GOT SOURCE
refused() {
    local name="$1" at="$2" got="$3"
    printf '%s\n' "$4" > "${WORK}/${name}.tk"
    local out rc
    out="$("${TKC}" --check "${WORK}/${name}.tk" 2>&1)"; rc=$?
    if [ "${rc}" -eq 0 ]; then fail "${name}: --check passed it"; return; fi
    local rec; rec="$(printf '%s\n' "${out}" | grep -m1 '"error_code":"E4031"')"
    if [ -z "${rec}" ]; then fail "${name}: no E4031: $(printf '%s' "${out}" | head -c 200)"; return; fi
    local line="${at%%:*}" col="${at##*:}"
    grep -q "\"line\":${line},\"col\":${col}" <<<"${rec}" \
        && pass "${name}: E4031 at ${at}" || fail "${name}: wrong position: ${rec}"
    grep -q '"expected":"a sum type"' <<<"${rec}" \
        && grep -q "\"got\":\"${got}\"" <<<"${rec}" \
        && pass "${name}: expected 'a sum type', got '${got}'" \
        || fail "${name}: expected/got wrong: ${rec}"
    grep -q '"fix"' <<<"${rec}" && fail "${name}: carries a fix" \
        || pass "${name}: no fix"
}
clean() {
    printf '%s\n' "$2" > "${WORK}/$1.tk"
    local out
    if out="$("${TKC}" --check "${WORK}/$1.tk" 2>&1)"; then pass "$1: checks clean"
    else fail "$1: rejected: $(printf '%s' "${out}" | grep -m1 -o '"message":"[^"]*"')"; fi
}

# 1. loke's T-66 reproducer: three FileErr-like labels over an i64 parameter.
refused t66 5:6 i64 'm=t66;
t=$r{ ok:bool; msg:str };
f=h(e:i64):$r{
  <mt e {
    $notfound:v $r{ok:false;msg:"nf"};
    $permission:v $r{ok:false;msg:"pd"};
    $io:v $r{ok:false;msg:"io"}
  }
};
f=main():i64{ <0 };'
# 2. two arms (the 2-arm E9005 at build).
refused two 2:24 i64 'm=t;
f=h(e:i64):i64{<mt e {$a:v 1;$b:v 2}};
f=main():i64{<h(1)};'
# 3. an immutable let bound to a literal.
refused letlit 2:31 i64 'm=t;
f=main():i64{let e=5; <mt e {$a:v 1;$b:v 2;$c:v 3}};'
# 4. a u8 parameter, one arm (invalid IR at build).
refused u8one 2:23 u8 'm=t;
f=h(e:u8):i64{<mt e {$a:v 1}};
f=main():i64{<h(4)};'

# runs NAME EXIT SOURCE — checks clean, builds and exits with EXIT.
runs() {
    printf '%s\n' "$3" > "${WORK}/$1.tk"
    local out rc
    if ! out="$("${TKC}" --check "${WORK}/$1.tk" 2>&1)"; then
        fail "$1: rejected: $(printf '%s' "${out}" | grep -m1 -o '"message":"[^"]*"')"; return
    fi
    pass "$1: checks clean"
    if ! "${TKC}" --allow-all --out "${WORK}/$1" "${WORK}/$1.tk" >"${WORK}/$1.b" 2>&1; then
        fail "$1: build failed: $(head -c 200 "${WORK}/$1.b")"; return
    fi
    "${WORK}/$1" >/dev/null 2>&1; rc=$?
    [ "${rc}" -eq "$2" ] && pass "$1: exits $2" || fail "$1: exit ${rc}, want $2"
}

# 5. Shadowing: the subject is a sum-typed binding that shadows an i64
#    parameter of the same name.  Not refused; each runs.
runs shclosure 6 'm=t;
t=$fe{$notfound:i64;$io:i64};
f=h(e:i64):i64{let g=fn(e:$fe):i64{<mt e {$notfound:v v+1;$io:v v+2}}; <g($fe{$io:4})};
f=main():i64{<h(1)};'
runs shlet 5 'm=t;
t=$fe{$notfound:i64;$io:i64};
f=h(e:i64):i64{let e=$fe{$io:3}; <mt e {$notfound:v v+1;$io:v v+2}};
f=main():i64{<h(1)};'
runs shloop 7 'm=t;
t=$fe{$notfound:i64;$io:i64};
f=h(e:i64):i64{let r=mut.0; lp(let e=$fe{$io:3};r<1;r=r+1){ r=mt e {$notfound:v v+1;$io:v v+3} }; <r};
f=main():i64{<h(1)};'
runs shnested 9 'm=t;
t=$fe{$notfound:i64;$io:i64};
f=h(e:i64):i64{let r=mut.0; if(e>0){let e=$fe{$notfound:8}; r=mt e {$notfound:v v+1;$io:v v+2}}; <r};
f=main():i64{<h(1)};'
# 6. 127.202 over a shadow: `$ok`/`$err` on a T!E `let` shadowing `e:i64`.
runs shresult 7 'm=t;
i=str:std.str;
f=h(e:i64):i64{let e=str.toint("7"); <mt e {$ok:v v;$err:x 0}};
f=main():i64{<h(1)};'
# 7. The parameter itself is still judged after a shadow has closed.
refused shclosed 3:54 i64 'm=t;
t=$fe{$notfound:i64;$io:i64};
f=h(e:i64):i64{if(e>0){let e=$fe{$io:3}; e}; <mt e {$notfound:v v+1;$io:v v+2}};
f=main():i64{<h(1)};'

# resrefused NAME LINE:COL SOURCE — 127.202's `$ok`/`$err` refusal (T!E).
resrefused() {
    printf '%s\n' "$3" > "${WORK}/$1.tk"
    local out rc
    out="$("${TKC}" --check "${WORK}/$1.tk" 2>&1)"; rc=$?
    if [ "${rc}" -eq 0 ]; then fail "$1: --check passed it"; return; fi
    local rec; rec="$(printf '%s\n' "${out}" | grep -m1 '"error_code":"E4031"')"
    if [ -z "${rec}" ]; then fail "$1: no E4031: $(printf '%s' "${out}" | head -c 200)"; return; fi
    local line="${2%%:*}" col="${2##*:}"
    grep -q "\"line\":${line},\"col\":${col}" <<<"${rec}" \
        && grep -q '"expected":"T!E","got":"i64"' <<<"${rec}" \
        && pass "$1: E4031 T!E/i64 at $2" || fail "$1: wrong record: ${rec}"
    grep -q '"fix"' <<<"${rec}" && fail "$1: carries a fix" || pass "$1: no fix"
}

# 8. A closure parameter is the binder in force and is judged by its own
#    annotation (story 138.57).  Z218's 6e53633d skipped every closure
#    parameter, so (a) and (b) -- refused on base b518b41c only because the
#    outer function had a same-named i64 parameter -- passed --check, built
#    and took `$err` (exit 3).  (c) passed --check on v3.2.0, base and
#    6e53633d, and the binary died with SIGSEGV.  (d), with no outer
#    parameter, stopped at build with E9005 and is now refused at --check.
resrefused clres 2:40 'm=t;
f=h(e:i64):i64{let g=fn(e:i64):i64{<mt e {$ok:v v+10;$err:x 3}}; <g(0)};
f=main():i64{<h(1)};'
resrefused cllet 2:49 'm=t;
f=h(e:i64):i64{let g=fn(k:i64):i64{let e=k; <mt e {$ok:v v+10;$err:x 3}}; <g(0)};
f=main():i64{<h(1)};'
refused clvar 3:44 i64 'm=t;
t=$fe{$a:i64;$b:i64};
f=h(e:$fe):i64{let g=fn(e:i64):i64{<mt e {$a:v 1;$b:v 2}}; <g(3)};
f=main():i64{<h($fe{$a:1})};'
refused clmain 2:42 i64 'm=t;
f=main():i64{let g=fn(e:i64):i64{<mt e {$a:v 1;$b:v 2}}; <g(3)};'
# A sum-typed closure parameter with no outer parameter still runs.
runs clsum 5 'm=t;
t=$fe{$a:i64;$b:i64};
f=h(e:i64):i64{let g=fn(e:$fe):i64{<mt e {$a:v v;$b:v v+1}}; <g($fe{$b:4})};
f=main():i64{<h(1)};'

# Controls: still clean.
clean sum 'm=t;
t=$sh{$circle:i64;$sq:i64};
f=a(s:$sh):i64{<mt s {$circle:r r;$sq:w w}};
f=main():i64{<a($sh{$sq:2})};'
clean strtag 'm=t;
f=h(e:str):i64{<mt e {$aa:w 1;$bb:w 2}};
f=main():i64{<h("aa")};'
clean typenamed 'm=t;
f=h(e:i64):i64{<mt e {$i64:v v}};
f=main():i64{<h(3)};'
# 127.768: a mut that only ever holds integers is judged as one.  --check passed
# this and the build stopped with E9005.
refused mutscr 2:40 i64 'm=t;
f=main():i64{let e=mut.5; e=6; <mt e {$a:v 1;$b:v 2;$c:v 3}};'
clean fallible 'm=t;
i=str:std.str;
f=main():i64{<mt str.toint("7") {$ok:v v;$err:e 0}};'

echo "C1920: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
