#!/usr/bin/env bash
# C2451 -- the toke edit format (131.57): scripts/edit/toke_edit.py, the
# reference generator/applier for docs/spec/edit-format-v0.4.md.
#
# Runs scripts/edit/tests/test_toke_edit.py. What it pins:
#   - every candidate dialect applies and anti-applies in the layout it was
#     generated in (whole, udiff3, udiff0, v4a, span, srl, sr, srw, srwl);
#   - the canonical dialect (srw: SEARCH/REPLACE blocks matched over toke
#     tokens) generated against one layout applies to another, and its result
#     has the same `tkc --min` as the intended program, on in-tree fixtures,
#     with this tkc;
#   - srw refuses (never guesses) when the search text matches nowhere or
#     more than once, matches on token boundaries only, treats whitespace in
#     string literals and comments as significant, and never fuses two tokens
#     at a splice edge;
#   - a `tkc --lint` fix object ({span, replacement}) maps to an srw patch
#     that reproduces one --fix round and applies to the --min layout too;
#   - the golden vectors in scripts/edit/tests/vectors.json, which toke-mcp's
#     toke_edit tool also runs, give the recorded results.
#
# Story: 131.57
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PY="${TKC_PY:-python3}"
command -v "${PY}" >/dev/null 2>&1 || { echo "CONFORM-SKIP: ${PY} not found"; exit 0; }
"${PY}" -c 'import pytest' 2>/dev/null || { echo "CONFORM-SKIP: pytest not installed (python3 -m pip install pytest, or set TKC_PY to a python that has it)"; exit 0; }
cd "${REPO_ROOT}" || exit 1
OUT="$(TKC="${TKC}" "${PY}" -m pytest -q -p no:cacheprovider scripts/edit/tests/test_toke_edit.py 2>&1)"
RC=$?
echo "${OUT}" | grep -E 'passed|failed|error' | tail -3
if [ ${RC} -ne 0 ]; then echo "${OUT}" | tail -40; echo "FAIL: C2451"; exit 1; fi
# The one deliberate skip is v4a on a pair that changes the end-of-file
# newline (the envelope cannot express it). Any other skip means a tkc-backed
# test did not run.
NSKIP="$(echo "${OUT}" | grep -oE '[0-9]+ skipped' | grep -oE '[0-9]+' || echo 0)"
if [ "${NSKIP:-0}" -ne 1 ]; then echo "FAIL: C2451 -- expected exactly 1 skip, got ${NSKIP:-0}"; exit 1; fi
echo "PASS: C2451 edit format"
