#!/usr/bin/env bash
# C2789_build_leaves_no_temp_dir.sh — a multi-file build removes its
# /tmp/tkc_proj_* folder, whether it passes or fails (127.749).
#
# THE FAULT.  The build unlinked its .ll files and left the folder and every
#   .tki in it; nothing clears /tmp between restarts (one machine held 7,502).
# HOW IT IS SEEN.  Other builds may run at the same time, so folders are not
#   counted: each module here has a name of its own, and no folder may hold it.
#
# Story: 127.749
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_tempdir_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
# a module name no other build uses (letters only: a toke identifier)
U="u$(printf '%s' "$$$(date +%s)" | tr -dc '0-9' | tr '0-9' 'a-j')"
left() { find /tmp/ -maxdepth 2 -path '/tmp/tkc_proj_*' -name "$1.tki" 2>/dev/null | wc -l | tr -d ' '; }

build() {  # $1 label, $2 module, $3 want rc (0 or fail), main's source on stdin
    printf 'm=%s;\nf=one():i64{<1};\n' "$2" > "$2.tk"
    cat > main.tk
    "${TKC}" --out app "$2.tk" main.tk > log 2>&1; local rc=$?
    if [ "$3" = 0 ] && [ "${rc}" -ne 0 ]; then bad "$1: build failed"; head -3 log | sed 's/^/        /'; return; fi
    if [ "$3" = fail ] && [ "${rc}" -eq 0 ]; then bad "$1: build passed"; return; fi
    local n; n="$(left "$2")"
    if [ "${n}" = 0 ]; then ok "$1 (exit ${rc}): nothing left in /tmp"
    else bad "$1 (exit ${rc}): ${n} folder(s) left holding $2.tki"; fi
}
build "a build that passes" "${U}a" 0 <<TOKE
m=main;
i=l:${U}a;
f=main():i64{<l.one()-1};
TOKE
if ./app; then ok "the program runs"; else bad "the program exits $?"; fi
build "a type error in the second file" "${U}b" fail <<TOKE
m=main;
i=l:${U}b;
f=main():i64{<"x"};
TOKE
build "a parse error in the second file" "${U}c" fail <<TOKE
m=main;
f=main(:i64{<0};
TOKE
build "no main" "${U}d" fail <<TOKE
m=other;
i=l:${U}d;
f=two():i64{<l.one()+1};
TOKE
export TKC_CC="${WORK}/failcc"
printf '#!/bin/sh\nexit 1\n' > failcc; chmod +x failcc
build "a link step that fails" "${U}e" fail <<TOKE
m=main;
i=l:${U}e;
f=main():i64{<l.one()-1};
TOKE

echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
