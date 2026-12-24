#ifndef TKC_FMT_H
#define TKC_FMT_H

#include "parser.h"

/*
 * fmt.h — canonical formatter for toke source.
 *
 * tkc_format() walks an AST (produced by parse()) and emits deterministic,
 * canonical toke source text.  The result is a malloc'd string; the caller
 * must free() it.
 *
 * tkc_format_pretty() adds human-readable whitespace (--pretty) and,
 * optionally, identifier-expansion notes (--expand).  131.160: it is the same
 * walker as tkc_format, so --pretty output is the source's tokens in another
 * layout, and 131.164: so is --expand output, whose notes are (* comments *).
 *
 * Stories: 10.8.1, 10.8.2
 */

/* Options for pretty-printing and identifier expansion. */
typedef struct {
    int pretty;    /* add whitespace for readability */
    int expand;    /* expand abbreviated identifiers */
} FmtOptions;

/* Format an AST back to canonical toke source.
 * Returns malloc'd string, caller frees.  Returns NULL on allocation failure.
 *
 * `src` is the original source text (needed to extract token text from the
 * tok_start / tok_len fields on leaf nodes).
 */
char *tkc_format(const Node *root, const char *src);

/* Format an AST with pretty-printing and/or identifier expansion.
 * Returns malloc'd string, caller frees.  Returns NULL on allocation failure.
 */
char *tkc_format_pretty(const Node *root, const char *src, FmtOptions opts);

/* tkc_minify — the deterministic single-line canonical form (116.7/B2): the
 * source re-lexed and re-emitted with minimal required whitespace, no newlines/
 * indentation/comments. Token-based (needs only the source, not an AST), so it
 * preserves every surface form exactly. The training target + tokenizer input.
 * Returns malloc'd string, caller frees; NULL on error. */
char *tkc_minify(const char *src, int src_len);

/*
 * tkc_fmt_changed_at — 131.157: compare the token streams of `src` and of
 * `out` (the --fmt text) under `profile`, comments dropped as the lexer drops
 * them.  Returns -1 when they are the same tokens (same kinds, same bytes),
 * else the byte offset in `src` of the first token that differs (src_len when
 * `out` has extra tokens; 0 when either text does not lex).  The lexer's
 * diagnostics are suppressed for the comparison: the source was lexed, and
 * reported, before.
 */
int tkc_fmt_changed_at(const char *src, int src_len, const char *out, int out_len,
                       Profile profile);

/*
 * tkc_fmt_unkeepable_comment_at — 131.161: --fmt and --pretty keep every
 * comment, writing a `#` / `//` line comment (W1020) as `(* text *)`, W1020's
 * own fix.  That rewrite is wrong when the text holds `(*` or `*)` (it would
 * nest or end early), so the driver declines (E9038) instead.  Returns the
 * byte offset of the first such line comment, else -1 (0 on allocation
 * failure, so the caller declines rather than lose text).
 */
int tkc_fmt_unkeepable_comment_at(const char *src, int src_len);

#endif /* TKC_FMT_H */
