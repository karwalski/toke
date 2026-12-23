#!/usr/bin/env bash
# C2598_grep_q_under_pipefail.sh — no test script that sets pipefail ends a
# pipe in `grep -q` (127.673).
#
# THE DEFECT.  C037 failed now and then under load with every assertion's
# output correct.  Its checks were `printf '%s' "${cout}" | grep -q PAT`
# under `set -uo pipefail`.  `grep -q` exits at its first match without
# reading the rest of its input; if the producer still has bytes to write it
# gets SIGPIPE and exits 141, and pipefail makes 141 the pipeline's status.
# So a MATCH reads as a failure.  Whether it happens depends on the output
# size and on scheduling, which is why it was a flake and not a failure.
# 96 scripts under test/ (207 sites) had the shape.
#
# THE FIX, everywhere:  grep -q PAT <<<"${out}"    (a value: no pipe), or
#                       cmd | grep PAT >/dev/null   (grep reads to EOF).
# scripts/check_test_pipes.py fails any other `| grep -q`; this file runs it
# and pins it with controls.

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
CHK="${REPO_ROOT}/scripts/check_test_pipes.py"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

echo "C2598: no '| grep -q' under pipefail in test scripts (127.673)"
echo "--------------------------------------------------------------"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2594_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

# 1. The tree is clean.
if out="$(python3 -I "${CHK}" 2>&1)"; then
    pass "no tracked test script ends a pipe in grep -q under pipefail"
else
    fail "the tree has '| grep -q' under pipefail:"
    printf '%s\n' "${out}" | sed 's/^/      /' | head -10
fi

# 2. The checker flags the shapes it must, and only those.  A tracked file
# in a scratch repo: the checker reads `git ls-files test`.
R="${WORK}/repo"
mkdir -p "${R}/test"
cat > "${R}/test/bad.sh" <<'EOF'
set -uo pipefail
printf '%s' "${out}" | grep -q 'E4031' && echo a
echo "$x" | grep -qF "y" || echo b
"${TKC}" --check a.tk 2>&1 | grep -Eq 'E[0-9]+'; echo c
printf '%s' "${out}" | grep 'E1' | grep -v -q 'x' \
    && echo d
EOF
cat > "${R}/test/good.sh" <<'EOF'
set -uo pipefail
grep -q 'E4031' <<<"${out}" && echo a
"${TKC}" --check a.tk 2>&1 | grep -E 'E[0-9]+' >/dev/null; echo b
[ -n "$a" ] || grep -q 'x' f.log; echo c
# printf '%s' "${out}" | grep -q 'in a comment'
printf '%s' "${out}" | grep -c 'q-in-pattern -q'
EOF
cat > "${R}/test/nopipefail.sh" <<'EOF'
set -u
printf '%s' "${out}" | grep -q 'E4031'
EOF
git -C "${R}" init -q && git -C "${R}" add test >/dev/null 2>&1
neg="$(python3 -I "${CHK}" --root "${R}" 2>&1)"; nrc=$?
hits="$(grep '^FAIL ' <<<"${neg}")"
nbad="$(grep -c '^FAIL test/bad.sh:' <<<"${neg}")"
if [ "${nrc}" -eq 1 ] && [ "${nbad}" = "4" ] && [ "$(grep -c '^FAIL ' <<<"${neg}")" = "4" ]; then
    pass "the checker flags the 4 racy pipes (printf, echo, a command, a chain) and nothing else"
else
    fail "the checker flagged the wrong set (rc ${nrc}, want 1 and exactly bad.sh x4):"
    printf '%s\n' "${hits}" | sed 's/^/      /'
fi

# 3. The replacement shape is not racy.  A 70 KB value whose first line
# matches is past every pipe buffer this suite runs on; the here-string form
# must answer "match" every time.  (The pipe form is not asserted: whether it
# loses depends on the host's pipe buffer, so it is reported only.)
big="E4031
$(head -c 70000 /dev/zero | tr '\0' 'x')"
here=0; piped=0
for _ in 1 2 3 4 5 6 7 8 9 10; do
    grep -q 'E4031' <<<"${big}" || here=$((here + 1))
    { printf '%s' "${big}" 2>/dev/null; } | grep -q 'E4031' || piped=$((piped + 1))
done
if [ "${here}" -eq 0 ]; then
    pass "grep -q <<<\"\$v\" matches a 70 KB value 10 of 10 times (printf | grep -q lost ${piped} of 10 here)"
else
    fail "grep -q <<<\"\$v\" lost ${here} of 10 on a 70 KB value"
fi

echo "--------------------------------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
