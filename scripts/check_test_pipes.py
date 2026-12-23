#!/usr/bin/env python3
"""127.673 — no `| grep -q` in a test script that sets pipefail.

`grep -q` exits at its first match without reading the rest of its input.
Whatever is writing into the pipe then gets SIGPIPE, exits 141, and under
`set -o pipefail` that 141 is the pipeline's status: the assertion fails on
output that DID match.  It only happens when the producer still has bytes to
write after grep has matched, so it is invisible on small output and on an
idle machine, and it fails some of the time under load.  C037 is where it was
seen.  Measured on this host (macOS, bash 3.2): `printf '%s' "$x" | grep -q`
on a 70 KB value whose first line matches fails 98 times in 100; the same
grep reading a here-string fails 0 times.

The two shapes that do not race:

    grep -q PATTERN <<<"${out}"           # a value: no pipe at all
    producer | grep PATTERN >/dev/null    # a command: grep reads to EOF

This check fails on any other `| grep` carrying a q flag (`-q`, `-qF`, `-Eq`,
...) on a non-comment line of a tracked test/**/*.sh that sets pipefail,
except the files in EXEMPT.  A logical `||` is not a pipe.  Exit 1 on any
finding; `--root DIR` points the check at another tree (negative controls).
"""
import argparse
import pathlib
import re
import subprocess
import sys

DQ = r'"(?:[^"\\]|\\.)*"'
SQ = r"'[^']*'"
TOK = rf'(?:{DQ}|{SQ}|[^\s;&|()<>"\']+)+'
PIPE_GREP = re.compile(rf'(?<!\|)\|(?!\|)\s*grep(?P<args>(?:[ \t]+{TOK})+)')
STOP = {'then', 'do', 'else', 'fi', 'done', '\\'}

# Files that carry the shape on purpose, each with its reason.
EXEMPT = {
    'test/conform/C2598_grep_q_under_pipefail.sh':
        '127.673: this check\'s own test, which writes the racy shape as data',
}


def has_q(args):
    """True when grep's option words (before the pattern or `--`) include q."""
    for tok in re.findall(rf'[ \t]+({TOK})', args):
        if tok in STOP or tok == '--' or not tok.startswith('-'):
            return False
        if re.fullmatch(r'-[a-zA-Z]+', tok) and 'q' in tok:
            return True
    return False


def findings(root):
    files = subprocess.run(
        ['git', '-C', str(root), 'ls-files', 'test'],
        check=True, capture_output=True, text=True).stdout.split()
    out = []
    for rel in files:
        if not rel.endswith('.sh') or rel in EXEMPT:
            continue
        path = root / rel
        try:
            text = path.read_text(errors='replace')
        except OSError:
            continue
        if 'pipefail' not in text:
            continue
        for n, line in enumerate(text.splitlines(), 1):
            if line.lstrip().startswith('#'):
                continue
            for m in PIPE_GREP.finditer(line):
                if has_q(m.group('args')):
                    out.append(f'{rel}:{n}: {line.strip()}')
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--root', default=pathlib.Path(__file__).resolve().parent.parent,
                    type=pathlib.Path)
    args = ap.parse_args()
    bad = findings(args.root)
    for b in bad:
        print(f'FAIL {b}')
    if bad:
        print(f'check-test-pipes: {len(bad)} `| grep -q` under pipefail; '
              'use `grep -q PAT <<<"$x"` or `cmd | grep PAT >/dev/null` (127.673)')
        return 1
    print('check-test-pipes: no `| grep -q` under pipefail in tracked test scripts')
    return 0


if __name__ == '__main__':
    sys.exit(main())
