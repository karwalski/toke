#!/usr/bin/env bash
# C2700_type_identity_across_modules.sh -- a type is its module plus its name
# (story 127.714).
#
# THE DEFECT.  The checker and the emitter knew a record or sum by its bare
# name.  Two modules that each declare `$res`, or a program that declares its
# own `$timeparts` beside std.time's, shared one table entry: the first layout
# registered answered for both.  `time.toparts(0).year` printed 1, not 1970;
# modules pr and qr returned 117 instead of 45; a `p.$res` value passed
# --check where q's `$res` is required and was read by q's layout.  None of it
# drew a diagnostic.
#
# NOW: each of the two is its own type through checker, codegen and .tki.
# `$name` is this module's own declaration, else the one its imports give;
# `alias.$name` is that module's.  A value of one where the other is required
# is E4031, a re-raise of one as the other E4076, and a bare `$name` that two
# imports declare is E3014 (no `fix`: which is meant is the author's to say).
# An interface spells another module's type `alias.name` with the alias under
# "imports", as the std interfaces do, so a type passed on by a third module
# keeps its owner.
#
# Negative control: TKC=<integrate/wave-ii-1224 d33336ae's toke>.
#
# Story: 127.714

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

# build <opt> <files...> -- the program's output and exit status, or the
# errors as "line:code:expected:got".
build() {
    local opt="$1"; shift
    rm -f prog
    "${TKC}" "${opt}" "$@" --out prog > c.out 2>&1
    if [ -x prog ]; then ./prog 2>&1; echo "rc=$?"; else diags; fi
}
diags() {
    python3 - <<'PY'
import json
out = []
for l in open("c.out"):
    try: j = json.loads(l)
    except ValueError: continue
    if j.get("severity") == "error":
        out.append("%s:%s:%s:%s%s" % (j["pos"]["line"], j["error_code"], j.get("expected", ""),
                                      j.get("got", ""), ":fix" if "fix" in j else ""))
print("\n".join(out) if out else "no diagnostic")
PY
}

cat > pr.tk <<'E'
m=pr;
t=$res{code:i64;text:$str};
t=$sh{$circ:i64;$sq:i64};
t=$bad{$no:$str;$io:i64};
f=mk():$res{<$res{code:4;text:"hi"}};
f=list():@($res){<@($res{code:6;text:"a"})};
f=map():@($str:$res){<@("k":$res{code:8;text:"b"})};
f=mks(n:i64):$sh{if(n>0){<$sh{$circ:n}};<$sh{$sq:7}};
f=area(s:$sh):i64{<mt s{$circ:c c*3;$sq:q q*q}};
f=fail(n:i64):i64!$bad{if(n>0){<$bad{$io:n}};<5};
E
cat > qr.tk <<'E'
m=qr;
t=$res{z:i64;code:i64};
t=$sh{$tri:$str;$sq:i64;$circ:i64};
t=$bad{$io:i64;$no:$str};
f=mk():$res{<$res{z:77;code:5}};
f=rd(r:$res):i64{<r.code};
f=mks(n:i64):$sh{if(n>0){<$sh{$circ:n}};<$sh{$sq:7}};
f=area(s:$sh):i64{<mt s{$tri:t 0;$circ:c c*30;$sq:q q*100}};
f=fail(n:i64):i64!$bad{if(n>0){<$bad{$io:n}};<5};
E

