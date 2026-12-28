#!/usr/bin/env bash
# compress_schema.sh -- the compressed form of JSON records and its size (story
# 13.1.5; the form and the refusals are 131.168's).
#
#   1. the form: TK:JSON:<records>, the keys once, a line of values per record;
#   2. its length against compact JSON is the one src/compress.h states:
#      (m-1)K + mn + 2m - n - 8 - d bytes shorter, so a single record grows;
#   3. what is not JSON records is refused, with nothing on standard output.
set -uo pipefail
TKC="$(cd "$(dirname "$0")/../.." && pwd)/tkc"
PASS=0; FAIL=0
ok()  { echo "PASS [$1]"; PASS=$((PASS+1)); }
bad() { echo "FAIL [$1] $2"; FAIL=$((FAIL+1)); }

RECORDS='[{"id":"1","name":"Alice, A.","n":1},{"id":"2","name":"Bob","n":2.50},{"id":"3","name":"","n":null}]'
want='TK:JSON:3
"id","name","n"
"1","Alice, A.",1
"2","Bob",2.50
"3","",null'
got=$(printf '%s' "$RECORDS" | "$TKC" --compress)
if [ "$got" = "$want" ]; then ok "the documented form"; else bad "the documented form" "$got"; fi

# saves DESC JSON BYTES: the form is BYTES shorter (negative: longer).
saves() {
    local in out
    in=$(printf '%s' "$2" | wc -c); out=$(printf '%s' "$2" | "$TKC" --compress | wc -c)
    if [ $((in - out)) -eq "$3" ]; then ok "$1: $((in)) -> $((out)) bytes"
    else bad "$1" "$((in)) -> $((out)) bytes, wanted $3 fewer"; fi
}
saves "three records of three keys" "$RECORDS" $(( 2*13 + 9 + 6 - 3 - 8 - 1 ))
saves "one record is 7 bytes longer" '[{"product_name":"Widget A","price":"29.99"}]' -7
saves "two records of a one-letter key are 1 byte longer" '[{"a":1},{"a":2}]' -1
saves "two records of an empty key are 2 bytes longer" '[{"":1},{"":2}]' -2
saves "two records of a one-character key of two bytes are not longer" '[{"é":1},{"é":2}]' 0
saves "two records of a one-character key of three bytes are shorter" '[{"日":1},{"日":2}]' 1

refused() {
    local out rc=0
    out=$(printf '%s' "$2" | "$TKC" --compress 2>/dev/null) || rc=$?
    if [ "$rc" -eq 1 ] && [ -z "$out" ]; then ok "refused: $1"; else bad "refused: $1" "exit $rc: $out"; fi
}
refused "a lone object" '{"name":"Alice"}'
refused "a nested value" '[{"a":[1]}]'
refused "records with other keys" '[{"a":1},{"b":2}]'
refused "CSV" $'name,qty\nwidget,3\n'
refused "prose" 'The request should be processed.'

echo "---"
echo "$PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
