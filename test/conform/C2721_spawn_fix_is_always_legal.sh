#!/usr/bin/env bash
# C2721_spawn_fix_is_always_legal.sh — E2038 offers `sc X()` for `spawn X` only
# where that program checks (story 127.572; AGENTS.md section 6).
#
# The fix used to be decided by the operand alone, a function taking no
# parameters.  A task expression is also judged by where it stands and by what
# it returns, so applying the fix could give a program the compiler refuses.
#
# WHAT THIS CHECKS, one small program per form:
#   1. NO: the form carries E2038 and no fix, and putting `sc X()` there really
#      is an error of the code named (so the refusal is not over-cautious
#      without reason, and this test notices when a rule changes);
#   2. YES: the form carries the exact fix, and the program with it applied
#      builds and prints what is expected.
#
# A call or an element, `spawn mk(4)` or `spawn fs.get(0)`, has had the fix
# since its result can be called where it stands (127.713): the forms marked
# (127.713) carry no fix on 67040b26.
#
# Negative control: 81165d52 offers the fix in all 16 NO cases whose operand is
# a name or a closure.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2721_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2721: the fix of E2038 is offered only where it is legal (127.572)"
echo "-------------------------------------------------------------------"
python3 - "${TKC}" <<'PY'
import json, subprocess, sys
tkc = sys.argv[1]
HEAD = '''m=fx;
i=io:std.io;
t=$e{c:i64};
f=w():i64{<3};
f=s():str{<"abc"};
f=bad():i64!$e{<$e{c:1}};
f=one(x:i64):i64{<x+1};
f=mk(k:i64):():i64{<fn():i64{<k*3}};
f=m1(k:i64):(i64):i64{<fn(x:i64):i64{<x+k}};
f=mf(k:i64):():i64!$e{if(k>5){<$e{c:k}};<fn():i64{<k}};
f=ap(g:():i64):():i64{<fn():i64{<g()+1}};
f=main():i64{
'''
TAIL = "\n<0\n};\n"
def diags(src):
    open("p.tk", "w").write(src)
    r = subprocess.run([tkc, "--check", "--diag-json", "p.tk"], capture_output=True, text=True)
    out = []
    for l in (r.stdout + r.stderr).splitlines():
        try: d = json.loads(l)
        except ValueError: continue
        if d.get("severity") == "error": out.append(d)
    return out
