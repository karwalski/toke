#!/usr/bin/env bash
# C2631_fmt_keeps_tokens.sh — `tkc --fmt` changes layout, never tokens
# (story 131.157).
#
# For each case: --fmt exits 0, tkc --min(fmt(x)) == tkc --min(x) EXACTLY (no
# `;` normalisation), fmt(fmt(x)) == fmt(x), the formatted text parses to the
# same AST as the source (positions ignored), and the construct the formatter
# used to change is in the output as written:
#
#   top-level `let`       dropped, leaving a bare `;` (examples/bookmarks-api)
#   `&alias.fn`           printed `&alias` (examples/mortgage-web/pages/app.tk)
#   `a.0`, `a.0 .1`       printed `a.get(0)` / `a.get(0).get(1)`
#   `let mut x=0`         printed `let x=0` (W2021 spelling; `mut` dropped)
#   `let x=mut 0`         printed `mut.0` (W2022 spelling)
#   `if(a):{`             `:` dropped (W2021 Python colon)
#   `rt(1)`, `mt(x){..}`  grouping parens after a keyword dropped
#   `$a:v(1)`             an arm body's parens dropped
#   `fn(..){..}(7)`       call argument printed `((7))`
#   `@( *i64)`            printed `@(*i64)`, which opens a comment
#   optional `;`          before `}` (`{<n;}`), after a block statement
#                         (`{arena}` then `let`), after the last declaration,
#                         and in a list (`@(1;2;)`): written iff the source does
#   `#` / `//` comments   read as code: `m=a;` lost its `;` after a `#` line
#
# Plus one runnable program (docs/about/samples-v04/fib.tk, which writes every
# optional `;`) builds and prints the same before and after --fmt.
#
# Story: 131.157

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
check() {
    if [ "$2" = "$3" ]; then echo "  PASS: $1"; PASS=$((PASS + 1))
    else echo "  FAIL: $1"; echo "    expected: $2" | cut -c1-300; echo "    actual:   $3" | cut -c1-300; FAIL=$((FAIL + 1)); fi
}
[ -x "${TKC}" ] || { echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2631_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

echo "C2631: --fmt keeps every token (131.157)"
echo "----------------------------------------"

ast() {
    "${TKC}" --dump-ast "$1" 2>/dev/null | python3 -c '
import json, sys
def s(n):
    if isinstance(n, dict): return {k: s(v) for k, v in n.items() if k not in ("pos", "span")}
    if isinstance(n, list): return [s(v) for v in n]
    return n
try: print(json.dumps(s(json.load(sys.stdin)), sort_keys=True))
except Exception: print("ERR")'
}

# fmtone NAME SRC NEEDLE: the five properties, NEEDLE a fixed string in --min(fmt)
fmtone() {
    local name="$1" src="$2" needle="$3" rc=0
    printf '%s\n' "${src}" > "${WORK}/s.tk"
    "${TKC}" --fmt "${WORK}/s.tk" > "${WORK}/f.tk" 2>/dev/null || rc=$?
    check "${name}: --fmt exit 0" "0" "${rc}"
    local ms mf
    ms="$("${TKC}" --min "${WORK}/s.tk" 2>/dev/null)"
    mf="$("${TKC}" --min "${WORK}/f.tk" 2>/dev/null)"
    check "${name}: min(fmt(x)) == min(x)" "${ms}" "${mf}"
    "${TKC}" --fmt "${WORK}/f.tk" > "${WORK}/ff.tk" 2>/dev/null
    check "${name}: fmt idempotent" "$(cat "${WORK}/f.tk")" "$(cat "${WORK}/ff.tk")"
    local a b; a="$(ast "${WORK}/s.tk")"; b="$(ast "${WORK}/f.tk")"
    check "${name}: source parses" "no" "$([ "${a}" = ERR ] && echo yes || echo no)"
    check "${name}: same AST as the source" "${a}" "${b}"
    case "${mf}" in *"${needle}"*) check "${name}: keeps '${needle}'" 1 1 ;;
                    *) check "${name}: keeps '${needle}'" "${needle}" "${mf}" ;; esac
}

