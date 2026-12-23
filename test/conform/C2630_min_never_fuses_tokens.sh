#!/usr/bin/env bash
# C2630_min_never_fuses_tokens.sh — `tkc --min` never writes two tokens
# together that the lexer would read as one (story 131.157).
#
# Before 131.157 the minifier put a space only between two word-like tokens,
# so `@( *i64)` minified to `@(*i64)`, where `(*` opens a comment and swallows
# the rest of the program; and `a.0 .1` minified to `a.0.1`, which lexes
# `a` `.` `0.1` (maximal munch).  --min is the canonical form the corpus and
# the tokenizer are specified on (116.7 B2), so it must be the same program.
#
#   1. `@( *i64)` keeps its space; the min is idempotent and parses to the
#      same AST as the source (positions ignored).
#   2. `a.0 .1` keeps the space before the second `.`; same AST; idempotent.
#   3. every pair the lexer would fuse -- `( *` `= =` `/ /` `< =` `< <` `> =`
#      `> >` `! =` `| |` `& &` -- keeps exactly one space; idempotent.
#   4. control: where nothing would fuse, no space is added (`==`, `<=`, `&&`
#      stay single tokens; `a.0.get(1)`, `x*(y)`, `(x)*y` unchanged), so
#      programs without such a pair minify byte for byte as before.
#
# Story: 131.157

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
check() {
    if [ "$2" = "$3" ]; then echo "  PASS: $1"; PASS=$((PASS + 1))
    else echo "  FAIL: $1"; echo "    expected: $2"; echo "    actual:   $3"; FAIL=$((FAIL + 1)); fi
}
[ -x "${TKC}" ] || { echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2630_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

echo "C2630: --min never fuses two tokens (131.157)"
echo "---------------------------------------------"

# ast FILE -> --dump-ast with positions dropped (one line), or "ERR"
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

# minone NAME SRC WANT [same-ast]: --min == WANT, idempotent, (same AST)
minone() {
    local name="$1" src="$2" want="$3" sem="${4:-}"
    printf '%s\n' "${src}" > "${WORK}/s.tk"
    local m; m="$("${TKC}" --min "${WORK}/s.tk" 2>/dev/null)"
    check "${name}: --min" "${want}" "${m}"
    printf '%s\n' "${m}" > "${WORK}/m.tk"
    check "${name}: --min idempotent" "${m}" "$("${TKC}" --min "${WORK}/m.tk" 2>/dev/null)"
    if [ -n "${sem}" ]; then
        local a b; a="$(ast "${WORK}/s.tk")"; b="$(ast "${WORK}/m.tk")"
        check "${name}: source parses" "no" "$([ "${a}" = ERR ] && echo yes || echo no)"
        check "${name}: same AST as the source" "${a}" "${b}"
    fi
}

# 1. the reported case (test/gbnf/extra/x16.tk)
minone "( *" 'm=a;f=g():@( *i64){<1};' 'm=a;f=g():@( *i64){<1};' ast
minone "( * in params" 'm=a;f=g(a:@( *i64);b:*i64):i64{<1};' 'm=a;f=g(a:@( *i64);b:*i64):i64{<1};' ast

# 2. integer . number (test/gbnf/extra/x02.tk)
minone "a.0 .1" 'm=a;f=g():i64{<a.0 .1};' 'm=a;f=g():i64{<a.0 .1};' ast
minone "a.0 . 1 spaced" 'm=a;f=g():i64{<a . 0 . 1};' 'm=a;f=g():i64{<a.0 .1};' ast

# 3. every fusing pair keeps one space (lexing only; not all are programs)
for p in '( *' '= =' '/ /' '< =' '< <' '> =' '> >' '! =' '| |' '& &'; do
    minone "pair '${p}'" "m=a;x=a${p}b;" "m=a;x=a${p}b;"
    minone "pair '${p}' spaced" "m=a;x=a ${p}   b;" "m=a;x=a${p}b;"
done
minone "& & is two tokens (bitwise and of a reference)" \
    'm=a;f=g(a:i64):i64{let x=a& &h;<0};' 'm=a;f=g(a:i64):i64{let x=a& &h;<0};' ast

# 4. control: nothing to fuse, nothing added
minone "control: two-char tokens stay whole" \
    'm=a;f=g(a:i64;b:i64):bool{<a==b&&a<=b||a>=b&&a!=b};' \
    'm=a;f=g(a:i64;b:i64):bool{<a==b&&a<=b||a>=b&&a!=b};' ast
minone "control: no space where none is needed" \
    'm=a;f=g(x:i64;y:@i64):i64{ <  x * ( y.0 ) + ( x ) * y.get( 1 ) };' \
    'm=a;f=g(x:i64;y:@i64):i64{<x*(y.0)+(x)*y.get(1)};' ast

echo "--------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
