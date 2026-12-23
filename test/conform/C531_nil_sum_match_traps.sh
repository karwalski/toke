#!/usr/bin/env bash
# C531_nil_sum_match_traps.sh — `mt` on a nil sum value traps RT005; it never
# reads the tag through a null pointer (story 121.51 item 2).
#
# THE DEFECT.  llvm.c's sum-tag switch (114.41) loaded slot 0 of the
# scrutinee's box without a null test.  A sum value can be nil: a map miss
# (`m.get("zz")` on an @(str:$shape) map) handed to a `$shape` parameter, or
# an `$err:e` payload the callee never boxed (db.open's glue stores no box)
# handed to a `$dberr` parameter.  At -O0 that is SIGSEGV; at -O2 the
# optimiser treats the undefined load as unreachable, and the db program
# printed "ok" for a failed open -- a silent wrong answer (R2, 121.51).
#
# NOW: the switch tests the box for null first and calls tk_nil_trap, the
# 124.2d field-read guard: "RT005: nil dereference", exit 1, at -O0 and -O2.
#
# Negative control: TKC=<main d3a083b8's toke> -- case 1 exits 139 at both
# levels; case 2 exits 139 at -O0 and prints "ok" rc=0 at -O2.  Case 3 (a
# non-nil sum) is green on both.
#
# 127.244: a lookup is `V!$err` to the checker, so case 1's map miss no
# longer reaches the match: `nm(m.get("zz"))` is E4031 at --check (C881),
# which case 1 now asserts.  The runtime guard was then asserted by case 2
# alone, until 127.638 (below).
#
# 127.638: 127.588 made db.open raise $connection (its glue boxes the error),
# so case 2 now takes its "conn" branch and no std call hands the match a nil
# box any more: the runtime guard had no producer.  Case 4 gives it one that
# stays nil by construction.  The program's IR (--emit-llvm) is changed in
# one place: main calls the emitted `nm` with a null box (`i8* null`) right
# after tk_runtime_init, before tk_main runs.  It is built by the same clang
# at -O0 and -O2 and linked against the std.io closure (stdlib_link_set.sh
# --objects).  The match must trap RT005, exit 1, and print nothing from
# tk_main; at -O2 the inliner sees the constant null, which is where 121.51's
# "silent ok" came from.
#   Negative control (mutation): C531_STRIP_GUARD=1 removes the null test
#   from the emitted IR (`br i1 %tN, label %nil_trapK, label %nil_okM` ->
#   `br label %nil_okM`, what llvm.c emitted before 121.51); case 4 then
#   fails at both levels (rc 139 at -O0, a trap rc 133 at -O2 on Darwin).
#
# Story: 121.51, 127.638
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
# run SRC OPT: stdout|, then the stderr line, then rc.
run() {
    rm -f b
    "${TKC}" --allow-all "$2" --out b "$1" >/dev/null 2>&1 || { echo "build-failed"; return; }
    ./b > o 2> e; local rc=$?
    echo "$(tr '\n' '|' < o)$(head -1 e) rc=${rc}"
}

cat > m.tk <<'EOF2'
m=m;
i=io:std.io;
t=$shape{$a:i64;$b:i64};
f=nm(s:$shape):str{ <mt s {$a:x "a"; $b:y "b"} };
f=main():i64{
  let m=@("k":$shape{$b:2});
  io.println(nm(m.get("k")));
  io.println(nm(m.get("zz")));
  <0
};
EOF2
expect "1 a map miss handed to a \$shape parameter is E4031 (127.244)" \
    "$("${TKC}" --check m.tk 2>&1 | grep -o "\"error_code\":\"E4031\"" | sort -u)" '"error_code":"E4031"'

cat > d.tk <<'EOF2'
m=d;
i=io:std.io;
i=db:std.db;
f=why(e:$dberr):str{ <mt e {$connection:m "conn"; $query:m "q"; $notfound:m "nf"; $constraint:m "c"} };
f=main():i64{
  let r=mt db.open("/nonexistent-c531/dir/x.db") { $ok:h "ok"; $err:e why(e) };
  io.println(r);
  <0
};
EOF2
for o in -O0 -O2; do
    out="$(run d.tk "${o}")"
    # If db.open's glue ever boxes its error, `e` is no longer nil and the
    # case names a variant instead; either is correct, "ok" never is.
    case "${out}" in
        "RT005: nil dereference rc=1"|"conn| rc=0") out="trap-or-variant" ;;
    esac
    expect "2 an unboxed \$err payload matched as \$dberr ${o}" "${out}" "trap-or-variant"
