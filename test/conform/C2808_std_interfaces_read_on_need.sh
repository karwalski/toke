#!/usr/bin/env bash
# C2808_std_interfaces_read_on_need.sh -- a program that calls only its own
# functions is compiled without reading the std interface files.
#
#   - The emitter looked every callee up among the std symbols, so one user
#     function made tkc open and parse all 66 .tki files, 54M of the 86M
#     instructions a five-line program took.
#   - The parse looked for a record's optional keys to the end of the file.
#
# Whether the files were read is seen through a decoy: an interface that gives
# the program's own symbol as the C name of an f64 export. Read, it changes the
# code emitted for the call. The last case checks that an export's fields are
# read from its own record when the program does use the module.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.784
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2808"
mkdir -p "${WORK}/fk/src/stdlib" "${WORK}/fk/stdlib" && cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cp "${REPO_ROOT}"/stdlib/*.tki fk/stdlib/
: > fk/src/stdlib/tk_runtime.c   # tkc wants it there; nothing is linked
cat > fk/stdlib/zz.tki <<'J'
{"schema_version":"1.0","module":"std.zz","exports":[
 {"kind":"extern_c","name":"zz.decoy","params":["i64"],"return":"f64","c_name":"p_fib"},
 {"kind":"extern_c","params":["i64"],"note":{"name":"no.no","return":"i64","c_name":"nope"},"c_name":"zzraw","return":"f64","name":"zz.raw","ownership":"static"}
]}
J
emit() { TKC_STDLIB_DIR="$1" "${TKC}" --emit-llvm --out "$2" "$3" > emit.log 2>&1; }

printf 'm=p;f=fib(n:i64):i64{if(n<2){<n};<fib(n-1)+fib(n-2)};f=main():i64{<fib(10)};\n' > own.tk
if emit "${REPO_ROOT}/src/stdlib" own_a.ll own.tk && emit "${WORK}/fk/src/stdlib" own_b.ll own.tk; then
    if cmp -s own_a.ll own_b.ll; then ok "own functions only: no interface read"
    else bad "own functions only: the decoy was read: $(diff own_a.ll own_b.ll | head -4 | tr '\n' ' ')"; fi
else bad "own functions only: $(head -c 300 emit.log)"; fi

# Nothing implements zz.raw, so it is refused, naming the C symbol the interface
# gives: the record's own c_name, not the one nested in its note.
printf 'm=p;i=zz:std.zz;f=main():i64{let a=zz.raw(1);<0};\n' > use.tk
if emit "${WORK}/fk/src/stdlib" use.ll use.tk; then bad "zz.raw: accepted"
elif grep '"error_code":"E4027"' emit.log | grep -F "link against 'zzraw'" > /dev/null; then ok "an export's fields are its own"
else bad "zz.raw: $(head -c 400 emit.log)"; fi

echo "C2808: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
