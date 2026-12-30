#!/usr/bin/env bash
# C2730_returned_union_raises.sh -- a fallible value keeps its error wherever
# it goes: returned with no `!`, yielded by an `if` or an `mt` arm, copied, or
# matched afterwards (story 127.725).
#
# THE DEFECT.  Codegen knew a fallible value only as a direct call, or a
# `let` bound to one.  `f=a(n:i64):i64!$rec{<bad(n)}` stored "ok" in the error
# slot on its way out, so the caller of a failing a(8) got `$ok` 0.  So did
# `let r=bad(n);<r`, a call of another module, std.str or a function value,
# `h()` of a task, `<m.get(k)`, and every `if`, `mt` arm or copy that yielded
# one; `mt (if(c){f()}el{g()}){..}` judged the value 0 instead.
#
# NOW `<u` with `u` of the function's own `T!$E` is the propagation it reads
# as (semantics.md 5.1): the caller sees the error u holds.
#
# Every row's a(8) fails and its a(0) succeeds; both answers are printed by a
# caller that matches.  `wreck()` runs between a binding and its use in the
# let rows and leaves another error in the slot.
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> --
# every row but "a call with !" red, at -O0 and -O2.
#
# Story: 127.725

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
export TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

cat > lib.tk <<'EOF'
m=lib;
t=$rec2{x:i64;y:i64};
f=bad2(n:i64):i64!$rec2{if(n>0){<$rec2{x:n;y:1}};<0};
EOF
cat > head.tk <<'EOF'
i=io:std.io;
i=s:std.str;
i=js:std.json;
i=l:lib;
t=$rec{x:i64;y:i64};
t=$sm{$a:i64;$b:$str};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=bs(n:i64):i64!$str{if(n>0){<$err("boom")};<0};
f=ss(n:i64):$str!$str{if(n>0){<$err("boom")};<"q"};
f=bi(n:i64):$str!i64{if(n>0){<$err(7)};<"q"};
f=bm(n:i64):i64!$sm{if(n>0){<$sm{$a:n}};<0};
f=bv(n:i64):void!$rec{if(n>0){<$rec{x:n;y:1}};<};
f=bf(n:i64):f64!$rec{if(n>0){<$rec{x:n;y:1}};<1.5};
f=bb(n:i64):bool!$rec{if(n>0){<$rec{x:n;y:1}};<false};
f=bu(n:i64):u8!$rec{if(n>0){<$rec{x:n;y:1}};<200 as u8};
f=br2(n:i64):$rec!$sm{if(n>0){<$sm{$a:n}};<$rec{x:1;y:2}};
f=nn(n:i64):i64!$none{if(n>0){<$none{}};<0};
f=wreck():i64{<mt bad(99){$ok:v v;$err:e e.x}};
EOF
# name | how the error prints | a(8) | a(0) | the function
cat > one.txt <<'EOF'
a call|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<bad(n)};
a call in parentheses|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<(bad(n))};
a call with !, as before|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<bad(n)!$rec};
a let|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=bad(n);let k=wreck();<r};
a mut|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=mut.bad(0);r=bad(n);let k=wreck();<r};
a mut that began as a plain value|rec|err 8|ok 5|f=a(n:i64):i64!$rec{let r=mut.5;if(n>3){r=bad(n)};<r};
a copy|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=bad(n);let z=r;let k=wreck();<z};
a copy, matched|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=bad(n);let z=r;let k=wreck();<mt z{$ok:v v;$err:e e}};
an if|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<if(n>3){bad(n)}el{bad(0)}};
an if, the other branch|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<if(n<3){bad(0)}el{bad(n)}};
an el if|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<if(n<3){bad(0)}el if(n>9){bad(1)}el{bad(n)}};
an if yielding a binding|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=bad(n);<if(n>3){let k=wreck();r}el{bad(0)}};
a let of an if|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=if(n>3){bad(n)}el{bad(0)};let k=wreck();<r};
an if, matched, str error|val|err boom|ok 0|f=a(n:i64):i64!$str{<mt (if(n>3){bs(n)}el{bs(0)}){$ok:v v;$err:e <e}};
an $ok arm|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<mt bs(0){$ok:v bad(n);$err:e bad(0)}};
an $ok arm beside the error|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<mt bad(0){$ok:v bad(n);$err:e e}};
a sum's arm|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let q=$sm{$a:n};<mt q{$a:z bad(z);$b:z bad(0)}};
a let of a match|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=mt bs(0){$ok:v bad(n);$err:e bad(0)};let k=wreck();<r};
a match of a match|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<mt (mt bs(0){$ok:v bad(n);$err:e bad(0)}){$ok:v v;$err:e e}};
a match in an if|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<if(n>3){mt bs(0){$ok:v bad(n);$err:e bad(0)}}el{bad(0)}};
a closure's body|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let g=fn(k:i64):i64!$rec{<bad(k)};<g(n)};
a closure called where it stands|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<fn(k:i64):i64!$rec{let r=bad(k);<r}(n)};
an if in a closure|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let g=fn(k:i64):i64!$rec{<if(k>3){bad(k)}el{bad(0)}};<g(n)!$rec};
a function value|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let g=&bad;<g(n)};
an element called|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let g=@(&bad);<g.get(0)(n)};
another module|rec|err 8|ok 0|f=a(n:i64):i64!$rec2{<l.bad2(n)};
another module, let|rec|err 8|ok 0|f=a(n:i64):i64!$rec2{let r=l.bad2(n);let k=wreck();<r};
a std call|any|err|ok 0|f=a(n:i64):i64!$parseerr{<s.toint(if(n>3){"zz"}el{"0"})};
a std call, let|any|err|ok 0|f=a(n:i64):i64!$parseerr{let r=s.toint(if(n>3){"zz"}el{"0"});let k=wreck();<r};
a std call, if|any|err|ok 0|f=a(n:i64):i64!$parseerr{<if(n>3){s.toint("zz")}el{s.toint("0")}};
std.json|any|err|ok 0|f=a(n:i64):i64!$jsonerr{let j=js.dec("{\"q\":0}")!$jsonerr;<js.i64(j;if(n>3){"z"}el{"q"})};
a task's result|rec|err 8|ok 0|f=a(n:i64):i64!$rec{sc{let h=sc bad(n);<h()}};
a task's result, let|rec|err 8|ok 0|f=a(n:i64):i64!$rec{sc{let h=sc bad(n);let r=h();<r}};
from inside an sc block|rec|err 8|ok 0|f=a(n:i64):i64!$rec{sc{let h=sc wreck();let z=h();<bad(n)}};
from inside a loop|rec|err 8|ok 0|f=a(n:i64):i64!$rec{lp(let i=0;i<3;i=i+1){if(i==1){<bad(n)}};<5};
from inside an arena|rec|err 8|ok 0|f=a(n:i64):i64!$rec{{arena <bad(n)}};
from both branches of an if statement|rec|err 8|ok 0|f=a(n:i64):i64!$rec{if(n>3){<bad(n)}el{<bad(0)}};
a str error|val|err boom|ok 0|f=a(n:i64):i64!$str{<bs(n)};
a str value and error|val|err boom|ok q|f=a(n:i64):$str!$str{<ss(n)};
a str value and error, let|val|err boom|ok q|f=a(n:i64):$str!$str{let r=ss(n);let k=wreck();<r};
a scalar error|val|err 7|ok q|f=a(n:i64):$str!i64{<bi(n)};
a scalar error, if|val|err 7|ok q|f=a(n:i64):$str!i64{<if(n>3){bi(n)}el{bi(0)}};
a sum error|sum|err a 8|ok 0|f=a(n:i64):i64!$sm{<bm(n)};
a sum error, let|sum|err a 8|ok 0|f=a(n:i64):i64!$sm{let r=bm(n);let k=wreck();<r};
a sum error, if|sum|err a 8|ok 0|f=a(n:i64):i64!$sm{<if(n>3){bm(n)}el{bm(0)}};
an f64|rec|err 8|ok 1.5|f=a(n:i64):f64!$rec{<bf(n)};
an f64, if|rec|err 8|ok 1.5|f=a(n:i64):f64!$rec{<if(n>3){bf(n)}el{bf(0)}};
a bool|rec|err 8|ok false|f=a(n:i64):bool!$rec{<bb(n)};
a bool, let|rec|err 8|ok false|f=a(n:i64):bool!$rec{let r=bb(n);<r};
a bool, if|rec|err 8|ok false|f=a(n:i64):bool!$rec{<if(n>3){bb(n)}el{bb(0)}};
a u8|rec|err 8|ok 200|f=a(n:i64):u8!$rec{<bu(n)};
a u8, let|rec|err 8|ok 200|f=a(n:i64):u8!$rec{let r=bu(n);<r};
a u8, if|rec|err 8|ok 200|f=a(n:i64):u8!$rec{<if(n>3){bu(n)}el{bu(0)}};
a map lookup|any|err|ok 0|f=a(n:i64):i64!$none{let m=@("k":0);<m.get(if(n>3){"z"}el{"k"})};
a $none error|any|err|ok 0|f=a(n:i64):i64!$none{<nn(n)};
a $none error, yielded by its arm|any|err|ok 0|f=a(n:i64):i64!$none{<mt nn(n){$ok:v v;$err:e e}};
EOF
# the build of these failed before, or they trapped
cat > two.txt <<'EOF'
a void function|voidrec|err 8|ok|f=a(n:i64):void!$rec{<bv(n)};
a void function, if|voidrec|err 8|ok|f=a(n:i64):void!$rec{<if(n>3){bv(n)}el{bv(0)}};
a copy, with !|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=bad(n);let z=r;let k=wreck();<z!$rec};
a record|sum|err a 8|ok 1|f=aa(n:i64):$rec!$sm{<br2(n)};f=a(n:i64):i64!$sm{let r=aa(n)!$sm;<r.x};
an if, with !|rec|err 8|ok 1|f=a(n:i64):i64!$rec{let v=(if(n>3){bad(n)}el{bad(0)})!$rec;<v+1};
an if, matched|rec|err 8|ok 0|f=a(n:i64):i64!$rec{<mt (if(n>3){bad(n)}el{bad(0)}){$ok:v v;$err:e e}};
a let of an if, matched|rec|err 8|ok 0|f=a(n:i64):i64!$rec{let r=if(n>3){bad(n)}el{bad(0)};<mt r{$ok:v v;$err:e e}};
the function itself|rec|err 1|ok 0|f=a(n:i64):i64!$rec{if(n==0){<0};if(n==1){<$rec{x:1;y:1}};<a(n-1)};
EOF
cat > run.py <<'EOF'
import os, re, subprocess, sys
SHOW = {"rec": r'"err \(e.x)"', "voidrec": r'"err \(e.x)"', "val": r'"err \(e)"', "any": '"err"',
        "sum": r'mt e{$a:q "err a \(q)";$b:q "err b \(q)"}'}
