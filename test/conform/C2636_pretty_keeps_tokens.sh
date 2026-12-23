#!/usr/bin/env bash
# C2636_pretty_keeps_tokens.sh — `tkc --pretty` changes layout, never tokens
# (story 131.160), as C2631 states for --fmt.
#
# --pretty had its own walker, which printed another program where --fmt no
# longer did: a top-level `let` dropped, `&a.f` as `&a`, `a.0` as `a.get(0)`,
# `mut 0` as `mut.0`, the parens of `rt(1)` / `mt(x)` lost, the optional `;`
# dropped or added.  --fmt and --pretty now share one walker.
#
#   1. each construct: --pretty exits 0, tkc --min(pretty(x)) == tkc --min(x)
#      exactly, pretty(pretty(x)) == pretty(x), same AST as the source.
#   2. the layout --pretty adds is still there (spaces, blank lines).
#   3. fib.tk builds and prints the same before and after --pretty.
#   4. --legacy --pretty would change the tokens: it declines like --fmt (exit
#      4, source echoed, one E9037 naming --pretty, no `fix`).
#
# Story: 131.160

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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2636_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

echo "C2636: --pretty keeps every token (131.160)"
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

# prettyone NAME SRC NEEDLE: the five properties, NEEDLE a fixed string in --min(pretty)
prettyone() {
    local name="$1" src="$2" needle="$3" rc=0
    printf '%s\n' "${src}" > "${WORK}/s.tk"
    "${TKC}" --pretty "${WORK}/s.tk" > "${WORK}/f.tk" 2>/dev/null || rc=$?
    check "${name}: --pretty exit 0" "0" "${rc}"
    local ms mf
    ms="$("${TKC}" --min "${WORK}/s.tk" 2>/dev/null)"
    mf="$("${TKC}" --min "${WORK}/f.tk" 2>/dev/null)"
    check "${name}: min(pretty(x)) == min(x)" "${ms}" "${mf}"
    "${TKC}" --pretty "${WORK}/f.tk" > "${WORK}/ff.tk" 2>/dev/null
    check "${name}: pretty idempotent" "$(cat "${WORK}/f.tk")" "$(cat "${WORK}/ff.tk")"
    local a b; a="$(ast "${WORK}/s.tk")"; b="$(ast "${WORK}/f.tk")"
    check "${name}: source parses" "no" "$([ "${a}" = ERR ] && echo yes || echo no)"
    check "${name}: same AST as the source" "${a}" "${b}"
    case "${mf}" in *"${needle}"*) check "${name}: keeps '${needle}'" 1 1 ;;
                    *) check "${name}: keeps '${needle}'" "${needle}" "${mf}" ;; esac
}

prettyone "top-level let" 'm=a;let z=mut.1;f=main():i64{<0};' 'let z=mut.1;f=main'
prettyone "qualified function reference" \
    'm=a;i=r:std.router;f=main():i64{let h=&r.handler;<0};' 'let h=&r.handler;'
prettyone "constant index" 'm=a;f=g(a:@i64):i64{<a.0+a.get(1)};' '<a.0+a.get(1)}'
prettyone "constant index chain" 'm=a;f=g():i64{<a.0 .1};' '<a.0 .1}'
prettyone "let mut (W2021)" 'm=a;f=g():i64{let mut x=0;<x};' 'let mut x=0;'
prettyone "mut space (W2022)" 'm=a;f=g():i64{let x=mut 0;<x};' 'let x=mut 0;'
prettyone "mut.(..) keeps its dot" 'm=a;f=g(v:f64):i64{let w=mut.(v as i64);<w};' 'mut.(v as i64)'
prettyone "Python colon (W2021)" 'm=a;f=g():i64{if(a):{<1};<2};' 'if(a):{<1}'
prettyone "rt(..)" 'm=a;f=g():i64{rt(1)};' 'rt(1)'
prettyone "mt(..) and arm body (..)" 'm=a;f=g():i64{<mt(x){$a:v(1);$b:w-2}};' '<mt(x){$a:v(1);$b:w-2}'
prettyone "closure call argument" 'm=a;f=g():i64{<fn(x:i64):i64{<x}(7)};' '{<x}(7)}'
prettyone "( * type" 'm=a;f=g():@( *i64){<1};' '@( *i64)'
prettyone "optional ; before }" 'm=a;f=g(n:i64):i64{if(n<2){<n;};<n;};' '{if(n<2){<n;};<n;};'
prettyone "no ; before }" 'm=a;f=g(n:i64):i64{if(n<2){<n};<n}' '{if(n<2){<n};<n}'
prettyone "no ; after a block statement" \
    'm=a;f=g():i64{{arena let t=1}let r=2;if(a){}{arena};lp(a){}<r};' \
    '{{arena let t=1}let r=2;if(a){}{arena};lp(a){}<r}'