fmtone "top-level let" 'm=a;let z=mut.1;f=main():i64{<0};' 'let z=mut.1;f=main'
fmtone "qualified function reference" \
    'm=a;i=r:std.router;f=main():i64{let h=&r.handler;<0};' 'let h=&r.handler;'
fmtone "constant index" 'm=a;f=g(a:@i64):i64{<a.0+a.get(1)};' '<a.0+a.get(1)}'
fmtone "constant index chain" 'm=a;f=g():i64{<a.0 .1};' '<a.0 .1}'
fmtone "let mut (W2021)" 'm=a;f=g():i64{let mut x=0;<x};' 'let mut x=0;'
fmtone "mut space (W2022)" 'm=a;f=g():i64{let x=mut 0;<x};' 'let x=mut 0;'
fmtone "mut.(..) keeps its dot" 'm=a;f=g(v:f64):i64{let w=mut.(v as i64);<w};' 'mut.(v as i64)'
fmtone "Python colon (W2021)" 'm=a;f=g():i64{if(a):{<1};<2};' 'if(a):{<1}'
fmtone "rt(..)" 'm=a;f=g():i64{rt(1)};' 'rt(1)'
fmtone "mt(..) and arm body (..)" 'm=a;f=g():i64{<mt(x){$a:v(1);$b:w-2}};' '<mt(x){$a:v(1);$b:w-2}'
fmtone "closure call argument" 'm=a;f=g():i64{<fn(x:i64):i64{<x}(7)};' '{<x}(7)}'
fmtone "( * type" 'm=a;f=g():@( *i64){<1};' '@( *i64)'
fmtone "optional ; before }" 'm=a;f=g(n:i64):i64{if(n<2){<n;};<n;};' '{if(n<2){<n;};<n;};'
fmtone "no ; before }" 'm=a;f=g(n:i64):i64{if(n<2){<n};<n}' '{if(n<2){<n};<n}'
fmtone "no ; after a block statement" \
    'm=a;f=g():i64{{arena let t=1}let r=2;if(a){}{arena};lp(a){}<r};' \
    '{{arena let t=1}let r=2;if(a){}{arena};lp(a){}<r}'
fmtone "empty block then ;" 'm=a;f=n():void{};f=main():i64{<0};' 'f=n():void{};f=main'
fmtone "list trailing ;" 'm=a;f=g():i64{let a=@(1;2;);let b=@(1:2;3:4;);let c=@(5);<0};' \
    'let a=@(1;2;);let b=@(1:2;3:4;);let c=@(5);'
fmtone "struct and arms trailing ;" \
    'm=a;f=g():i64{let p=$q{a:1;b:2;};<mt x{$a:v 1;$b:w 2;}};' '$q{a:1;b:2;};<mt x{$a:v 1;$b:w 2;}}'
fmtone "comments between statements" \
    'm=a;f=g():i64{let x=1 (* c *);(* d *) <x (* e *)};' 'let x=1;<x}'
fmtone "# and // line comments are not code" \
    "$(printf 'm=a;\n# a (note\nf=g():i64{\n  let x=1; // why {\n  <x\n};')" 'm=a;f=g():i64{let x=1;<x};'

# a runnable program: same output before and after --fmt
src="${REPO_ROOT}/docs/about/samples-v04/fib.tk"
if [ -f "${src}" ]; then
    fmtone "fib.tk" "$(cat "${src}")" 'if(n<2){<n;}'
    "${TKC}" --fmt "${src}" > "${WORK}/fib_fmt.tk" 2>/dev/null
    "${TKC}" "${src}" -o "${WORK}/fib_a" >/dev/null 2>&1
    "${TKC}" "${WORK}/fib_fmt.tk" -o "${WORK}/fib_b" >/dev/null 2>&1
    if [ -x "${WORK}/fib_a" ] && [ -x "${WORK}/fib_b" ]; then
        check "fib.tk: formatted program prints the same" "$("${WORK}/fib_a")" "$("${WORK}/fib_b")"
    else
        check "fib.tk: both build" "built" "not built"
    fi
fi

echo "--------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
