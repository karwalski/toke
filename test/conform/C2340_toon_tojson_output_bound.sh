#!/usr/bin/env bash
# C2340_toon_tojson_output_bound.sh — toon.tojson refuses an amplified
# document with $toonerr.$toolarge and still converts real ones (story 127.546).
#
# THE DEFECT: toon_to_json writes every schema field for every non-blank row,
# so its JSON is O(fields x rows) while the TOON is O(fields + rows).  A
# 65,517-byte document (10,000 one-letter fields, 22,757 one-byte rows) made
# 1.59 GB of JSON and reached 2.1 GB max RSS (14 s); a program converting
# untrusted TOON could be made to allocate gigabytes by one request.
#
# THE FIX (owner decision 2026-11-28): toon.tojson is now $str!$toonerr.  When
# the JSON would exceed 1 MiB + 64 bytes per input byte (and never more than
# 256 MiB) it returns $toonerr.$toolarge and no document — never a truncated
# one.  Most such inputs are refused before the output is allocated.
#
# WHAT THIS DRIVES (a toke program, each run under tk_run's hang guard):
#   1. the 65,517-byte amplification input (also in
#      test/fuzz/corpus-adversarial/toon_tojson_fields_x_rows_127546.toon):
#      the $toolarge arm binds the documented message, and max RSS (when
#      /usr/bin/time can report it) stays under 64 MB;
#   2. real documents convert exactly as before: the documented example, the
#      i18n bundle test/stdlib/i18n/ui.en.toon and the fuzz seed table.toon
#      (expected text written out here), and a 25,000-row, 0.97 MB table whose
#      expected JSON python's json.dumps computes independently (2.4 MB of
#      JSON: past the 1 MiB floor, so the ratio part of the bound applies);
#   3. a fully sparse table whose field names are 56 bytes (ratio ~62) still
#      converts (24.8 MB of JSON), and the same with 64-byte names (ratio ~70) is
#      refused with $toolarge.
# The exact boundary (output == bound converts, bound + 1 is refused) and the
# 256 MiB ceiling are C2341.
#
# Negative control: TKC=<a v3.2.0 or pre-127.546 tkc> does not compile the
# program (toon.tojson returned $str there: E9005 on the 4-arm $toonerr match); with the
# mt removed, the old tree takes 14 s and 2.1 GB on case 1.
#
# Story: 127.546
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
TKC="${TKC:-${REPO_ROOT}/tkc}"
ART="${REPO_ROOT}/test/fuzz/corpus-adversarial/toon_tojson_fields_x_rows_127546.toon"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
if [ ! -f "${ART}" ]; then echo "FAIL: adversarial input missing: ${ART}"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2340_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2340: toon.tojson output bound (127.546)"
echo "------------------------------------------"

MSG='toon.tojson: the JSON would exceed the output bound (1 MiB + 64 bytes per input byte, at most 256 MiB)'

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
i=os:std.os;
i=file:std.file;
i=toon:std.toon;
f=main():i64{
  let c=mt file.read(os.getenv("C2340_IN")){$ok:s s;$err:e ""};
  let j=mt toon.tojson(c){$ok:s s;$err:e mt e {$parse:m "PARSE:\(m)";$type:m "TYPE:\(m)";$missing:m "MISSING:\(m)";$toolarge:m "TOOLARGE:\(m)"}};
  io.print("\(j)\n");
  <0
};
TOKE
if ! "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "toke: compile"; head -8 p.log | sed 's/^/        /'
    echo "C2340: ${PASS} passed, ${FAIL} failed"; exit 1
fi

# $1 input file, $2 label, $3 file holding the expected stdout
run() {
    C2340_IN="$1" tk_run ./p > got.out 2> got.err; rc=$?
    if [ "${rc}" -ne 0 ]; then
        fail "$2: exit $(tk_rc "${rc}")"; head -c 300 got.err | sed 's/^/        /'
    elif ! cmp -s got.out "$3"; then
        fail "$2: output differs ($(wc -c < got.out) bytes, want $(wc -c < "$3"))"
        head -c 200 got.out | sed 's/^/        /'; echo
    else
        pass "$2"
    fi
}

