#!/usr/bin/env bash
# C2785_hooks_config_reads_std_toml.sh — config_load_toml (src/stdlib/hooks.c)
# reads its file through std.toml's C interface (story 127.743).
#
# It called the vendored parser directly, through seven declarations typed by
# hand.  Nothing in the tree calls it, so only this test would see it break.
#
#   1  every key is read into its field
#   2  an absent section, an absent key and a value of another type keep the
#      default
#   3  a file that is not TOML gives NULL and the parser's message with the
#      line
#   4  a file that is not there gives NULL
#   5  a path whose final component is a symlink gives NULL and says so, as
#      every std.file read does (AMB-07); a directory gives NULL
#
# Negative control: C2785_STDLIB=<src/stdlib of 613fa47e> with that tree's tkc:
# case 3 fails (the old parser accepted the bad value) and so does case 5 (it
# followed the link).
#
# Story: 127.743
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_toml_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
S="${C2785_STDLIB:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
cat > "${WORK}/t.c" <<'EOT'
#include "hooks.c"
int main(int argc, char **argv)
{
    ServerConfig *c = argc > 1 ? config_load_toml(argv[1]) : NULL;
    if (!c) { puts("NULL"); return 0; }
#define T(s) ((s) ? (s) : "-")
    printf("%s %d %d %d %d %d %s %s %s %s %d %d %d %d\n", T(c->host), (int)c->port, (int)c->workers,
           (int)c->timeout_secs, (int)c->max_header_size, (int)c->max_body_size, T(c->cert_path), T(c->key_path),
           T(c->access_log), T(c->error_log), c->rate_limit_rps, c->compression, c->caching, c->waf);
    return 0;
}
EOT
CF=(-std=c99 -D_GNU_SOURCE -g -w -iquote "${S}")
LINKSET="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --tkc "${TKC}" --stdlib "${S}" --cc "${CC}" \
    --objects toml -- "${CF[@]}" 2>"${WORK}/ls.err")" \
    || { echo "FAIL: stdlib link set"; cat "${WORK}/ls.err"; exit 1; }
LINK=(); while IFS= read -r l; do LINK+=("$l"); done <<< "${LINKSET}"
if ! "${CC}" "${CF[@]}" "${WORK}/t.c" "${LINK[@]}" -o "${WORK}/t" -lpthread -lm > "${WORK}/log" 2>&1; then
    echo "FAIL build"; head -c 800 "${WORK}/log"; echo "C2785: 0 passed, 1 failed"; exit 1
fi
cd "${WORK}" || exit 1
cat > a.toml <<'EOT'
[server]
host = "h"
port = 1
workers = 2
timeout = 3
max_header_size = 4
max_body_size = 5
[tls]
cert = "c"
key = "k"
[logging]
access_log = "al"
error_log = "el"
[features]
rate_limit_rps = 6
compression = false
caching = true
waf = true
EOT
printf '[server]\nport = "80"\nworkers = 9\n' > b.toml
printf '[server]\nport = 80a\n' > c.toml
expect "1 every key" "$(./t a.toml 2>&1)" "h 1 2 3 4 5 c k al el 6 0 1 1"
DEF="$(printf '' > e.toml; ./t e.toml 2>&1)"
expect "2 defaults" "$(./t b.toml 2>&1)" "$(echo "${DEF}" | awk '{$3=9; print}')"
expect "3 not TOML" "$(./t c.toml 2>&1 | tr '\n' '|')" "config: c.toml: line 2: extra characters after the value or table header|NULL|"
expect "4 no such file" "$(./t none.toml 2>/dev/null)" "NULL"
ln -s a.toml link.toml; mkdir dir
expect "5 a symlink" "$(./t link.toml 2>&1 | tr '\n' '|')" \
    "config: link.toml: final path component is a symlink and std.file does not follow it (AMB-07)|NULL|"
expect "5 a directory" "$(./t dir 2>/dev/null)" "NULL"

echo "C2785: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
