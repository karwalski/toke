#!/usr/bin/env bash
# C2466_spawn_amp_is_bitand.sh -- `spawn&x`, the bitwise and of a binding
# named `spawn`, means that inside an `sc` block too (story 127.603).
#
# THE DEFECT (measured on integrate/wave-ff-1223 fddf326b): `&` is the
# bitwise and (114.8), so with `let spawn=6; let x=3;` the expression
# `spawn&x` is 2, and outside `sc` it compiles to 2.  Inside `sc` the parser
# read the tokens `spawn &` as the withdrawn `spawn &f` form (ADR-0017 D7.2,
# parser.c spawn_form, since 127.569), took `x` for a function, and clang
# rejected the IR: E9003 "use of undefined value '@x'".  ADR-0017 D7.2's
# premise, that `spawn` followed by `&` is never valid otherwise, is false
# while `&` is an operator.
#
# THE FIX: the parser recognises the withdrawn form only where `spawn` is
# followed by an identifier (never valid otherwise), so `spawn & x` always
# parses as the bitwise and it is.  Name resolution, which knows whether a
# declaration named `spawn` is in scope, takes `spawn &w` / `spawn &alias.f`
# as the withdrawn form when none is, inside an `sc` block, as a whole
# expression, and the checker reports it as E2038 (127.572).
#
# WHAT IS ASSERTED:
#   1. `let spawn=6; sc{ let y=spawn&x; }` builds and prints 2 (and with
#      spaces, `spawn & x`, and inside a closure in the block);
#   2. --dump-ast reads it as a BINARY_EXPR, not a SPAWN_EXPR;
#   3. with no `spawn` declared, `spawn &w` inside `sc` is E2038, with
#      the fix `sc w()` as a let initialiser and none as the argument of
#      `r.set`, whose elements are i64; `spawn &add` has none (127.572; C2721);
#   4. errors: `spawn &w` outside `sc` is E3011 for `spawn`, unchanged; and
#      `spawn &w|1` inside it (an operand, not a whole expression) is E3011
#      too (E4031 before, from the old reading `spawn ((&w)|1)`).
#
# Negative control: on fddf326b case 1 fails (E9003), case 2 shows
# SPAWN_EXPR and `spawn &w|1` is E4031; `spawn &w` outside `sc`
# pass there.
#
# Story: 127.603
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2466_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2466: spawn&x is the bitwise and inside sc too (127.603)"
echo "---------------------------------------------------------"

# build_run <label> <file> <want stdout>
build_run() {
    local brc=0 got rc
    tk_build "${TKC}" --out "${2%.tk}" "$2" > "$2.log" 2>&1 || brc=$?
    if [ "${brc}" -ne 0 ]; then
        fail "$1: build: $(tk_build_failed "${brc}") -- $(grep -o '"error_code":"[A-Z0-9]*"' "$2.log" | head -3 | tr '\n' ' ')"
        return
    fi
    got="$(tk_run "./${2%.tk}" 2>&1)"; rc=$?
    if [ "${rc}" -ne 0 ]; then fail "$1: exit $(tk_rc "${rc}")"
    elif [ "${got}" != "$3" ]; then fail "$1: printed [${got}], want [$3]"
    else pass "$1: ${got}"; fi
}

# codes <file>: the error codes --check reports, space-separated
codes() {
    "${TKC}" --check --diag-json "$1" 2>&1 \
        | grep -o '"error_code":"[A-Z0-9]*","severity":"error"' \
        | sed 's/"error_code":"\([A-Z0-9]*\)".*/\1/' | tr '\n' ' ' | sed 's/ $//'
}

# ── 1. the bitwise and inside sc ────────────────────────────────────────────
cat > band.tk <<'TOKE'
m=band;
i=io:std.io;
f=main():i64{
  let spawn=6;
  let x=3;
  sc{
    let y=spawn&x;
    let z=spawn & x;
    let g=fn():i64{<spawn&x};
    io.println("\(y) \(z) \(g())");
  };
  <0
};
TOKE
build_run "1 let spawn=6; sc{ spawn&x, spawn & x, in a closure }" band.tk "2 2 2"

# ── 2. the parse ────────────────────────────────────────────────────────────
"${TKC}" --dump-ast band.tk > ast.out 2>&1
if grep -q 'SPAWN_EXPR' ast.out; then fail "2 --dump-ast: SPAWN_EXPR present"
elif grep -q 'BINARY_EXPR' ast.out; then pass "2 --dump-ast: BINARY_EXPR, no SPAWN_EXPR"
else fail "2 --dump-ast: no BINARY_EXPR ($(head -c 200 ast.out))"; fi

# ── 3. the withdrawn form with no spawn declared ────────────────────────────
cat > gone.tk <<'TOKE'
m=gone;
f=w():i64{<42};
f=add(a:i64):i64{<a};
f=main():i64{
  let r=mut.@(0;0);
  sc{ r=r.set(0;spawn &w); let h=spawn &w; };
  sc{ let h=spawn &add; };
  <0
};
TOKE
got="$("${TKC}" --check --diag-json gone.tk 2>&1 | python3 -c '
import json,sys
for l in sys.stdin:
    d=json.loads(l)
    if d["severity"]=="error": print(d["error_code"],d["pos"]["line"],d.get("fix"),end="; ")')"
# `r.set(0;sc w())` stores a handle in an array of i64
# (E4031), so that spawn carries no fix; `let h=` does.
[ "${got}" = "E2038 6 None; E2038 6 sc w(); E2038 7 None; " ] \
    && pass "3 let h=spawn &w: E2038, fix sc w(); as an argument, and spawn &add: no fix" || fail "3 withdrawn form: [${got}]"

# ── 4. unchanged errors ─────────────────────────────────────────────────────
cat > out.tk <<'TOKE'
m=o;
f=w():i64{<42};
f=main():i64{
  let h=spawn &w;
  <0
};
TOKE
got="$(codes out.tk)"
[ "${got}" = "E3011" ] && pass "4 spawn &w outside sc: E3011" || fail "4 outside sc: [${got}], want E3011"
cat > opnd.tk <<'TOKE'
m=o;
f=w():i64{<42};
f=main():i64{
  sc{ let h=spawn &w|1; };
  <0
};
TOKE
got="$(codes opnd.tk)"
[ "${got}" = "E3011" ] && pass "4 spawn &w|1 in sc: E3011" || fail "4 spawn &w|1: [${got}], want E3011"

echo "---------------------------------------------------------"
echo "C2466: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
