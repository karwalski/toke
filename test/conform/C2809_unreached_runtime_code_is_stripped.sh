#!/usr/bin/env bash
# C2809 -- a program does not carry runtime code it cannot reach (127.787).
#
# THE BUG: every program linked the whole runtime.  An empty one imported 82
# libSystem functions, and macOS spends about 60k instructions binding each at
# launch, so every function added to the runtime slowed every program's start.
#
# ASSERTED: 1. an empty program holds neither the network gate nor SHA-256;
#           2. a -g build keeps both (and so shows that 1 looks for real names);
#           3. a program that uses SHA-256 keeps it and answers correctly.
# Negative control: the compiler before the fix fails 1 and passes 2 and 3.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TKC="${TKC:-${ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${ROOT}/src/stdlib}"
[ -x "${TKC}" ] || { echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; }
command -v nm >/dev/null 2>&1 || { echo "FAIL: nm not found"; exit 1; }
W="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2809_XXXXXX")"; trap 'rm -rf "${W}"' EXIT
FAIL=0
bad() { echo "FAIL: $1"; FAIL=1; }
# grep reads to the end: with -q it closes the pipe early, and pipefail then
# reports the writer's SIGPIPE as "not found".
has() { nm "$1" 2>/dev/null | awk '{print $NF}' | sed 's/^_//' | grep -x "$2" >/dev/null; }

printf 'm=e;\nf=main():i64{<0};\n' > "${W}/e.tk"
"${TKC}" --out "${W}/e" "${W}/e.tk" >"${W}/log" 2>&1 || { cat "${W}/log"; bad "empty program does not build"; }
"${TKC}" -g --out "${W}/eg" "${W}/e.tk" >"${W}/log" 2>&1 || { cat "${W}/log"; bad "empty program does not build with -g"; }
"${W}/e" || bad "empty program exits $?"
has "${W}/e" main || bad "nm lists no main in the empty program"
for s in tk_cap_require_net crypto_sha256; do
  has "${W}/e" "$s" && bad "an empty program still holds $s"
  has "${W}/eg" "$s" || bad "a -g build does not hold $s"
done

cat > "${W}/h.tk" <<'T'
m=h;
i=c:std.crypto;
i=s:std.str;
i=o:std.io;
f=main():i64{o.println(c.tohex(c.sha256(s.bytes("abc"))));<0};
T
if "${TKC}" --out "${W}/h" "${W}/h.tk" >"${W}/log" 2>&1; then
  got="$("${W}/h")"
  [ "${got}" = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" ] || bad "sha256(abc) = ${got}"
else cat "${W}/log"; bad "the sha256 program does not build"; fi
[ "${FAIL}" -eq 0 ] && echo "PASS: C2809"
exit "${FAIL}"