# 1. records and sums of two imports: fields, arrays, maps, matches, errors
cat > both.tk <<'E'
m=both;
i=p:pr;
i=q:qr;
i=io:std.io;
f=ga(a:p.$res):i64{<a.code};
f=gb(b:q.$res):i64{<b.code};
f=ma(s:p.$sh):i64{<mt s{$circ:c c;$sq:q q}};
f=mb(s:q.$sh):i64{<mt s{$circ:c c;$sq:q q;$tri:t 0}};
f=ea(n:i64):i64{<mt p.fail(n){$ok:v v;$err:e mt e{$no:s 0-1;$io:i i*2}}};
f=eb(n:i64):i64{<mt q.fail(n){$ok:v v;$no:s 0-1;$io:i i*2}};
f=ra(n:i64):i64!p.$bad{let v=p.fail(n)!p.$bad;<v+1};
f=main():i64{
  let a=p.mk();let b=q.mk();
  io.println("\(a.code*10+b.code) \(a.text) \(b.z) \(ga(a)) \(gb(b)) \(q.rd(b)) \(p.mk().code) \(q.mk().code)");
  let l:@(p.$res)=p.list();
  io.println("\(l.get(0).code) \(p.map().get("k").code)");
  io.println("\(ma(p.mks(4))) \(mb(q.mks(4))) \(p.area(p.mks(4))) \(q.area(q.mks(4)))");
  io.println("\(ea(3)) \(eb(3)) \(ea(0)) \(mt ra(6){$ok:v v;$err:e mt e{$no:s 0;$io:i i}})");
  <0};
E
WANT='45 hi 77 4 5 5 4 5
6 8
4 4 12 120
6 6 5 6
rc=0'
expect "two imports, -O0" "$(build -O0 pr.tk qr.tk both.tk)" "${WANT}"
expect "two imports, -O2" "$(build -O2 pr.tk qr.tk both.tk)" "${WANT}"

# 2. this module's own type beside an import's, and beside std's
cat > own.tk <<'E'
m=own;
i=p:pr;
i=t:std.time;
i=io:std.io;
t=$res{z:i64;y:i64;code:i64};
t=$timeparts{x:i64;hour:i64;year:i64};
f=mine(a:$res):i64{<a.code};
f=theirs(a:p.$res):i64{<a.code};
f=yr(d:t.$timeparts):i64{<d.year as i64};
f=main():i64{
  let r=$res{z:1;y:2;code:3};let d=$timeparts{x:1;hour:2;year:3};
  io.println("\(mine(r)) \(theirs(p.mk())) \(p.mk().text)");
  io.println("\(t.toparts(0 as u64).year as i64) \(yr(t.toparts(0 as u64))) \(d.year)");
  <0};
E
WANT='3 4 hi
1970 1970 3
rc=0'
expect "own and imported, -O0" "$(build -O0 pr.tk own.tk)" "${WANT}"
expect "own and imported, -O2" "$(build -O2 pr.tk own.tk)" "${WANT}"

# 3. one module's value where the other's type is required
cat > mix.tk <<'E'
m=mix;
i=p:pr;
i=q:qr;
f=re(n:i64):i64!p.$bad{let v=q.fail(n)!p.$bad;<v};
f=main():i64{
  let a=q.rd(p.mk());
  let b=q.area(p.mks(1));
  let c:q.$res=p.mk();
  <0};
E
expect "a value of the other type" "$(build -O0 pr.tk qr.tk mix.tk)" '4:E4076:p.$bad:q.$bad
6:E4031:q.res:p.res
7:E4031:q.sh:p.sh
8:E4031:q.res:p.res'

# 4. a bare name two imports declare
cat > amb.tk <<'E'
m=amb;
i=p:pr;
i=q:qr;
f=g(a:$res):i64{<a.code};
f=main():i64{<0};
E
expect "a bare name two imports declare" "$(build -O0 pr.tk qr.tk amb.tk | cut -d: -f1,2)" "4:E3014"
expect "its message names both, no fix" \
    "$(python3 -c 'import json; j=json.loads(open("c.out").readline()); m=j["message"]; print("p.$res" in m, "q.$res" in m, "fix" in j)' 2>/dev/null)" \
    "True True False"
cat > none.tk <<'E'
m=none;
i=p:pr;
t=$own{n:i64};
f=g(a:p.$own):i64{<1};
f=main():i64{<0};
E
expect "a qualified name its module does not declare" "$(build -O0 pr.tk none.tk)" '4:E3011::'