# (name, body, operand as spelled, rewrite, code the rewrite gets)
NO = [
 ("fallible, a statement",      "sc{spawn &bad};", "sc bad()", "E4084"),
 ("fallible, bound",            "sc{let h=spawn &bad};", "sc bad()", "E4084"),
 ("fallible, through a name",   "let g=&bad;sc{let h=spawn g};", "sc g()", "E4084"),
 ("fallible closure",           "sc{let h=spawn fn():i64!$e{<bad()!$e}};", "sc fn():i64!$e{<bad()!$e}()", "E4084"),
 ("in a closure body",          "sc{let g=fn():i64{spawn &w;<1};let q=g()};", "sc w()", "E4082"),
 ("in a closure body, bound",   "sc{let g=fn():i64{let h=spawn &w;<1};let q=g()};", "sc w()", "E4082"),
 ("in an arena",                "sc{{arena spawn &w}};", "sc w()", "E5003"),
 ("in an arena, bound",         "sc{{arena let h=spawn &w;}};", "sc w()", "E5003"),
 ("annotated let",              "sc{let h:i64=spawn &w};", "sc w()", "E4031"),
 ("handle used as a number",    "sc{let h=spawn &w;let k=h+1};", "sc w()", "E4031"),
 ("handle interpolated",        'sc{let h=spawn &w;io.println("\\(h)")};', "sc w()", "E4031"),
 ("handle passed on",           "sc{let h=spawn &w;let k=one(h)};", "sc w()", "E4083"),
 ("handle captured",            "sc{let h=spawn &w;let g=fn():i64{<h()}};", "sc w()", "E4083"),
 ("handle read by a task",      "sc{let h=spawn &w;let k=sc h()};", "sc w()", "E4083"),
 ("assigned outside the block", "let o=mut.0;sc{o=spawn &w};", "sc w()", None),
 ("a local hides the name",     "let w=5;sc{spawn &w};", "sc w()", None),
 ("a call yielding a function that takes a value", "sc{let h=spawn m1(4)};", "sc m1(4)()", "E4026"),
 ("a fallible call",            "sc{let h=spawn mf(2)};", "sc mf(2)()", None),
 ("an element that can fail",   "let fs=@(&bad);sc{let h=spawn fs.get(0)};", "sc fs.get(0)()", "E4084"),
 ("a map lookup",               'let fs=@("a":&w);sc{let h=spawn fs.get("a")};', 'sc fs.get("a")()', None),
 ("a call in a closure body",   "sc{let g=fn():i64{spawn mk(4);<1};let q=g()};", "sc mk(4)()", "E4082"),
 ("a call in an arena",         "sc{{arena spawn mk(4)}};", "sc mk(4)()", "E5003"),
]
YES = [
 ("a statement",                "sc{spawn &w};io.println(\"done\");", ["sc w()"], "done"),
 ("bound and read",             'sc{let h=spawn &w;io.println("\\(h())")};', ["sc w()"], "3"),
 ("a str result",               'sc{let h=spawn &s;io.println(h())};', ["sc s()"], "abc"),
 ("a name",                     'let g=&w;sc{let h=spawn g;io.println("\\(h())")};', ["sc g()"], "3"),
 ("a capturing closure",        'let c=5;sc{let h=spawn fn():i64{<c*2};io.println("\\(h())")};', ["sc fn():i64{<c*2}()"], "10"),
 ("in a loop and an if",        'sc{lp(let i=0;i<3;i=i+1){if(i>0){spawn &w}}};io.println("done");', ["sc w()"], "done"),
 ("an sc block in an arena",    '{arena sc{let h=spawn &w;io.println("\\(h())")}};', ["sc w()"], "3"),
 ("an sc block in a closure",   'let g=fn():i64{let r=mut.0;sc{let h=spawn &w;r=h()};<r};io.println("\\(g())");', ["sc w()"], "3"),
 ("a call (127.713)",           'sc{let h=spawn mk(4);io.println("\\(h())")};', ["sc mk(4)()"], "12"),
 ("a call, a statement (127.713)", 'sc{spawn mk(4)};io.println("done");', ["sc mk(4)()"], "done"),
 ("an array element (127.713)", 'let fs=@(&w;mk(5));sc{let h=spawn fs.get(1);io.println("\\(h())")};', ["sc fs.get(1)()"], "15"),
 ("a map's getor (127.713)",    'let fs=@("a":&w);sc{let h=spawn fs.getor("a";mk(1));io.println("\\(h())")};', ['sc fs.getor("a";mk(1))()'], "3"),
 ("a call given a closure (127.713)", 'sc{let h=spawn ap(fn():i64{<8});io.println("\\(h())")};', ["sc ap(fn():i64{<8})()"], "9"),
 ("a task's result (127.713)",  'sc{let k=sc mk(3);let h=spawn k();io.println("\\(h())")};', ["sc k()()"], "9"),
 ("a call given a task's result (127.713)", 'sc{let k=sc w();let h=spawn mk(k());io.println("\\(h())")};', ["sc mk(k())()"], "9"),
 ("two tasks",                  'sc{let a=spawn &w;let b=spawn &w;io.println("\\(a()+b())")};', ["sc w()", "sc w()"], "6"),
]
bad = 0
def say(ok, m):
    global bad
    print("  %s: %s" % ("PASS" if ok else "FAIL", m)); bad += not ok
def spawn_at(src, d):
    """[start, end) of the spawn expression, from the position reported."""
    a = d["pos"]["offset"]; depth = 0; i = a
    while True:
        c = src[i]
        if c in "({": depth += 1
        elif c in ")}":
            if depth == 0: break
            depth -= 1
        elif c == ";" and depth == 0: break
        i += 1
    return a, i
for name, body, rw, code in NO:
    src = HEAD + body + TAIL
    ds = [d for d in diags(src) if d["error_code"] == "E2038"]
    if len(ds) != 1: say(False, "%s: %d E2038" % (name, len(ds))); continue
    a, b = spawn_at(src, ds[0])
    after = [d["error_code"] for d in diags(src[:a] + rw + src[b:])]
    ok = "fix" not in ds[0] and after and (code is None or code in after)
    say(ok, "no fix, %s (%s would be %s)" % (name, rw, ",".join(sorted(set(after))) or "accepted")
        + ("" if "fix" not in ds[0] else ": offers %r" % ds[0]["fix"]))
for name, body, fixes, want in YES:
    src = HEAD + body + TAIL
    ds = sorted((d for d in diags(src)), key=lambda d: d["pos"]["offset"])
    got = [d.get("fix") for d in ds]
    if got != fixes: say(False, "%s: fixes %r, want %r" % (name, got, fixes)); continue
    for d in reversed(ds):
        a, b = spawn_at(src, d); src = src[:a] + d["fix"] + src[b:]
    open("q.tk", "w").write(src)
    r = subprocess.run([tkc, "--allow-all", "--out", "q", "q.tk"], capture_output=True, text=True)
    out = subprocess.run(["./q"], capture_output=True, text=True).stdout.strip() if r.returncode == 0 else r.stderr[:200] + r.stdout[:200]
    say(out == want, "fix %s, %s: prints %s" % (fixes[0], name, out))
print("\nC2721: %d passed, %d failed" % (len(NO) + len(YES) - bad, bad))
sys.exit(bad != 0)
PY
