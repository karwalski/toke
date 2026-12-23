#!/usr/bin/env bash
# C2593_append_result_type.sh — `a.append(e)` / `a.push(e)` on an established
# array is typed as the receiver's own @T (story 127.530).
#
# THE DEFECT.  recv_method_result_type (src/types.c, 127.364) left the result
#   of a receiver `.append` / `.push` TY_UNKNOWN, so the 127.526 E5001 rule,
#   which fires only on a value of known heap type, missed it:
#   `m=test;let g=mut.@(1);f=k():i64{{arena g=g.append(3)}<0};` checked clean
#   while `{arena g=@(3)}` is E5001.  The same unknown type let the result
#   pass anywhere: `a.append(3)+1` added an integer to the array's address,
#   `let s:str=a.append(3)` was clean, `a.append(3).concat(a)` was not E4036.
#
# THE RULE.  Both members lower to tk_array_append_w, which returns the array
#   with e stored; check_array_store_elem already refuses an e that is not a
#   T.  So the result is the receiver's type, exactly as `.slice` / `.sort` /
#   `.filter` are (127.364).  A `mut` binding reassigned by `x=x.append(..)`
#   stays untyped as 127.371 leaves it; only the call's own result is typed.
#
# WHAT IS ASSERTED.
#   Part 1: E5001 (stage arena_check, got = the array type, no fix, no binary)
#     for append and push stored to a module-level mut inside {arena}.
#   Part 2: the result is judged where it is used: E4031 for `+1` and for a
#     str annotation, E4036 for `.concat`, and the 138.20 `b.len==0` fix for
#     `b==@()` with `let b=a.append(3)`.
#   Part 3: accepted shapes build and print: the result's .len and .get, an
#     append to a block-local inside {arena}, and an accumulator loop.
#
# Negative control (measured 2026-12-23 against base fddf326b): Part 1 and
#   Part 2 fail (every case checks clean; `b==@()` is E4031 got '@(?)' with no
#   fix); Part 3 passes on both.
#
# Story: 127.530
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2593_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}"
echo "C2593: .append / .push result is the receiver's array type (127.530)"
echo "---------------------------------------------------------------------------"
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

# escape NAME SOURCE GOT — the build fails with exactly one E5001 whose `got`
# is GOT, no `fix`, and no binary.
escape() {
    local name="$1" src="$2" got="$3"
    printf '%s\n' "${src}" > "${name}.tk"
    rm -f "${name}"
    if "${TKC}" --diag-json "${name}.tk" --out "${name}" > "${name}.out" 2>&1; then
        bad "${name}: built (expected E5001)"; return; fi
    local n e5 fx
    n=$(grep -c '"error_code"' "${name}.out")
    e5=$(grep -c '"error_code":"E5001","severity":"error","stage":"arena_check"' "${name}.out")
    fx=$(grep -c '"fix"' "${name}.out")
    if [ "${n}" = 1 ] && [ "${e5}" = 1 ] && [ "${fx}" = 0 ] \
        && grep -qF "\"got\":\"${got}\"" "${name}.out" && [ ! -e "${name}" ]; then
        ok "${name}: E5001 (got ${got}), no fix"
    else
        bad "${name}: diagnostics=${n} e5001=${e5} fix=${fx}: $(head -c 300 "${name}.out")"
    fi
}

# judged NAME SOURCE CODE NEEDLE — --check reports exactly one diagnostic,
# CODE, whose output contains NEEDLE.
judged() {
    local name="$1" src="$2" code="$3" needle="$4"
    printf '%s\n' "${src}" > "${name}.tk"
    "${TKC}" --check "${name}.tk" > "${name}.out" 2>&1
    local n c
    n=$(grep -c '"error_code"' "${name}.out")
    c=$(grep -c "\"error_code\":\"${code}\"" "${name}.out")
    if [ "${n}" = 1 ] && [ "${c}" = 1 ] && grep -qF "${needle}" "${name}.out"; then
        ok "${name}: ${code} (${needle})"
    else
        bad "${name}: diagnostics=${n} ${code}=${c}: $(head -c 300 "${name}.out")"
    fi
}

# accepted NAME SOURCE OUTPUT — builds and prints OUTPUT.
accepted() {
    local name="$1" src="$2" want="$3"
    printf '%s\n' "${src}" > "${name}.tk"
    if ! "${TKC}" "${name}.tk" --out "${name}" > "${name}.log" 2>&1; then
        bad "${name}: build failed: $(head -c 300 "${name}.log")"; return; fi
    local got; got="$(./"${name}" 2>&1)"
    if [ "${got}" = "${want}" ]; then ok "${name}: builds, prints '${want}'"
    else bad "${name}: printed '${got}', expected '${want}'"; fi
}

echo "Part 1: an appended array stored to a module-level mut inside {arena} is E5001"
escape append 'm=test;let g=mut.@(1);f=main():i64{{arena g=g.append(3)}<0};' '@(i64)'
escape push 'm=test;let xs=mut.@("a");f=main():i64{{arena xs=xs.push("b")}<0};' '@(str)'
escape nested 'm=test;let g=mut.@(1);f=main():i64{{arena lp(let i=0;i<3;i=i+1){if(i>0){g=g.append(i)}}}<0};' '@(i64)'

echo "Part 2: the result is judged where it is used"
judged plus_int 'm=test;f=main():i64{let a=@(1;2);<a.append(3)+1};' E4031 '"error_code":"E4031"'
judged str_annot 'm=test;f=main():i64{let a=@(1;2);let s:str=a.append(3);<0};' E4031 '"got":"@(i64)"'
judged concat 'm=test;f=main():i64{let a=@(1;2);let b=a.append(3).concat(a);<0};' E4036 '"got":"array.concat"'
judged eq_empty 'm=test;f=main():i64{let a=@(1;2);let b=a.append(3);if(b==@()){<1};<0};' E4031 '"fix":"b.len==0"'

echo "Part 3: accepted shapes build and run"
IO='i=io:std.io;'
accepted len_get "m=test;${IO}f=main():i64{let a=@(1;2);let b=a.append(3);io.println(\"\\(b.len) \\(a.push(9).get(2))\");<0};" '3 9'
accepted local_in_arena "m=test;${IO}let g=mut.@(1);f=main():i64{{arena let l=mut.@(0);l=l.append(1);io.println(\"\\(l.len)\")};io.println(\"\\(g.len)\");<0};" "$(printf '2\n1')"
accepted accumulate "m=test;${IO}f=main():i64{let r=mut.@(0);lp(let i=1;i<4;i=i+1){r=r.append(i)};io.println(\"\\(r.len) \\(r.get(3))\");<0};" '4 3'

echo "---------------------------------------------------------------------------"
echo "C2593: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
