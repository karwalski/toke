/*
 * fuzz_toml.c — libFuzzer entry point for the std.toml loader.
 *
 * Drives toml_load() over arbitrary bytes. toml_load() wraps the vendored
 * tomlc17 parser (stdlib/vendor/tomlc17/tomlc17.c), so this target exercises
 * the whole TOML tokenizer/parser surface reachable from untrusted config
 * input. On success every value is then read through every accessor, and the
 * document is released with toml_free_root(). The vendored parser keeps its
 * assert() calls, as it does in a user's program, so an input that reaches one
 * is a crash here (127.743).
 *
 * Build:  make fuzz-toml   (requires clang with -fsanitize=fuzzer)
 *         Links toml.c and the vendored tomlc17.c; see fuzzing.md.
 * Story:  120.22
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/stdlib/toml.h"

/* Read every key of `tab`, as every kind, and go into its sub-tables. */
static void walk(void *tab)
{
    static const char kinds[] = "sidbt";
    int64_t n = toml_count(tab);
    int64_t *ks = malloc((size_t)(n ? n : 1) * sizeof *ks);
    if (!ks) return;
    toml_keys(tab, ks);
    for (int64_t i = 0; i < n; i++) {
        const char *k = (const char *)(intptr_t)ks[i];
        if (!toml_has(tab, k)) abort();
        TomlStrResult s = toml_get_str(tab, k);
        if (!s.is_err) free((void *)(uintptr_t)s.ok);
        (void)toml_get_i64(tab, k);
        (void)toml_get_f64(tab, k);
        (void)toml_get_bool(tab, k);
        TomlResult t = toml_get_section(tab, k);
        if (!t.is_err) walk(t.ok);
        for (const char *p = kinds; *p; p++) {
            TomlArrResult a = toml_get_arr(tab, k, *p);
            if (a.is_err) continue;
            for (int64_t j = 0; j < a.len; j++) {
                if (*p == 's') free((void *)(intptr_t)a.data[j]);
                if (*p == 't') walk((void *)(intptr_t)a.data[j]);
            }
            free(a.data);
        }
    }
    free(ks);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 65536) return 0;

    char *input = malloc(size + 1);
    if (!input) return 0;
    memcpy(input, data, size);
    input[size] = '\0';

    TomlResult r = toml_load(input);
    if (r.is_err) {
        if (!r.err_msg || !r.err_msg[0]) abort();   /* every refusal says why */
    } else {
        walk(r.ok);
        if (toml_free_root(r.ok) != 1 || toml_free_root(r.ok) != 0) abort();
    }

    free(input);
    return 0;
}