prettyone "empty block then ;" 'm=a;f=n():void{};f=main():i64{<0};' 'f=n():void{};f=main'
prettyone "list trailing ;" 'm=a;f=g():i64{let a=@(1;2;);let b=@(1:2;3:4;);let c=@(5);<0};' \
    'let a=@(1;2;);let b=@(1:2;3:4;);let c=@(5);'
prettyone "struct and arms trailing ;" \
    'm=a;f=g():i64{let p=$q{a:1;b:2;};<mt x{$a:v 1;$b:w 2;}};' '$q{a:1;b:2;};<mt x{$a:v 1;$b:w 2;}}'
prettyone "comments between statements" \
    'm=a;f=g():i64{let x=1 (* c *);(* d *) <x (* e *)};' 'let x=1;<x}'
prettyone "# and // line comments are not code" \
    "$(printf 'm=a;\n# a (note\nf=g():i64{\n  let x=1; // why {\n  <x\n};')" 'm=a;f=g():i64{let x=1;<x};'

# a runnable program: same output before and after --pretty
src="${REPO_ROOT}/docs/about/samples-v04/fib.tk"
if [ -f "${src}" ]; then
    prettyone "fib.tk" "$(cat "${src}")" 'if(n<2){<n;}'
    "${TKC}" --pretty "${src}" > "${WORK}/fib_pretty.tk" 2>/dev/null
    "${TKC}" "${src}" -o "${WORK}/fib_a" >/dev/null 2>&1
    "${TKC}" "${WORK}/fib_pretty.tk" -o "${WORK}/fib_b" >/dev/null 2>&1
    if [ -x "${WORK}/fib_a" ] && [ -x "${WORK}/fib_b" ]; then
        check "fib.tk: formatted program prints the same" "$("${WORK}/fib_a")" "$("${WORK}/fib_b")"
    else
        check "fib.tk: both build" "built" "not built"
    fi
fi

printf 'm=a;f=main():i64{let x=1;<if(x>0){x+1}el{lp(x<3){br};2}};\n' > "${WORK}/p.tk"
check "layout: spaces, blank lines, inline if" \
"$(printf 'm=a;\nf=main():i64 {\n  let x=1;\n\n  <if (x > 0) { x + 1 } el { lp (x < 3) {\n  br\n}; 2 }\n};')" \
"$("${TKC}" --pretty "${WORK}/p.tk" 2>/dev/null)"

printf 'M=a;\nF=main():i64{\n  let x=[1;2];<x[0]};\n' > "${WORK}/l.tk"
rc=0
"${TKC}" --legacy --pretty "${WORK}/l.tk" > "${WORK}/out" 2> "${WORK}/err" || rc=$?
check "legacy: exit 4 (declined)" "4" "${rc}"
check "legacy: source echoed byte for byte" "$(shasum < "${WORK}/l.tk")" "$(shasum < "${WORK}/out")"
python3 - "${WORK}/err" > "${WORK}/rec" <<'PY'
import json, sys
recs = [json.loads(l) for l in open(sys.argv[1]) if l.strip().startswith("{")]
r = recs[0] if recs else {}
print(len(recs), r.get("error_code"), r.get("severity"), "fix" in r,
      r.get("pos", {}).get("offset"), r.get("message", "").startswith("--pretty declined"))
PY
check "legacy: one record, E9037, error, no fix, at 0, names --pretty" \
      "1 E9037 error False 0 True" "$(cat "${WORK}/rec")"

echo "--------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
