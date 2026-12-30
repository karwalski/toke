#!/usr/bin/env bash
# C2063_sc_no_forged_scope.sh — no program can hand the task runtime a scope
# or a task it did not create (stories 138.47, 127.572).
#
# THE DEFECT (138.47, in std.task, which 127.572 withdrew): task.tki declared
# every parameter `i64`, so no checker rule could see a forged scope, and
# task.awaitall(5) died with SIGSEGV.  138.47 answered -1 at run time.
#
# `sc` has no scope value at all, and a task handle has its own type, so the
# forgeries are compile errors, not sentinels.
#
# WHAT IS ASSERTED: 5 is not a `sc():i64` (E4031), a handle is not an i64
# (E4031) and is no argument at all (E4083), arithmetic on one is refused (E4031), a handle cannot leave its
# block (E4083), task.awaitall(5) is E2038; and nested real blocks run their
# tasks (42 42 43).
#
# Story: 138.47, moved from std.task to `sc` by 127.572
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2063_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2063: no forged scope or task handle (138.47, 127.572)"
echo "----------------------------------------------------------------------"

refuse() {   # name code  < body of main
    local name="$1" want="$2" got
    { printf 'm=x;\nf=w():i64{<42};\nf=take(n:i64):i64{<n};\nf=main():i64{\n'; cat; printf '  <0\n};\n'; } > "${name}.tk"
    got="$("${TKC}" --check --diag-json "${name}.tk" 2>&1 | grep '"severity":"error"' | sed 's/.*"error_code":"\([A-Z0-9]*\)".*/\1/' | sort -u | tr '\n' ' ')"
    if [ "${got}" = "${want} " ]; then pass "${name}: ${want}"; else fail "${name}: [${got}], want ${want}"; fi
}
refuse int_as_handle E4031 <<'EOF'
  sc{let h:sc():i64=5;};
EOF
refuse handle_as_int "E4031 E4083" <<'EOF'
  sc{let h=sc w();let n=take(h);};
EOF
refuse handle_plus_one E4031 <<'EOF'
  sc{let h=sc w();let n=h+1;};
EOF
refuse handle_escapes E4083 <<'EOF'
  let k=mut.0;
  sc{let h=sc w();let g=fn():i64{<h()};};
EOF
cat > awaitall5.tk <<'EOF'
m=x;
i=task:std.task;
f=main():i64{<task.awaitall(5)};
EOF
"${TKC}" --check --diag-json awaitall5.tk > awaitall5.out 2>&1
grep -q '"error_code":"E2038".*awaitall' awaitall5.out \
    && pass "task.awaitall(5): E2038" || fail "task.awaitall(5) is not E2038"
cat > real.tk <<'EOF'
m=real;
i=io:std.io;
f=w():i64{<42};
f=nest():i64{let r=mut.0;sc{let h=sc w();r=h()+1};<r};
f=main():i64{
  sc{
    let a=sc w();
    sc{let b=sc nest();io.println("\(a()) \(a()) \(b())")}
  };
  <0
};
EOF
if "${TKC}" -o real real.tk > real.log 2>&1 && [ "$(./real)" = "42 42 43" ]; then pass "real blocks, nested: 42 42 43"
else fail "real: $(head -c 300 real.log) $(./real 2>&1)"; fi

echo "----------------------------------------------------------------------"
echo "C2063: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
