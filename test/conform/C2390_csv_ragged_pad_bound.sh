#!/usr/bin/env bash
# C2390_csv_ragged_pad_bound.sh — opts.ragged "pad" refuses an amplified input
# with kind "toolarge" and still pads real ones exactly as before (127.578).
#
# THE DEFECT: "pad" lengthens every short row to the first row's width, so the
# fields it makes grow with width x rows while the input grows with
# width + rows.  A 65,536-byte input (a 10,000-column header, then 22,768 rows
# "x") made 227,690,000 fields: 5.0 s of CPU and 950 MB max RSS; 1,000 columns
# x 31,769 rows made 31,769,000 fields and 779 MB.  A program reading untrusted
# CSV with "pad" could be made to allocate gigabytes by one upload.
#
# THE FIX (the 127.546 policy, owner decision 2026-11-28): over a reader's
# life "pad" may add at most 1 Mi + 8 empty fields per input byte, and never
# more than 32 Mi.  The row that would pass the bound is refused with
# $csverr kind "toolarge" (its line, the documented message) and the reader
# ends, as after every other refusal: a row is never handed out half-padded
# and the rows never silently stop.  Each empty field is now one shared sealed
# "" instead of a copy each (a memory fix that changes no result).
#
# WHAT THIS DRIVES (a toke program; each run under tk_run's hang guard):
#   1. the two amplification inputs: "toolarge" on the documented line with
#      the documented message, max RSS (where /usr/bin/time reports it) under
#      64 MB;
#   2. real inputs read exactly as before: C008's ragged fixture (a short row
#      padded, a long row refused "ragged"), and a 6,000-row ledger whose last
#      two columns are missing on every fifth row, checked field for field
#      against python's csv module plus the documented padding;
#   3. a reader that pads 999,000 fields (under the 1 Mi floor) reads whole;
#   4. "report" and "error" are not bounded by this: the 10,000-column input
#      reads to eof under "report", and "error" refuses its row 2 "ragged".
# The exact boundary, the 32 Mi ceiling and the C error state are C2391.
#
# Negative control: TKC=<main 09fa1acf's tkc> (pre-127.578): 5 passed, 4 failed
# -- case 1 reads every row to eof (1.5 GB / 760 MB max RSS under conform
# load); cases 2-4 pass there too (their results are unchanged).
#
# Story: 127.578
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2390_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2390: csv opts.ragged \"pad\" bound (127.578)"
echo "----------------------------------------------"

MSG='opts.ragged "pad" would add more empty fields than its bound (1 Mi + 8 per input byte, at most 32 Mi)'

# Prints every row as fields joined by '|' (C2390_ROWS=1), then
# "rows=N end=KIND|LINE|MSG".
cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
i=s:std.str;
i=os:std.os;
i=file:std.file;
i=csv:std.csv;
f=main():i64{
  let b=mt file.readbytes(os.getenv("C2390_IN")){$ok:x x;$err:e s.bytes("")};
  let r=csv.readeropts(b;csv.opts(",";"\"";"utf-8";"strip";os.getenv("C2390_POLICY");true));
  <mt r {
    $ok:rd drain(rd;os.getenv("C2390_ROWS")=="1");
    $err:e 9
  }
};
f=join(f:@(str)):str{
  let out=mut."";
  lp(let j=0;j<f.len;j=j+1){
    if(j>0){ out=s.concat(out;"|") };
    out=s.concat(out;f.get(j))
  };
  <out
};
f=drain(rd:$csvreader;show:bool):i64{
  let rows=mut.0;
  let kind=mut."";
  lp(let i=0;i<100000000;i=i+1){
    let row=csv.next(rd);
    let st=mt row {$ok:rr 0;$err:e 1};
    if(st==1){
      kind=mt row {$ok:rr "";$err:e s.concat(s.concat(s.concat(e.kind;"|");s.fromint(e.line));s.concat("|";e.msg))};
      br
    };
    if(show){ io.println(mt row {$ok:rr join(rr.fields);$err:e ""}) };
    rows=rows+1
  };
  io.println(s.concat(s.concat("rows=";s.fromint(rows));s.concat(" end=";kind)));
  <0
};
TOKE
if ! tk_build "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "toke: compile"; head -8 p.log | sed 's/^/        /'
    echo "C2390: ${PASS} passed, ${FAIL} failed"; exit 1
fi

