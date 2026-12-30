/*
 * fuzz_zip.c — libFuzzer entry point for std.zip's reader.
 *
 * Opens arbitrary bytes as an archive and, when it is accepted, reads every
 * entry by its name, as a toke program does.  Three things are checked besides
 * what the sanitizers see:
 *
 *   - a refusal says why;
 *   - an entry read gives exactly the size its record declares;
 *   - every byte returned is used, so a MemorySanitizer build reports one that
 *     was never written.
 *
 * The Makefile rule compiles miniz's CRC comparison out: a mutated entry
 * almost never matches its CRC, and what lies behind the check would not be
 * reached.
 *
 * Build:  make fuzz-zip
 * Story:  135.36
 */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

#include "../../src/stdlib/zip.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static volatile unsigned sink;
    if (size > 65536) return 0;

    TkZipArchive *a = zip_open_mem(data, size);
    if (!a) {
        if (!zip_lasterr()[0] || zip_lasterr_kind() == ZIP_E_NONE) abort();
        return 0;
    }
    uint64_t budget = 1u << 22;     /* bytes unpacked per input */
    uint32_t n = zip_entry_count(a);
    for (uint32_t i = 0; i < n && i < 64; i++) {
        const TkZipEntry *e = zip_entry_at(a, i);
        if (e->size > budget) continue;
        budget -= e->size;
        /* of two entries with one name the first is read */
        const TkZipEntry *first = e;
        for (uint32_t j = 0; j < i; j++) {
            const char *p = zip_entry_at(a, j)->name, *q = e->name;
            while (*p && *p == *q) { p++; q++; }
            if (*p == *q) { first = zip_entry_at(a, j); break; }
        }
        if (first->size > budget) continue;
        uint64_t len = 0;
        uint8_t *b = zip_read_entry(a, e->name, &len);
        if (!b) {
            if (!zip_lasterr()[0]) abort();
            continue;
        }
        if (len != first->size || first->is_dir) abort();
        /* A branch on each byte: MemorySanitizer reports a branch, and proved
         * a comparison of one hash of them all false without the bytes. */
        for (uint64_t k = 0; k < len; k++) if (b[k]) sink++;
        free(b);
    }
    zip_close(a);
    return 0;
}
