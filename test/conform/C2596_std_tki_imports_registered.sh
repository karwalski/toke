#!/usr/bin/env bash
# C2596_std_tki_imports_registered.sh — the records of the std modules a std
# interface declares it imports are registered with it (127.636).
#
# THE DEFECT.  std.llmtool's interface declares `"imports": [{"alias": "llm",
# "module": "std.llm"}]` and `llmtool.parsetoolcalls(str):toolcall!llm.llmerr`.
# register_tki_struct_types (src/llvm.c) registered record layouts only from
# the .tki of modules the PROGRAM imports, so a program importing std.llmtool
# alone had no `llmerr` layout: `$err:e io.println(e.msg)` passed `--check`
# and the compile failed with E4034 "no struct in scope declares a field
# 'msg'".  It compiled only when the program also imported std.llm, a module
# it never names.
#
# THE FIX.  The program's std imports are read first, in import order, then
# every std module their interfaces declare, transitively; a name already
# registered keeps its layout.  tkc_caps.h counts the same set, so the E9010
# struct-cap count and its fix value stay exact.

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

if [ ! -x "${TKC}" ]; then
    echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"
    exit 1
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2596_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2596: a std interface's declared std imports are registered (127.636)"
echo "----------------------------------------------------------------------"

# runs NAME EXPECTED SOURCE — --check is clean, the program builds, and RUNS
# printing exactly EXPECTED.
runs() {
    local name="$1" want="$2" src="$3" out rc=0 crc=0
    printf '%s\n' "${src}" > p.tk
    "${TKC}" --check p.tk > check.log 2>&1 || crc=$?
    rm -f p_bin
    if [ "${crc}" -ne 0 ]; then
        fail "${name}: --check rc ${crc}: $(head -c 300 check.log)"
        return
    fi
    if ! "${TKC}" --allow-all --out p_bin p.tk > build.log 2>&1; then
        fail "${name}: the compile failed: $(head -c 300 build.log)"
        return
    fi
    out="$(./p_bin 2>&1)" || rc=$?
    if [ "${out}" = "${want}" ] && [ "${rc}" -eq 0 ]; then
        pass "${name}"
    else
        fail "${name}: want '${want}' rc 0, got '${out}' rc ${rc}"
    fi
}

LT_ONLY='m=t;
i=io:std.io;
i=lt:std.llmtool;
f=main():i64{
  let r=lt.parsetoolcalls("not json");
  mt r {
    $ok:c io.println("ok");
    $err:e io.println("\(e.msg)|\(e.code)")
  };
  <0
};'

# 1. The report: std.llmtool alone.  Both fields are read, so the layout is
# the declared one ({msg, code}: code is slot 1 and 0 for a parse failure),
# not a guess that happens to find slot 0.
runs "std.llmtool alone: e.msg and e.code of llm.llmerr bind" \
     "llmtool.parsetoolcalls: no tool call in the input|0" "${LT_ONLY}"

# 2. Importing std.llm as well changes nothing.
runs "std.llmtool with std.llm imported too: the same answer" \
     "llmtool.parsetoolcalls: no tool call in the input|0" \
     "$(sed 's/^i=lt:std.llmtool;/i=lt:std.llmtool;\
i=llm:std.llm;/' <<<"${LT_ONLY}")"

# 3. The type is established, so a field llmerr does not declare is E4025
# naming the struct, not E4034's "type of this value is not established".
cat > bad.tk <<'EOF'
m=t;
i=io:std.io;
i=lt:std.llmtool;
f=main():i64{
  let r=lt.parsetoolcalls("x");
  mt r {
    $ok:c io.println("ok");
    $err:e io.println(e.nosuch)
  };
  <0
};
EOF
out="$("${TKC}" --allow-all --out bad_bin bad.tk 2>&1)"; rc=$?
if [ "${rc}" -ne 0 ] && grep -qF '"error_code":"E4025"' <<<"${out}" \
   && grep -qF "struct 'llmerr' has no field 'nosuch'" <<<"${out}" \
   && ! grep -qF '"error_code":"E4034"' <<<"${out}"; then
    pass "e.nosuch on llm.llmerr is E4025 naming llmerr"
else
    fail "e.nosuch: want E4025 naming llmerr, got rc ${rc}: $(head -c 300 <<<"${out}")"
fi

# 4. A program's own type keeps its layout when a transitively reached std
# module declares the same name (std.llm's `llmresp`, reached via llmtool).
runs "a local t=llmresp keeps its own layout" "2" 'm=t;
i=io:std.io;
i=lt:std.llmtool;
t=$llmresp{a:i64;b:i64};
f=main():i64{
  let r=$llmresp{a:1;b:2};
  io.println("\(r.b)");
  <0
};'

# 5. The struct-cap count includes the reached modules and its fix value is
# exact: the count it names builds, one less is refused.
printf '%s\n' "${LT_ONLY}" > cap.tk
out="$("${TKC}" --max-structs=1 --allow-all --out cap_bin cap.tk 2>&1)"
need="$(sed -n 's/.*pass --max-structs=\([0-9][0-9]*\).*/\1/p' <<<"${out}" | head -1)"
if grep -qF '"error_code":"E9010"' <<<"${out}" \
   && grep -qF 'imported from std.llm,' <<<"${out}" && [ -n "${need}" ]; then
    pass "E9010 counts std.llm's records, reached through std.llmtool (need ${need})"
    rm -f cap_bin
    if "${TKC}" --max-structs="${need}" --allow-all --out cap_bin cap.tk >/dev/null 2>&1 \
       && [ -x cap_bin ]; then
        pass "--max-structs=${need}, the fix value, builds"
    else
        fail "--max-structs=${need}, the fix value, does not build"
    fi
    if ! "${TKC}" --max-structs="$((need - 1))" --allow-all --out cap_bin2 cap.tk >/dev/null 2>&1; then
        pass "--max-structs=$((need - 1)) is refused"
    else
        fail "--max-structs=$((need - 1)) built: the count is not exact"
    fi
else
    fail "E9010 does not count std.llm via std.llmtool: $(head -c 400 <<<"${out}")"
fi

echo "----------------------------------------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
