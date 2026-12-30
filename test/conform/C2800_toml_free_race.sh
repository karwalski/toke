#!/usr/bin/env bash
# C2800_toml_free_race.sh -- toml.free in one task does not drop another task's
# document.
#
# THE DEFECT.  toml.free freed the document and dropped its handle afterwards, by
# address.  A toml.load in another task could be given that address in between,
# and lost its new handle: reads of a live document failed (some 200 of 80,000
# here on every run).
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.772
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2800"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
cat > p.tk <<'TOKE'
m=a;i=io:std.io;i=toml:std.toml;
f=rd(k:i64):i64{<mt toml.load("a=1\n[b]\nc=\(k)"){$ok:d (mt toml.section(d;"b"){$ok:x (mt toml.i64(x;"c"){$ok:v (if(toml.free(d)){v}el{0-9999999});$err:e 0-9999999});$err:e 0-9999999});$err:e 0-9999999}};
f=one(k:i64):i64{let n=mut.0;lp(let i=0;i<20000;i=i+1){let z=rd(k);n=n+z};<n};
f=main():i64{sc{let a=sc one(1);let b=sc one(2);let c=sc one(3);let d=sc one(4);let t=a()+b()+c()+d();io.println("\(t)")};<0};
TOKE
if ! "${TKC}" --allow-all p.tk --out p.bin > p.log 2>&1; then
    echo "BUILD-FAILED"; head -c 500 p.log; echo "C2800: 0 passed, 3 failed"; exit 1
fi
for i in 1 2 3; do
    got="$(./p.bin 2>&1)"
    if [ "${got}" = 200000 ]; then echo "  PASS: run ${i}"; PASS=$((PASS + 1))
    else echo "  FAIL: run ${i}: want 200000, got ${got}"; FAIL=$((FAIL + 1)); fi
done
echo "C2800: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