# $1 input, $2 policy, $3 show rows (0/1), $4 label, $5 expected-stdout file
run() {
    C2390_IN="$1" C2390_POLICY="$2" C2390_ROWS="$3" tk_run ./p > got.out 2> got.err; rc=$?
    if [ "${rc}" -ne 0 ]; then
        fail "$4: exit $(tk_rc "${rc}")"; head -c 300 got.err | sed 's/^/        /'
    elif ! cmp -s got.out "$5"; then
        fail "$4: output differs ($(wc -c < got.out | tr -d ' ') bytes, want $(wc -c < "$5" | tr -d ' '))"
        diff got.out "$5" | head -6 | sed 's/^/        /'
    else
        pass "$4"
    fi
}
# max RSS in KiB of `./p` on $1 under policy $2, or "" (BSD -l: bytes; GNU -v: KiB)
rss_of() {
    if /usr/bin/time -l true > /dev/null 2>&1; then
        C2390_IN="$1" C2390_POLICY="$2" /usr/bin/time -l ./p > /dev/null 2> rss.txt
        awk '/maximum resident set size/ {print int($1/1024)}' rss.txt
    elif /usr/bin/time -v true > /dev/null 2>&1; then
        C2390_IN="$1" C2390_POLICY="$2" /usr/bin/time -v ./p > /dev/null 2> rss.txt
        awk -F: '/Maximum resident set size/ {gsub(/ /,"",$2); print $2}' rss.txt
    fi
}

python3 - <<'PY'
import csv, io
def amp(cols, path):
    h = ",".join(["a"] * cols) + "\n"
    open(path, "w").write(h + "x\n" * ((65536 - len(h)) // 2))
amp(10000, "amp10k.csv")   # 65,536 bytes: bound 1,572,864 -> row 159 refused
amp(1000, "amp1k.csv")     # 65,536 bytes: bound 1,572,864 -> row 1,576 refused
# C008's ragged fixture
open("ragged.csv", "w").write("id,name,amount\n1,alice,10\n2,bob\n3,carol,30,extra\n4,dan,40\n")
# a ledger: every fifth row lacks its last two columns
hdr = ["date", "account", "payee", "memo", "amount", "balance"]
rows = [hdr]
for i in range(6000):
    r = ["2026-%02d-%02d" % (i % 12 + 1, i % 28 + 1), "ACC%04d" % (i % 97),
         "Payee \"%d\", Pty" % i, "memo %d" % i, "%d.%02d" % (i, i % 100),
         "%d.00" % (i * 3)]
    rows.append(r[:4] if i % 5 == 4 else r)
buf = io.StringIO()
csv.writer(buf, lineterminator="\n").writerows(rows)
open("ledger.csv", "w").write(buf.getvalue())
back = list(csv.reader(io.StringIO(buf.getvalue(), newline="")))
w = len(back[0])
with open("want_ledger", "w") as f:
    for r in back:
        f.write("|".join(r + [""] * (w - len(r))) + "\n")
    f.write("rows=%d end=eof|0|csv.next: no more rows (end of input, or a row could not be read)\n" % len(back))
# 1,000 columns x 1,000 short rows: pads 999,000 (< 1 Mi floor)
open("under.csv", "w").write(",".join(["a"] * 1000) + "\n" + "x\n" * 1000)
PY

# ── 1. the amplification inputs ───────────────────────────────────────────
printf 'rows=158 end=toolarge|159|csv: line 159: %s\n' "${MSG}" > want_amp10k
run amp10k.csv pad 0 "65,536 bytes, 10,000 columns x 22,768 rows: toolarge at line 159" want_amp10k
printf 'rows=1575 end=toolarge|1576|csv: line 1576: %s\n' "${MSG}" > want_amp1k
run amp1k.csv pad 0 "65,536 bytes, 1,000 columns x 31,768 rows: toolarge at line 1,576" want_amp1k
for f in amp10k amp1k; do
    rss="$(rss_of "${f}.csv" pad)"
    if [ -z "${rss}" ]; then
        echo "  NOTE: /usr/bin/time cannot report max RSS here; RSS not checked"
    elif [ "${rss}" -lt 65536 ]; then
        pass "${f}.csv: max RSS ${rss} KiB (< 64 MiB; 950 MB / 779 MB before 127.578)"
    else
        fail "${f}.csv: max RSS ${rss} KiB (>= 64 MiB)"
    fi
done

# ── 2. real inputs read exactly as before ─────────────────────────────────
cat > want_ragged <<EOF
id|name|amount
1|alice|10
2|bob|
rows=3 end=ragged|4|csv: line 4: 4 fields, expected 3; opts.ragged "pad" can lengthen a short row but will not discard fields from a long one
EOF
run ragged.csv pad 1 "C008 ragged fixture: short row padded, long row refused 'ragged'" want_ragged
run ledger.csv pad 1 "6,001-row ledger, 1,200 short rows: identical to python csv + padding" want_ledger

# ── 3. under the floor ────────────────────────────────────────────────────
printf 'rows=1001 end=eof|0|csv.next: no more rows (end of input, or a row could not be read)\n' > want_under
run under.csv pad 0 "1,000 columns x 1,000 short rows (999,000 padded fields): reads whole" want_under

# ── 4. the other policies are not this bound's business ──────────────────
printf 'rows=22769 end=eof|0|csv.next: no more rows (end of input, or a row could not be read)\n' > want_report
run amp10k.csv report 0 "amp10k.csv under \"report\": every row, as it stands, to eof" want_report
printf 'rows=1 end=ragged|2|csv: line 2: 1 fields, expected 10000\n' > want_error
run amp10k.csv error 0 "amp10k.csv under \"error\": row 2 refused 'ragged'" want_error

echo "----------------------------------------------"
echo "C2390: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
