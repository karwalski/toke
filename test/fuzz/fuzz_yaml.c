/*
 * fuzz_yaml.c — libFuzzer entry point for the std.yaml parser/converters.
 *
 * Drives the three untrusted-input entry points of yaml.c:
 *   - yaml_dec()        structure validation
 *   - yaml_from_json()  JSON → YAML  (PAR-01: snprintf-return accumulation
 *                        and int cap-pos underflow write past the heap buffer)
 *   - yaml_to_json()    YAML → JSON
 *
 * OWNERSHIP NOTE: yaml_from_json / yaml_to_json return EITHER a heap
 * buffer OR a static string literal ("null", "{}", "\"\"") on the error
 * paths (120.5 PAR-01), so a result may be freed only once it is known not
 * to be a literal.  127.295: the results are sealed strings (never freed by
 * toke); this target builds with -DTK_STR_NO_HEAP, where a "sealed" string
 * is the malloc fallback, so here they can and must be freed.  Until
 * 127.555 this target left them allocated on purpose.
 *
 * 127.555: that leak is what failed the Security nightly every night
 * from 2026-11-24 (libFuzzer: out-of-memory, ~2060 MB of a 2048 MB
 * rss_limit_mb).  yaml_from_json amplifies by the block indent (up to
 * YAML_MAX_INDENT columns a line, so an 801-byte nested array was 66 KB of
 * YAML), and every result of every input stayed allocated, so RSS climbed
 * with the run and the input that crossed the limit was any input.  No
 * single input needs more than a few MB.  Each heap result is now freed;
 * a literal fallback is told apart by asking the sanitizer allocator whether
 * it owns the pointer (both fuzz engines build with -fsanitize=address).
 *
 * 127.577: the YAML is bounded (1 MiB + 64 bytes per input byte, at most
 * 256 MiB; past it, or past 256 levels of nesting, yaml_from_json_r returns
 * YAML_ERR_TOOLARGE and no document).  This target checks the bound on every
 * input: a document longer than it is a crash.  The 60,511-byte input that
 * made 15.5 MB of YAML is corpus-adversarial/
 * yaml_fromjson_indent_amplification_127577.json.
 *
 * 127.600: an input that is not JSON is YAML_ERR_PARSE, also with no
 * document, and the offset yaml_from_json_at reports lies inside the input.
 *
 * 127.704: yaml_to_json_at returns JSON or one of the same two errors, never
 * both and never text yaml_from_json_at does not accept as JSON.
 *
 * Build:  make fuzz-yaml   (requires clang with -fsanitize=fuzzer)
 * Story:  120.22, 127.555, 127.577, 127.600, 127.704
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/stdlib/tk_c99_string.h" /* C99 strstr on glibc */

#include <sanitizer/allocator_interface.h>

#include "../../src/stdlib/yaml.h"

/* 127.555: free a converter result unless it is one of yaml.c's literal
 * fallbacks ("", "{}", ...), which the allocator does not own. */
static void free_result(const char *r)
{
    if (r && __sanitizer_get_ownership(r)) free((void *)r);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 65536) return 0;

    char *input = malloc(size + 1);
    if (!input) return 0;
    memcpy(input, data, size);
    input[size] = '\0';

    (void)yaml_dec(input);
    size_t at = 0;
    StrYamlResult fj = yaml_from_json_at(input, &at);
    if (!fj.is_err) {
        /* 127.577: never longer than the documented bound */
        if (strlen(fj.ok) > ((size_t)1 << 20) + 64 * size) abort();
        free_result(fj.ok);
    } else if ((fj.err.kind != YAML_ERR_TOOLARGE && fj.err.kind != YAML_ERR_PARSE)
               || fj.ok || !fj.err.msg || at > size) {
        abort();   /* the two errors (127.577, 127.600), no document with them */
    }
    StrYamlResult tj = yaml_to_json_at(input, &at);
    if (!tj.is_err) {
        /* 127.704: what is returned is JSON of at most 256 levels, and no
         * object in it has two members of the same name */
        StrYamlResult back = yaml_from_json_at(tj.ok, NULL);
        if (back.is_err && back.err.kind == YAML_ERR_PARSE) abort();
        if (!back.is_err) free_result(back.ok);
        free_result(tj.ok);
    } else if ((tj.err.kind != YAML_ERR_TOOLARGE && tj.err.kind != YAML_ERR_PARSE)
               || tj.ok || !tj.err.msg || at > size) {
        abort();
    }

    free(input);
    return 0;
}
