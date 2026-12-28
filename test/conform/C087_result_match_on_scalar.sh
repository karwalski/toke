#!/usr/bin/env bash
# C087_result_match_on_scalar.sh — a `$ok`/`$err` match over a value KNOWN to
# be a non-union scalar is E4031 (story 127.202).
#
# THE DEFECT. Codegen lowers a result match as `value != 0 ? $ok : $err`.  Over
# a plain integer that is a zero test: `mt process.wait(h) {$ok:v v;$err:e 1}`
# — process.wait returns an i32 exit status — takes $err exactly when the
# child succeeded (printed 1 for an exit of 0), which broke `ooke compile`.
#
# WHAT IS ASSERTED.
#   1  a stdlib call whose interface states a scalar return (str.compare,
#      i64; until 127.596 this case was process.wait, which is now a real
#      i32!$waiterr): E4031, no fix; and the filed shape itself,
#      `mt process.wait(h) {$ok:x x;$err:e 1}`, now checks clean and takes
#      $ok for an exit of 0;
#   2  a user function returning i64, and a let bound to it: E4031 each;
#   3  a real T!E scrutinee checks clean and runs;
#   4  NOT judged, and must check clean and run: a bool (the zero test is the
#      truth test — `mt file.exists(p) {$ok:v v;$err:e false}`), and a str
#      (the zero test is the null test fallible pointer returns use).
#
# Negative control: TKC built from 84e1f4d — cases 1 and 2 check clean
# (2 of 9 red; 1b needs 127.596's std.process).  (The bool prints 0: the match's result slot is i64.)
#
# Story: 127.202

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
errs() { "${TKC}" --check "$1" 2>&1 | awk '/"severity":"error"/ && match($0,/"error_code":"[A-Z][0-9]+"/){printf "%s ",substr($0,RSTART+14,RLENGTH-15)}'; }
runs() { local f="$1"; shift; "${TKC}" "$f" -o "${WORK}/b" >/dev/null 2>&1 && "${WORK}/b" "$@" 2>/dev/null | tr '\n' ' '; }
fixes() { "${TKC}" --check "$1" 2>&1 | awk '/"error_code":"E4031"/ && /"fix":/{f=1} END{print f?"fix":"nofix"}'; }

cat > "${WORK}/p1.tk" <<'EOF'
m=t;
i=io:std.io;
i=s:std.str;
f=main():i64{
  let c=mt s.compare("a";"a") {$ok:x x;$err:e 1};
  io.println("\(c)");
  <0
};
EOF
expect "1-std-scalar-errors" "$(errs "${WORK}/p1.tk")" "E4031 "
expect "1-std-scalar-no-fix" "$(fixes "${WORK}/p1.tk")" "nofix"

cat > "${WORK}/p1b.tk" <<'EOF'
m=t;
i=io:std.io;
i=process:std.process;
f=main():i64{
  let h=process.spawn(@("true"));
  let c=mt h {$ok:v mt process.wait(v) {$ok:x x as i64;$err:e 1};$err:e 2};
  io.println("\(c)");
  <0
};
EOF
expect "1b-process-wait-is-a-result-checks" "$(errs "${WORK}/p1b.tk")" ""
expect "1b-process-wait-is-a-result-runs"   "$(runs "${WORK}/p1b.tk" --allow-run)" "0 "

cat > "${WORK}/p2.tk" <<'EOF'
m=t;
i=io:std.io;
f=cnt(x:i64):i64{<x};
f=main():i64{
  let a=mt cnt(0) {$ok:v v;$err:e 9};
  let n=cnt(0);
  let b=mt n {$ok:v v;$err:e 9};
  <a+b
};
EOF
expect "2-user-scalar-and-binding" "$(errs "${WORK}/p2.tk")" "E4031 E4031 "

cat > "${WORK}/p3.tk" <<'EOF'
m=t;
i=io:std.io;
t=$er{$bad:i64};
f=cnt(x:i64):i64!$er{ if(x<0){<$er{$bad:x}}; <x };
f=main():i64{
  let a=mt cnt(0) {$ok:v v;$err:e 9};
  let b=mt cnt(0-1) {$ok:v v;$err:e 9};
  io.println("\(a) \(b)");
  <0
};
EOF
expect "3-error-union-checks" "$(errs "${WORK}/p3.tk")" ""
expect "3-error-union-runs"   "$(runs "${WORK}/p3.tk")" "0 9 "

cat > "${WORK}/p4.tk" <<'EOF'
m=t;
i=io:std.io;
i=file:std.file;
f=nm(x:i64):$str{<"n"};
f=main():i64{
  let e=mt file.exists("/nonexistent/aa") {$ok:v v;$err:e false};
  let s=mt nm(1) {$ok:v v;$err:e "z"};
  io.println("\(e) \(s)");
  <0
};
EOF
expect "4-bool-and-str-not-judged-check" "$(errs "${WORK}/p4.tk")" ""
expect "4-bool-and-str-not-judged-run"   "$(runs "${WORK}/p4.tk" --allow-read)" "0 n "

# 127.768: a `mut` whose every value is a plain integer is one too; one that is
# ever assigned a union or a map lookup is not judged.
cat > "${WORK}/p5.tk" <<'EOF'
m=t;
i=io:std.io;
t=$er{$bad:i64};
f=cnt(x:i64):i64!$er{ if(x<0){<$er{$bad:x}}; <x };
f=main():i64{
  let r=mut.0;let q=mt r{$ok:v v;$err:e 0-77};
  let s=mut.0;s=5;s=s+1;let w=mt s{$ok:v v;$err:e 0-77};
  let u=mut.0;u=mt cnt(1){$ok:v v;$err:e 0};let x=mt u{$ok:v v;$err:e 0-77};
  <0
};
EOF
n="$("${TKC}" --check "${WORK}/p5.tk" 2>&1 | grep -c '"error_code":"E4031"')"
expect "5-mut-that-only-holds-integers" "${n}" "3"
cat > "${WORK}/p6.tk" <<'EOF'
m=t;
i=io:std.io;
i=str:std.str;
t=$er{$bad:i64};
f=cnt(x:i64):i64!$er{ if(x<0){<$er{$bad:x}}; <x };
f=main():i64{
  let d=@("k":7;"z":0);
  let a=mut.0;a=d.get("z");let b=mut.0;b=a;
  let g=mut.0;g=str.toint("0");
  let k=mut.0;k=5;k=cnt(0-1);
  let h=mut.0;h=if(d.len>1){cnt(3)}el{cnt(4)};
  io.println("\(mt a{$ok:v v;$err:e 9}) \(mt b{$ok:v v;$err:e 9}) \(mt g{$ok:v v;$err:e 9}) \(mt k{$ok:v v;$err:e 9}) \(mt h{$ok:v v;$err:e 9})");
  <0
};
EOF
expect "6-mut-that-may-hold-a-union-checks" "$(errs "${WORK}/p6.tk")" ""
expect "6-mut-that-may-hold-a-union-runs"   "$(runs "${WORK}/p6.tk")" "0 0 0 9 3 "

echo "C087: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
