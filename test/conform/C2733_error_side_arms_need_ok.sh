#!/usr/bin/env bash
# C2733_error_side_arms_need_ok.sh -- a match on a fallible result with no arm
# for its success is E4010; and an error variant bound by a flat match has the
# variant's width (story 127.721).
#
# THE DEFECT.  `mt t(5){$a:a "a";$b:b "err"}` over `t(x):i64!$sum` passed
# --check and the build stopped with E9003 at 0:0 (E9005 for three arms); one
# arm, or a value that is a sum itself, built and ran the wrong arm.
# `mt r(n){$ok:v ..;$p:b "\(b+100)"}` with `$p:u8` holding 200 printed 300.
# (The `$err:e` binding's own width is C2655's case 16.)
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> -- 9 red:
# all but the "stays" rows.
#
# Story: 127.721

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
export TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

H='m=a;
i=io:std.io;
i=s:std.str;
i=fl:std.file;
t=$rec{x:i64;y:i64};
t=$sm{$a:i64;$b:$str};
t=$s2{$a:$str;$b:$str};
t=$s3{$a:$str;$b:$str;$c:$str};
t=$ns{$p:u8;$q:i8};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=bs(n:i64):i64!$str{if(n>0){<$err("boom")};<0};
f=bi(n:i64):$str!i64{if(n>0){<$err(7)};<"q"};
f=bm(n:i64):i64!$sm{if(n>0){<$sm{$a:n}};<0};
f=nn(n:i64):i64!$none{if(n>0){<$none{}};<0};
f=t2(x:i64):i64!$s2{if(x>0){<$s2{$a:"aa"}};<0};
f=t3(x:i64):i64!$s3{if(x>0){<$s3{$a:"aa"}};<0};
f=ts(x:i64):$s2!$rec{<$s2{$a:"aa"}};
f=tn(x:i64):i64!$ns{if(x>0){<$ns{$p:200 as u8}};<0};'

# chk <functions> -- "<code>:<expected>:<got>[:fix] ..", or "ok"
chk() {
    printf '%s\n%s\nf=main():i64{<0};\n' "${H}" "$1" > c.tk
    "${TKC}" --check c.tk > c.out 2>&1
    python3 - <<'PY'
import json
out = []
for l in open("c.out"):
    try: j = json.loads(l)
    except ValueError: continue
    if j.get("severity") == "error":
        out.append("%s:%s:%s%s" % (j["error_code"], j.get("expected", ""), j.get("got", ""),
                                   ":fix" if "fix" in j else ""))
print(" ".join(out) or "ok")
PY
}
table() { while IFS='|' read -r name want body; do expect "${name}" "$(chk "${body}")" "${want}"; done; }

# run <-O> <functions> <statements of main> -- its output, space separated
run() {
    printf '%s\n%s\nf=main():i64{%s;<0};\n' "${H}" "$2" "$3" > r.tk; rm -f r
    tk_build "${TKC}" --allow-all "$1" r.tk --out r > r.out 2>&1
    if [ -x r ]; then tk_run ./r 2>&1 | tr '\n' ' '; else printf 'build-failed '; head -c 300 r.out; fi
}

table <<'L'
every error variant|E4010:an '$ok' arm:missing|f=a(n:i64):$str{<mt t2(n){$a:a "a";$b:b "err"}};
three of them|E4010:an '$ok' arm:missing|f=a(n:i64):$str{<mt t3(n){$a:a "a";$b:b "b";$c:c "c"}};
one of them|E4010:an '$ok' arm:missing|f=a(n:i64):$str{<mt t2(n){$a:a "a"}};
as a statement|E4010:an '$ok' arm:missing|f=a(n:i64):$str{mt t2(n){$a:a io.println("a");$b:b io.println("b")};<"x"};
let-bound|E4010:an '$ok' arm:missing|f=a(n:i64):$str{let r=t2(n);<mt r{$a:a "a";$b:b "err"}};
a std sum|E4010:an '$ok' arm:missing|f=a(n:i64):$str{<mt fl.read("/q"){$notfound:e "nf";$permission:e "p";$io:e "io"}};
the ok value's variants|E4010:an '$ok' arm:missing|f=a(n:i64):$str{<mt ts(n){$a:a "a";$b:b "b"}};
it stays: with $ok|ok|f=a(n:i64):$str{<mt t2(n){$ok:v "ok";$a:a "a";$b:b "err"}};
it stays: by type names|ok|f=a(n:i64):$str{<mt bad(n){$i64:v "ok";$rec:e "err"}};
it stays: a std error by its name|ok|f=a(n:i64):$str{<mt s.toint("z"){$parseerr:e "pe";$ok:v "ok"}};
it stays: a sum's own match|ok|f=a(q:$s2):$str{<mt q{$a:a "a";$b:b "b"}};
L
F='f=a(n:i64):$str{<mt tn(n){$ok:v "ok";$p:b "\(b+100) \(~b)";$q:b "q\(b+1)"}};'
for O in -O0 -O2; do
    expect "a flat arm's width ${O}" "$(run "${O}" "${F}" 'io.println(a(5));io.println(a(0))')" "44 55 ok "
done

echo
echo "C2733_error_side_arms_need_ok: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