# 5. a third module that passes another's type on
cat > fw.tk <<'E'
m=fw;
i=p:pr;
t=$box{r:p.$res;n:i64};
f=mk():p.$res{<p.mk()};
f=mkbox():$box{<$box{r:p.mk();n:9}};
f=rd(r:p.$res):i64{<r.code};
E
cat > fwd.tk <<'E'
m=fwd;
i=f:fw;
i=p:pr;
i=q:qr;
i=io:std.io;
f=main():i64{let a=f.mk();io.println("\(a.text) \(f.mkbox().r.code) \(f.rd(a)) \(q.mk().code)");<0};
E
expect "a type passed on" "$(build -O0 pr.tk fw.tk qr.tk fwd.tk)" 'hi 4 4 5
rc=0'
cat > fwx.tk <<'E'
m=fwx;
i=f:fw;
i=q:qr;
f=main():i64{<f.rd(q.mk())};
E
expect "the other's value to a type passed on" "$(build -O0 pr.tk fw.tk qr.tk fwx.tk)" \
    '4:E4031:pr.res:res'
"${TKC}" --check --emit-interface pr.tk > /dev/null 2>&1
"${TKC}" --check --emit-interface fw.tk > /dev/null 2>&1
expect "the interface names the owner" "$(python3 - <<'PY'
import json
d = json.load(open("fw.tki"))
e = {x["name"]: x for x in d["exports"]}
print(e["mk"]["return"], e["rd"]["params"], e["mkbox"]["return"], d.get("imports"))
PY
)" "p.res ['p.res'] box [{'alias': 'p', 'module': 'pr'}]"

# 6. controls: one declaration keeps its bare spelling; std.str and
# std.encoding state one encodingerr
cat > one.tk <<'E'
m=one;
i=p:pr;
i=s:std.str;
i=e:std.encoding;
i=io:std.io;
f=g(a:$res):i64{<a.code};
f=h(x:$encodingerr):$str{<x.msg};
f=main():i64{io.println("\(g(p.mk())) \(g($res{code:9;text:"c"}))");<0};
E
expect "one declaration, std pair" "$(build -O0 pr.tk one.tk)" '4 9
rc=0'

# 7. a qualified type inside an interpolation: its alias is the source's, not
# text at the wrapper's offsets
cat > ip.tk <<'E'
m=ip;
i=p:pr;
i=q:qr;
i=io:std.io;
f=main():i64{
  io.println("\(fn(l:@(p.$res)):i64{<l.get(0).code}(p.list())) \(fn(r:p.$res):i64{<r.code}(p.mk())) \(fn(r:q.$res):i64{<r.code}(q.mk()))");
  <0};
E
expect "in an interpolation, two imports, -O0" "$(build -O0 pr.tk qr.tk ip.tk)" '6 4 5
rc=0'
expect "in an interpolation, two imports, -O2" "$(build -O2 pr.tk qr.tk ip.tk)" '6 4 5
rc=0'
cat > ipo.tk <<'E'
m=ipo;
i=p:pr;
i=io:std.io;
t=$res{a:i64;b:i64;code:i64};
f=main():i64{io.println("x \(fn(l:@(p.$res)):i64{<l.get(0).code}(p.list()))");<0};
E
expect "in an interpolation, beside an own type" "$(build -O0 pr.tk ipo.tk)" 'x 6
rc=0'
cat > ipx.tk <<'E'
m=ipx;
i=p:pr;
i=io:std.io;
t=$res{a:i64;b:i64;code:i64};
f=mk():$res{<$res{a:1;b:2;code:3}};
f=main():i64{io.println("\(fn(r:p.$res):i64{<r.code}(mk()))");<0};
E
expect "the own type for the other, in an interpolation" "$(build -O0 pr.tk ipx.tk)" '6:E4031:p.res:res'

# 8. values infer() leaves untyped: of a type whose module is not imported,
# and arrays and maps of records.  $foo is a type of the program's own.
for w in "fa pr" "fb qr"; do
    set -- ${w}
    cat > "$1.tk" <<E
