/*
 * fuzz_xlsx.c — libFuzzer entry point for std.xlsx.
 *
 * An input that starts with "PK" is opened as a workbook file.  Any other is
 * the text of a workbook's parts, separated by 0xFF bytes in the order of
 * `parts` below; the harness stores them in an archive.  Mutations of the
 * second kind reach the XML readers directly instead of breaking the
 * container around them.
 *
 * The first sheets are read whole, and every cell's text is used.  miniz's CRC
 * comparison is compiled out (see fuzz_zip.c), so the archive built here
 * carries none.
 *
 * Build:  make fuzz-xlsx
 * Story:  135.36
 */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/stdlib/xlsx.h"
#include "../../src/stdlib/tk_c99_string.h"

static const char *const parts[] = {
    "xl/worksheets/sheet1.xml", "xl/sharedStrings.xml", "xl/styles.xml",
    "xl/workbook.xml", "xl/_rels/workbook.xml.rels",
};
#define NPARTS (sizeof parts / sizeof parts[0])

static uint8_t *put(uint8_t *p, uint32_t v, int n)
{
    while (n--) { *p++ = (uint8_t)v; v >>= 8; }
    return p;
}

/* A record's fields from "version needed" to "extra length". */
static uint8_t *fields(uint8_t *p, uint32_t size, uint32_t name)
{
    p = put(p, 20, 2); p = put(p, 0, 4); p = put(p, 0, 4); p = put(p, 0, 4);
    p = put(p, size, 4); p = put(p, size, 4); p = put(p, name, 2);
    return put(p, 0, 2);
}

static uint8_t *container(const uint8_t *d, size_t size, size_t *out)
{
    uint8_t *buf = malloc(size + NPARTS * 200 + 22), *p = buf;
    uint8_t cd[NPARTS * 100], *c = cd;
    uint32_t n = 0;
    if (!buf) return NULL;
    for (size_t i = 0; i < NPARTS && size; i++) {
        const uint8_t *e = memchr(d, 0xFF, size);
        size_t len = e ? (size_t)(e - d) : size, nl = strlen(parts[i]);
        uint32_t at = (uint32_t)(p - buf);
        p = put(p, 0x04034b50, 4); p = fields(p, (uint32_t)len, (uint32_t)nl);
        memcpy(p, parts[i], nl); p += nl;
        memcpy(p, d, len); p += len;
        c = put(c, 0x02014b50, 4); c = put(c, 20, 2);
        c = fields(c, (uint32_t)len, (uint32_t)nl);
        c = put(c, 0, 4); c = put(c, 0, 2); c = put(c, 0, 4); c = put(c, at, 4);
        memcpy(c, parts[i], nl); c += nl;
        n++;
        d += len; size -= len;
        if (e) { d++; size--; }
    }
    uint32_t at = (uint32_t)(p - buf), cl = (uint32_t)(c - cd);
    memcpy(p, cd, cl); p += cl;
    p = put(p, 0x06054b50, 4); p = put(p, 0, 4); p = put(p, n, 2);
    p = put(p, n, 2); p = put(p, cl, 4); p = put(p, at, 4); p = put(p, 0, 2);
    *out = (size_t)(p - buf);
    return buf;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static volatile size_t sink;
    if (size > 65536) return 0;

    uint8_t *made = NULL;
    size_t len = size;
    if (size < 2 || data[0] != 'P' || data[1] != 'K') {
        made = container(data, size, &len);
        if (!made) return 0;
    }
    TkXlsxBook *wb = xlsx_open_mem(made ? made : data, len);
    free(made);
    if (!wb) {
        if (!xlsx_lasterr()[0]) abort();
        return 0;
    }
    uint32_t n = xlsx_sheet_count(wb);
    for (uint32_t i = 0; i < n && i < 3; i++) {
        TkXlsxSheet *sh = xlsx_read_sheet(wb, xlsx_sheet_name(wb, i));
        if (!sh) {
            if (!xlsx_lasterr()[0]) abort();
            continue;
        }
        for (uint32_t r = 0; r < xlsx_row_count(sh); r++)
            for (uint32_t c = 0; c < xlsx_col_count(sh); c++) {
                const TkXlsxCell *x = xlsx_cell_at(sh, r, c);
                sink += strlen(x->ref) + strlen(x->raw) + strlen(x->value);
            }
        xlsx_sheet_free(sh);
    }
    xlsx_close(wb);
    return 0;
}
