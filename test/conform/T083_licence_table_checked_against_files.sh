#!/usr/bin/env bash
# T083_licence_table_checked_against_files.sh -- make check-facts compares the
# licence table with LICENSING.md and with LICENSE files (story 132.164).
#
# THE DEFECT.  repos.md was compared only with the hand-written LICENCES table,
# so that table's wrong entry for loke (MIT; it is Apache 2.0, 132.163) was
# enforced, and LICENSING.md was compared with nothing.
#
# Each error below is planted in memory; nothing is written.
#
# Story: 132.164
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
PYTHONDONTWRITEBYTECODE=1 python3 - "${REPO_ROOT}" <<'PY'
import sys
root = sys.argv[1]
sys.path[:0] = [root + "/scripts", root + "/scripts/about"]
import verify_project_facts as v
import github_repo_descriptions as g
text = open(root + "/LICENSING.md", encoding="utf-8").read()
none = "/nonexistent-workspace"
passed = failed = 0
def check(name, ok):
    global passed, failed
    print(("  PASS: " if ok else "  FAIL: ") + name)
    passed, failed = passed + ok, failed + (not ok)
row = "| `loke` | Apache 2.0 |"
check("LICENSING.md agrees with the table", v.check_licensing_md(text) == [])
bad = v.check_licensing_md(text.replace(row, "| `loke` | MIT |"))
check("a wrong licence there is named", len(bad) == 1 and bad[0].startswith("loke:"))
line = [l for l in text.splitlines() if l.startswith(row)][0]
check("a missing repository is named",
      v.check_licensing_md(text.replace(line + "\n", "")) == ["loke: in LICENCES but not in the table"])
check("this repository's LICENSE agrees; the others are not judged when absent",
      v.check_licence_files(none) == ([], 1))
g.LICENCES["toke"] = "MIT"
bad, n = v.check_licence_files(none)
check("a table entry its LICENSE file contradicts is named", len(bad) == 1 and n == 1)
check("an unknown licence text is neither", v.licence_of("All rights reserved.") is None)
print("T083: %d passed, %d failed" % (passed, failed))
sys.exit(1 if failed else 0)
PY