m=$1;
i=x:$2;
t=\$bo{r:x.\$res;n:i64};
f=mk():x.\$res{<x.mk()};
f=bx():\$bo{<\$bo{r:x.mk();n:1}};
f=arr():@(x.\$res){<@(x.mk())};
f=mp():@(\$str:x.\$res){<@("k":x.mk())};
f=may(n:i64):x.\$res!\$str{if(n<0){<\$err("no")};<x.mk()};
f=fail(n:i64):i64!x.\$bad{let v=x.fail(n)!x.\$bad;<v};
f=rd(r:x.\$res):i64{<r.code};
f=rda(r:@(x.\$res)):i64{<r.get(0).code};
f=rdm(r:@(\$str:x.\$res)):i64{<mt r.get("k"){\$ok:v v.code;\$err:e 0}};
E
done
un() {   # <expected> <statements of main>
    printf 'm=un;\ni=a:fa;\ni=b:fb;\ni=io:std.io;\nt=$foo{q:$str;w:i64};\nf=lr(r:$foo):i64{<r.w};\nf=main():i64{%s;<0};\n' "$2" > un.tk
    expect "untyped: $2" "$(build -O0 pr.tk qr.tk fa.tk fb.tk un.tk)" "$1"
}
un '7:E4031:pr.res:qr.res' 'let v=a.rd(b.mk())'
un '7:E4031:qr.res:pr.res' 'let v=b.rd(a.bx().r)'
un '7:E4031:@(pr.res):@(qr.res)' 'let v=a.rda(b.arr())'
un '7:E4031:@(str:pr.res):@(str:qr.res)' 'let v=a.rdm(b.mp())'
un '7:E4031:pr.res:qr.res' 'let r=b.mk();let v=a.rd(r)'
un '7:E4031:pr.res:qr.res' 'let v=a.rd(b.arr().get(0))'
un '7:E4031:pr.res:qr.res' 'let v=mt b.may(1){$ok:z a.rd(z);$err:e 0}'
un '7:E4031:@(pr.res):@(qr.res)' 'let v=a.rda(@(b.mk()))'
un '7:E4031:@(pr.res):@(qr.res)' 'let l=mut.a.arr();l=b.arr()'
un '7:E4031:pr.res:qr.res' 'let l=a.arr();let k=l.push(b.mk())'
un '7:E4031:pr.res:qr.res' 'let l=@(a.mk();b.mk())'
un '7:E4011:pr.res:qr.res' 'let v=if(true){a.mk()}el{b.mk()}'
un '7:E4011:pr.res:qr.res' 'let v=mt a.may(1){$ok:z z;$err:e b.mk()}'
un '7:E4031:foo:pr.res' 'let v=lr(a.mk())'
un '7:E4031:foo:pr.res' 'let v:$foo=a.mk()'
un '7:E4031:pr.res:i64' 'let v=a.rd(4)'
un '16 20
rc=0' 'io.println("\(a.rd(a.mk())+a.rda(a.arr())+a.rdm(a.mp())+a.rd(a.bx().r)) \(b.rd(b.mk())+b.rda(b.arr())+b.rdm(b.mp())+b.rd(b.bx().r))")'
un '4 5 4
rc=0' 'let l=mut.a.arr();l=l.push(a.mk());let r=mt b.may(1){$ok:z z;$err:e b.mk()};let s=if(l.len>1){a.mk()}el{l.get(0)};io.println("\(a.rda(l)) \(b.rd(r)) \(a.rd(s))")'
di() {   # the same with both owners imported
    printf 'm=di;\ni=p:pr;\ni=q:qr;\ni=b:fb;\nf=main():i64{%s;<0};\n' "$2" > di.tk
    expect "imported: $2" "$(build -O0 pr.tk qr.tk fb.tk di.tk)" "$1"
}
di '5:E4031:@(q.res):@(p.res)' 'let v=b.rda(p.list())'
di '5:E4031:q.res:p.res' 'let v=q.rd(p.list().get(0))'
di '5:E4031:@(q.res):@(p.res)' 'let v:@(q.$res)=p.list()'
cat > ure.tk <<'E'
m=ure;
i=a:fa;
i=q:qr;
f=r(n:i64):i64!q.$bad{let v=a.fail(n)!q.$bad;<v};
f=main():i64{<0};
E
expect "a re-raise of an unimported type" "$(build -O0 pr.tk qr.tk fa.tk ure.tk)" '4:E4076:$bad:pr.$bad'

echo
echo "C2700_type_identity_across_modules: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