bad = good = 0
for opt in ("-O0", "-O2"):
    for t in ("one", "two"):
        rows = [l.rstrip("\n").split("|", 4) for l in open(t + ".txt")]
        src = "m=" + t + ";\n" + open("head.tk").read()
        main = ""
        for i, (name, show, e8, e0, body) in enumerate(rows):
            src += re.sub(r"\ba(a?)\(n", r"fn%dq\1(n" % i, body) + "\n"
            for k in (8, 0):
                main += 'io.println(mt fn%dq(%d){$ok:v "ok%s";$err:e %s});\n' % (
                    i, k, "" if show == "voidrec" else r" \(v)", SHOW[show])
        open(t + ".tk", "w").write(src + "f=main():i64{\n" + main + "<0};\n")
        if os.path.exists(t): os.remove(t)
        p = subprocess.run([os.environ["TKC"], opt, "lib.tk", t + ".tk", "--out", t], capture_output=True, text=True)
        out = []
        if os.path.exists(t):
            out = subprocess.run(["./" + t], capture_output=True, text=True, timeout=300).stdout.split("\n")
        else:
            print("  build of %s %s: %s" % (t, opt, (p.stdout + p.stderr)[:400]))
        for i, (name, show, e8, e0, body) in enumerate(rows):
            got = out[2 * i:2 * i + 2]
            if got == [e8, e0]: good += 1; print("PASS %s %s" % (name, opt))
            else: bad += 1; print("FAIL %s %s: expected %s, got %s" % (name, opt, [e8, e0], got))
print("\nC2730_returned_union_raises: %d passed, %d failed" % (good, bad))
sys.exit(1 if bad else 0)
EOF
python3 run.py
