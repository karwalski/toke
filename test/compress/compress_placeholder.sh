#!/usr/bin/env bash
# compress_placeholder.sh -- placeholder atoms ($PERSON_1, $EMAIL_12) inside the
# strings of JSON records appear verbatim in the compressed form, and come back
# byte for byte (story 13.1.1; for JSON records since 131.168).
set -uo pipefail
TKC="$(cd "$(dirname "$0")/../.." && pwd)/tkc"
PASS=0; FAIL=0
ok()  { echo "PASS [$1]"; PASS=$((PASS+1)); }
bad() { echo "FAIL [$1] $2"; FAIL=$((FAIL+1)); }

# check DESC JSON ATOM...: JSON is compact, so it must come back as it is.
check() {
    local desc="$1" input="$2" form back atom; shift 2
    form=$(printf '%s' "$input" | "$TKC" --compress) || { bad "$desc" "compress exited $?"; return; }
    for atom in "$@"; do
        if grep -qF -- "$atom" <<<"$form"; then ok "$desc: $atom in the form"
        else bad "$desc: $atom" "missing from: $form"; fi
    done
    back=$(printf '%s\n' "$form" | "$TKC" --decompress) || { bad "$desc" "decompress exited $?"; return; }
    if [ "$back" = "$input" ]; then ok "$desc: round trip"; else bad "$desc" "came back as: $back"; fi
}

check "one per value" '[{"from":"$PERSON_1","to":"$EMAIL_3"},{"from":"$PERSON_2","to":"$ADDR_12"}]' \
    '"$PERSON_1","$EMAIL_3"' '"$PERSON_2","$ADDR_12"'
check "in prose, repeated, next to punctuation" \
    '[{"t":"Dear $PERSON_1, the $PERSON_1 of $COMPANY_1 ($EMAIL_1)."},{"t":"$ID_10$ID_1,$ID_100"}]' \
    '$PERSON_1, the $PERSON_1 of $COMPANY_1 ($EMAIL_1).' '$ID_10$ID_1,$ID_100'
check "as a key" '[{"$FIELD_1":1}]' '"$FIELD_1"'
check "beside a type name and a price" '[{"t":"$str costs $5, $PERSON_1"}]' '$str costs $5, $PERSON_1'

echo "---"
echo "$PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
