#!/usr/bin/env bash
# C2591_db_vecstore_open_err_payloads.sh — db.open, vecstore.open and
# vecstore.collection raise a real error box, so `$err:e` binds the variant
# and the message (127.588).
#
# THE DEFECT.  These three were the whole of stdlib_tables.c's bare-glue
# list: `T!E` exports whose glue returned a bare 0 on failure and stored no
# box.  The compiler took the $err arm on the value sentinel, with `e` nil,
# so `mt e {$connection:m ..}` died "RT005: nil dereference" (C531 case 2
# exercised exactly that for db.open).  db.open now raises $connection with
# sqlite's reason (db_connect_why), vecstore.open / vecstore.collection raise
# $ioerr, all three clear the slot on success, and the bare list is empty.
#
# Cases:
#   1 db.open on a path in a missing directory, nested match -> conn|db.open: ...
#   2 the same, flat error-variant form                      -> flat-conn|...
#   3 db.open(":memory:") after the failure takes $ok (the slot is cleared)
#   4 vecstore.open("") -> ioerr|vecstore.open: empty path
#   5 vecstore.collection with a '/' in the name -> ioerr|...invalid collection name: a/b
#   6 a let-bound vecstore.collection failure binds the payload too (135.16)
#   7 vecstore.collection with a good name after the failures takes $ok
#   8 C375 reports 0 bare-listed exports and no problem
#
# Negative control: C2591_STDLIB=<a tree at fddf326b>/src/stdlib — case 1
# dies "RT005: nil dereference" (every case red).
#
# Story: 127.588
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${C2591_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
mkdir -p "${WORK}/vs"
cat > "${WORK}/p.tk" <<'EOF'
m=main;i=io:std.io;i=db:std.db;i=vs:std.vecstore;i=s:std.str;
f=main():i64{
  io.println(mt db.open("nodir-c2591/x.db") {$ok:h "ok";$err:e mt e {$connection:m s.concat("conn|";m);$query:m "q";$notfound:m "nf";$constraint:m "c"}});
  io.println(mt db.open("nodir-c2591/x.db") {$ok:h "ok";$connection:m s.concat("flat-conn|";m);$query:m "q";$notfound:m "nf";$constraint:m "c"});
  io.println(mt db.open(":memory:") {$ok:h "ok";$err:e "err"});
  io.println(mt vs.open("") {$ok:h "ok";$err:e mt e {$ioerr:m s.concat("ioerr|";m);$dimmismatch:m "dim";$notfound:m "nf"}});
  let st=mt vs.open("vs") {$ok:h h;$err:e <1};
  io.println(mt vs.collection(st;"a/b") {$ok:c "ok";$err:e mt e {$ioerr:m s.concat("ioerr|";m);$dimmismatch:m "dim";$notfound:m "nf"}});
  let lb=vs.collection(st;"");
  io.println(mt lb {$ok:c "ok";$ioerr:m s.concat("let|";m);$dimmismatch:m "dim";$notfound:m "nf"});
  io.println(mt vs.collection(st;"docs") {$ok:c "ok";$err:e "err"});
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" -o "${WORK}/b" > "${WORK}/build.log" 2>&1; then
    echo "FAIL build"; head -c 900 "${WORK}/build.log"; echo; echo "C2591: 0 passed, 1 failed"; exit 1
fi
OUT="$( (cd "${WORK}" && ./b) 2>&1)"
line() { printf '%s\n' "${OUT}" | sed -n "$1p"; }
expect "1-db-open-nested"   "$(line 1)" "conn|db.open: unable to open database file: nodir-c2591/x.db"
expect "2-db-open-flat"     "$(line 2)" "flat-conn|db.open: unable to open database file: nodir-c2591/x.db"
expect "3-db-open-ok"       "$(line 3)" "ok"
expect "4-vs-open-empty"    "$(line 4)" "ioerr|vecstore.open: empty path"
expect "5-vs-coll-invalid"  "$(line 5)" "ioerr|vecstore.collection: invalid collection name: a/b"
expect "6-let-bound"        "$(line 6)" "let|vecstore.collection: invalid collection name: "
expect "7-vs-coll-ok"       "$(line 7)" "ok"
C375="$(C375_ROOT="$(cd "${TKC_STDLIB_DIR}/../.." && pwd)" bash "${SCRIPT_DIR}/C375_err_slot_glues.sh" 2>&1 | grep -c -E '0 listed bare|C375: OK')"
expect "8-c375-bare-list-empty" "${C375}" "2"
echo "C2591: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