# ── 1. the amplification input ────────────────────────────────────────────
printf 'TOOLARGE:%s\n' "${MSG}" > want1
run "${ART}" "65,517-byte fields x rows input: \$toolarge with the documented message" want1
# max RSS, where /usr/bin/time reports it (BSD -l: bytes; GNU -v: kbytes)
rss=""
if /usr/bin/time -l true > /dev/null 2>&1; then
    C2340_IN="${ART}" /usr/bin/time -l ./p > /dev/null 2> rss.txt
    rss=$(awk '/maximum resident set size/ {print int($1/1024)}' rss.txt)
elif /usr/bin/time -v true > /dev/null 2>&1; then
    C2340_IN="${ART}" /usr/bin/time -v ./p > /dev/null 2> rss.txt
    rss=$(awk -F: '/Maximum resident set size/ {gsub(/ /,"",$2); print $2}' rss.txt)
fi
if [ -z "${rss}" ]; then
    echo "  NOTE: /usr/bin/time cannot report max RSS here; RSS not checked (C2341 checks it in C)"
elif [ "${rss}" -lt 65536 ]; then
    pass "65,517-byte input: max RSS ${rss} KiB (< 64 MiB; 2.1 GB before 127.546)"
else
    fail "65,517-byte input: max RSS ${rss} KiB (>= 64 MiB)"
fi

# ── 2. real documents convert exactly as before ───────────────────────────
printf 'data[2]{id,name}:\n1|Alice\n2|Bob\n' > doc.toon
printf '[{"id":1,"name":"Alice"},{"id":2,"name":"Bob"}]\n' > want_doc
run doc.toon "documented example" want_doc
printf '%s\n' '[{"key":"greeting","value":"Hello"},{"key":"farewell","value":"Goodbye"},{"key":"welcome","value":"Welcome, {name}!"}]' > want_ui
run "${REPO_ROOT}/test/stdlib/i18n/ui.en.toon" "i18n bundle ui.en.toon" want_ui
printf '%s\n' '[{"id":"  1,alice","name":""},{"id":"  2,bob","name":""}]' > want_seed
run "${REPO_ROOT}/test/fuzz/seeds/toon/table.toon" "fuzz seed table.toon" want_seed

python3 - <<'PY'
import json
# a 25,000-row table: ids, names, flags, prices, nulls, statuses
fields = ["id", "name", "active", "price", "note", "status"]
rows = []
for i in range(25000):
    rows.append([i, "user%05d" % i, i % 3 == 0, round(i * 0.25, 2), None,
                 ["new", "open", "closed"][i % 3]])
def tv(v):
    if v is None: return "null"
    if v is True: return "true"
    if v is False: return "false"
    return str(v)
t = "items[%d]{%s}:\n" % (len(rows), ",".join(fields))
t += "".join("|".join(tv(v) for v in r) + "\n" for r in rows)
open("big.toon", "w").write(t)
want = [dict(zip(fields, r)) for r in rows]
open("want_big", "w").write(json.dumps(want, separators=(",", ":")) + "\n")
# fully sparse tables: 40 fields, 10,000 rows of empty values
def sparse(n, path):
    names = ["f%02d" % k + "x" * (n - 3) for k in range(40)]
    s = "{%s}:\n" % ",".join(names) + ("|" * 39 + "\n") * 10000
    open(path, "w").write(s)
    return [{k: "" for k in names}] * 10000
open("want_s56", "w").write(json.dumps(sparse(56, "s56.toon"), separators=(",", ":")) + "\n")
sparse(64, "s64.toon")
PY
run big.toon "25,000-row table ($(wc -c < big.toon | tr -d ' ') bytes of TOON): identical to json.dumps" want_big
run s56.toon "sparse table, 56-byte field names ($(wc -c < want_s56 | tr -d ' ') bytes of JSON): converts" want_s56
printf 'TOOLARGE:%s\n' "${MSG}" > want_s64
run s64.toon "sparse table, 64-byte field names: \$toolarge" want_s64

echo "------------------------------------------"
echo "C2340: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