done

cat > c.tk <<'EOF2'
m=c;
i=io:std.io;
t=$shape{$a:i64;$b:i64;$c:str};
f=nm(s:$shape):str{ <mt s {$a:x "a\(x)"; $b:y "b\(y)"; $c:z "c\(z)"} };
f=main():i64{
  io.println("\(nm($shape{$a:1})) \(nm($shape{$b:2})) \(nm($shape{$c:"z"}))");
  <0
};
EOF2
for o in -O0 -O2; do
    expect "3 control: non-nil sums ${o}" "$(run c.tk "${o}")" "a1 b2 cz| rc=0"
done

# ── 4. the emitted match on a null box (127.638) ──────────────────────────
cat > n.tk <<'EOF2'
m=n;
i=io:std.io;
t=$shape{$a:i64;$b:i64};
f=nm(s:$shape):str{ <mt s {$a:x "a"; $b:y "b"} };
f=main():i64{
  io.println(nm($shape{$b:2}));
  <0
};
EOF2
CLANG="${TKC_CC:-clang}"
S="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
CF=(-std=c99 -D_GNU_SOURCE -O1 -iquote "${S}" -I"${S}" -I"${REPO_ROOT}/src")
n_objs=""; n_flags=""
if "${TKC}" --allow-all --emit-llvm --out n.ll n.tk >n.cl 2>&1 && [ -f n.ll ] \
   && n_objs="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --tkc "${TKC}" --stdlib "${S}" \
                 --cc "${CLANG}" --objects io -- "${CF[@]}")" \
   && n_flags="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --tkc "${TKC}" --stdlib "${S}" --flags io)"; then
    N_OBJ=(); while IFS= read -r l; do [ -n "$l" ] && N_OBJ+=("$l"); done <<< "${n_objs}"
    N_FLAGS=(); for f in ${n_flags}; do N_FLAGS+=("$f"); done
    # One edit: a null-box call to nm right after the runtime is initialised.
    python3 - n.ll n_nil.ll "${C531_STRIP_GUARD:-0}" <<'PY'
import re, sys
src, dst, strip = sys.argv[1], sys.argv[2], sys.argv[3] == "1"
s = open(src).read()
init = "  call void @tk_runtime_init(i32 %argc, i8** %argv)\n"
m = re.search(r"^define [^\n]*@(\w+_nm)\(i8\* %s\.arg\)", s, re.M)
if s.count(init) != 1 or not m:
    sys.exit("C531 case 4: the emitted IR no longer has the shape this case edits "
             "(one tk_runtime_init call in main, an nm(i8*) function)")
s = s.replace(init, init + "  %c531 = call fastcc i64 @" + m.group(1) + "(i8* null)\n")
if strip:
    s = re.sub(r"br i1 %t\d+, label %(nil_trap\d+), label %(nil_ok\d+)", r"br label %\2", s)
open(dst, "w").write(s)
PY
    for o in -O0 -O2; do
        rm -f nb o e
        if [ ! -f n_nil.ll ] || ! "${CLANG}" -w "${o}" n_nil.ll "${N_OBJ[@]}" "${N_FLAGS[@]+"${N_FLAGS[@]}"}" -o nb >nb.cl 2>&1; then
            out="build-failed: $(head -c 300 nb.cl 2>/dev/null)"
        else
            ./nb > o 2> e; rc=$?
            out="$(tr '\n' '|' < o)$(head -1 e) rc=${rc}"
        fi
        expect "4 the emitted match on a null \$shape box traps RT005 ${o}" "${out}" "RT005: nil dereference rc=1"
    done
else
    expect "4 build the null-box program (--emit-llvm and the std.io link set)" \
        "failed: $(head -c 300 n.cl 2>/dev/null)" "built"
fi

echo "C531: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
