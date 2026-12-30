/*
 * stdlib_deps.c — Selective stdlib linking: dependency table and resolver.
 *
 * Story: 46.1.2 (selective stdlib linking based on imports)
 */

#include "stdlib_deps.h"
#include <string.h>
#include "stdlib/tk_c99_string.h" /* 127.439: C99 strchr & co. on glibc */
#include <stdio.h>
#include <stdlib.h>

/* ── Static dependency table ────────────────────────────────────────── */
/*
 * Platform-dependent link flags (136.3).
 *
 * The table is a compile-time constant, so the platform is the host the
 * compiler was built for — the same assumption compile_binary() already makes
 * for its Homebrew include/lib paths.
 *
 * keychain.c dispatches on __APPLE__ / _WIN32 and its Apple path references
 * Security.framework (SecItem*) and CoreFoundation (CFString/CFData/CFDictionary).
 * Before 136.3 this entry carried empty flags, so every keychain consumer
 * failed to link on ~20 undefined _kSec* / _CF* symbols.
 */
#if defined(__APPLE__)
#  define TK_KEYCHAIN_FLAGS "-framework Security -framework CoreFoundation"
#elif defined(_WIN32)
#  define TK_KEYCHAIN_FLAGS "-ladvapi32"   /* Cred{Write,Read,Delete}A */
#else
#  define TK_KEYCHAIN_FLAGS ""             /* no-op stubs; isavailable() is false */
#endif

/*
 * 135.6: std.ocr binds macOS Vision through the Objective-C runtime C API
 * (objc_getClass / objc_msgSend) from a plain C99 translation unit -- the
 * same technique src/stdlib/webview.c uses for WebKit, and the reason this
 * story needs no toolchain change under ADR-0015.  None of these symbols is
 * on the default link line:
 *
 *   Vision          VNImageRequestHandler, VNRecognizeTextRequest
 *   ImageIO         CGImageSourceCreateWith{Data,URL}
 *   CoreGraphics    CGImageCreate, CGColorSpaceCreateDevice*
 *   CoreFoundation  CFData/CFString/CFURL
 *   Foundation      NSArray/NSMutableArray/NSString, reached by name
 *   -lobjc          objc_msgSend itself
 *
 * Omit -lobjc and the failure is ~6 undefined _objc_* symbols at link,
 * which is exactly the 136.3 keychain failure mode this comment exists to
 * stop repeating.  Off Apple the module is all NOENGINE stubs and needs no
 * flags at all.
 */
#if defined(__APPLE__)
#  define TK_OCR_FLAGS "-framework Vision -framework ImageIO " \
                       "-framework CoreGraphics -framework CoreFoundation " \
                       "-framework Foundation -lobjc"
#else
#  define TK_OCR_FLAGS ""            /* no-op stubs; isavailable() is false */
#endif

/*
 * Each entry maps a stdlib module name to:
 *   - c_files:     space-separated basenames of .c files it provides
 *   - deps:        space-separated module names it depends on
 *   - extra_flags: extra linker flags needed by the module
 *
 * Dependencies from Makefile test targets and #include analysis.
 * Vendor sources (cmark, tomlc17) are appended separately for md/toml.
 */

static const StdlibModule stdlib_table[] = {
    /* module          c_files                                  deps                                                                extra_flags */
    { "io",            "io_glue.c",                             "",                                                                 "" },
    { "str",           "str.c str_glue.c",                      "crypto time encoding",                                             "" },
    { "encoding",      "encoding.c encoding_glue.c",            "",                                                                 "" },
    { "env",           "env.c env_glue.c",                      "",                                                                 "" },
    { "file",          "file.c file_glue.c",                    "",                                                                 "" },
    { "path",          "path.c path_glue.c",                    "",                                                                 "" },
    { "args",          "args.c args_glue.c",                    "",                                                                 "" },
    { "process",       "process.c process_glue.c",              "",                                                                 "" },
    /* 138.11: `i=std:std;` -- std.homedir (stdlib/std.tki) is an alias whose
     * glue lives in process_glue.c, so the module is its dependency and
     * links nothing of its own.  Without this row nothing was linked for it
     * and std.homedir failed at link time unless std.process was imported. */
    { "std",           "",                                      "process",                                                          "" },
    { "crypto",        "crypto.c crypto_glue.c",                "str",                                                              "" },
    { "csv",           "csv.c csv_glue.c",                      "",                                                                 "" },
    { "fmt",           "fmt.c fmt_glue.c",                      "",                                                                 "" },  /* 131.30 */
    { "template",      "template.c template_glue.c",            "",                                                                 "" },
    { "math",          "math.c math_glue.c",                    "",                                                                 "-lm" },
    { "json",          "json.c json_glue.c",                    "",                                                                 "" },
    { "toon",          "toon.c toon_glue.c",                                "file",                                                                 "" },
    { "yaml",          "yaml.c yaml_glue.c",                    "file str",                                                         "" },  /* 136.32 */
    { "i18n",          "i18n.c i18n_glue.c",                                "collections str",                                                                 "" },
    { "time",          "tk_time.c time_glue.c",                 "",                                                                 "" },
    { "test",          "tk_test.c test_glue.c",                 "",                                                                 "" },
    { "log",           "log.c log_glue.c",                      "time",                                                             "-lz" },
    { "ws",            "ws.c ws_glue.c",                                  "",                                                                 "" },
    { "sse",           "sse.c sse_glue.c",                      "",                                                                 "" },  /* 136.32 */
    { "net",           "net.c net_glue.c",                      "",                                                                 "" },
    { "sys",           "sys.c sys_glue.c",                       "",                                                                 "" },
    { "image",         "image.c image_glue.c",                  "",                                                                 "" },  /* 136.32 */
    { "canvas",        "canvas.c canvas_glue.c",                              "",                                                                 "" },
    /* 136.33: chart.addchart / chart.serve are dashboard_* calls, so their
     * wrappers live in dashboard_glue.c and chart depends on dashboard. The
     * cycle (dashboard lists chart) is harmless: the closure is a set. */
    { "chart",         "chart.c chart_glue.c",                  "dashboard",                                                        "" },
    { "html",          "html.c html_glue.c",                                "",                                                                 "" },
    { "svg",           "svg.c svg_glue.c",                                 "",                                                                 "-lm" },
    /* 121.23 (INF-03): llm.c speaks https:// over OpenSSL; -lssl is what
     * makes llvm.c compile the module with TK_HAVE_OPENSSL. */
    { "llm",           "llm.c llm_glue.c",                      "",                                                                 "-lssl -lcrypto" },
    { "llmtool",       "llm_tool.c llm_tool_glue.c",            "llm",                                                              "" },
    { "ml",            "ml.c ml_glue.c",                        "",                                                                 "-lm" },
    { "encrypt",       "encrypt.c encrypt_glue.c",              "crypto encoding str",                                              "" },
    { "auth",          "auth.c auth_glue.c",                    "encoding crypto str",                                              "" },
    { "dataframe",     "dataframe.c dataframe_glue.c",          "csv str",                                                          "" },  /* 136.32 */
    { "analytics",     "analytics.c analytics_glue.c",          "dataframe csv str math",                                           "-lm" },  /* 136.32 */
    { "router",        "router.c router_glue.c",                "ws",                                                               "-lz" },
    { "dashboard",     "dashboard.c dashboard_glue.c",          "chart html router",                                                "-lz" },
    { "http",          "http.c http2.c acme.c proxy.c cache.c content.c metrics.c ws_server.c hooks.c tk_web_glue.c",
                                                                "encoding log str crypto ws router net yaml toon i18n html svg canvas chart dashboard dataframe template toml file auth encrypt llm ml task", "-lssl -lcrypto -lz -lm -lpthread" },
    { "toml",          "toml.c toml_glue.c",                    "file",                                                             "" },  /* 121.74: toml_load_file reads via file_read */  /* vendor sources appended separately */
    { "md",            "md.c md_glue.c",                        "",                                                                 "" },  /* vendor sources appended separately */
    /* 135.1: zip.c #includes the vendored miniz.c into its own translation
     * unit (see the header comment there), so miniz is NOT listed as a
     * separate vendor source the way tomlc17 and cmark are — but it is still
     * probed at compile time by append_vendor_sources() so a missing checkout
     * is named rather than surfacing as an opaque clang E9003. std.zip has no
     * module deps: it needs nothing but libc. */
    { "zip",           "zip.c zip_glue.c",                      "",                                                                 "" },
    /* 135.4: std.xlsx is a parser ON TOP of std.zip, not a second vendored
     * library — an XLSX is a zip of XML, so the dep is "zip" and nothing
     * else.  The dep is what drags zip.c, and through it miniz, into the
     * link: without it a program importing only std.xlsx compiles and then
     * fails at link on an undefined zip_open_mem, which is exactly 136.33's
     * failure mode and is invisible unless std.xlsx is the SOLE import.
     * test/conform/C031 compiles such a program as its first case. */
    { "xlsx",          "xlsx.c xlsx_glue.c",                    "zip",                                                              "" },
    /* 135.3: std.pdf has NO module dependencies -- unlike std.xlsx, a PDF is
     * not a zip.  FlateDecode goes through zlib, which is already on every
     * toke binary's link line (LDLIBS in the Makefile), so the "-lz" here is
     * belt and braces for a link line that ever stops carrying it rather
     * than a new dependency.  Three C files, because the object/xref layer
     * (pdf.c), the content-stream interpreter (pdftext.c) and the generated
     * standard-14 metric tables (pdffont.c) are three separable concerns and
     * the last of them is machine-written. */
    { "pdf",           "pdf.c pdftext.c pdffont.c pdf_glue.c",  "",                                                                 "-lz" },
    /* 135.6: std.ocr is the OTHER END of the route std.pdf opens.  pdf.hastext
     * tells a caller which pages have a text layer; the ones that do not come
     * here.  There is deliberately NO module dependency on pdf: the two are
     * used together but neither needs the other's symbols, and a dep would
     * drag a PDF parser into a program that only recognises PNGs.  There is
     * no dependency on image either -- ocr.runsraw takes the raw pixel buffer
     * std.image already produces, which is composition without coupling. */
    { "ocr",           "ocr.c ocr_glue.c",                      "",                                                                 TK_OCR_FLAGS },
    /* 127.269: db_glue.c calls tk_time_nowms_w (time_glue.c).  It linked
     * only because time is reached from the core modules; say so here. */
    { "db",            "db.c db_glue.c",                      "time",                                                             "-lsqlite3" },
    { "collections",   "collections.c collections_glue.c",      "",                                                                 "" },
    { "xml",           "xml.c xml_glue.c",                       "",                                                                 "" },  /* 131.46 */
    { "soap",          "soap.c soap_glue.c",                     "",                                                                 "" },  /* 131.46 */
    { "vecstore",      "vecstore.c vecstore_glue.c",             "",                                                                 "-lpthread" },
    /* 136.5: the "secure_mem" row that sat here was doubly dead. Its module
     * name could never be imported (the lexer rejects the underscore, E1003),
     * and it paired secure_mem.c with securemem_glue.c -- two different symbol
     * families -- so it could not have linked had anything reached it. */
    { "securemem",     "securemem.c securemem_glue.c",           "",                                                                 "" },
    { "tls",           "tls.c tls_glue.c",                       "",                                                                 "-lssl -lcrypto" },
    { "keychain",      "keychain.c keychain_glue.c",             "",                                                                 TK_KEYCHAIN_FLAGS },
    /* 136.75: tk_infer_unload calls tk_infer_stream_cleanup, so infer.c
     * no longer links without infer_stream.c (prefetch thread: -lpthread). */
    { "infer",         "infer.c infer_stream.c infer_glue.c",    "",                                                                 "-lpthread" },
    /* 137.12/136.47: the "infer_stream" row is withdrawn. It was dead in
     * exactly the way 136.5's "secure_mem" row was dead: the lexer rejects an
     * underscore in an identifier, so `i=x:std.infer_stream;` cannot be
     * written at all -- it is E1003 before any of this is consulted. The row
     * also carried no glue, so not one symbol was reachable through it even
     * if the name had been spellable. It was the ninth of the nine modules
     * registered with no .tki, and the only one where generating an interface
     * would have documented a module nobody can import. Disk-streaming
     * inference lives on std.infer (`infer.loadstreaming`); infer_stream.c is
     * kept and unbuilt for whoever implements it. */
    { "mlx",           "mlx.c mlx_glue.c",                       "",                                                                 "" },
    { "mdns",          "mdns.c mdns_glue.c",                     "",                                                                 "" },
    /* 136.2: "webview" is withdrawn — stdlib/webview.tki is deleted, so
     * `i=wv:std.webview;` now fails at the import with E2030 naming the module
     * and line instead of producing a link error over mangled symbols. The C
     * core (webview.c, webview.h) is kept, unbuilt, for whoever restores it.
     * Restoring the row needs "-framework WebKit -framework Cocoa -lobjc"
     * alongside webview_glue.c; the objc runtime symbols are not on the default
     * link line either. */
    { "mem",           "mem.c",                                 "",                                                                 "" },
    { "os",            "os.c os_glue.c",                        "",                                                                 "" },
    { "stack",         "collections.c collections_glue.c",      "",                                                                 "" },
    { "queue",         "collections.c collections_glue.c",      "",                                                                 "" },
    { "set",           "collections.c collections_glue.c",      "",                                                                 "" },
    { "vec",           "collections.c collections_glue.c",      "",                                                                 "" },
    { "array",         "collections.c collections_glue.c",      "",                                                                 "" },  /* 127.42: tk_array_* glue, no .tki */
    /* 127.572: the pool of the `sc` construct.  Not a module: std.task is
     * withdrawn, and "#sc" is not a name an import path can spell.  Added by
     * need_sc_module when a program starts a task. */
    { "#sc",           "task.c",                                "",                                                                 "-lpthread" },
    { "clipboard",     "clipboard_glue.c",                      "",                                                                 "" },
    /* 136.45: "fs" and "string" are withdrawn -- bare second names for
     * std.file and std.str that existed only because one downstream project
     * imported them.  `i=x:std.fs;` / `i=x:std.string;` now fail at the
     * import (E2030); the consumer renames to std.file / std.str. */
    { NULL, NULL, NULL, NULL }  /* sentinel */
};

/* Vendored cmark .c file basenames (mirrors Makefile CMARK_SRCS, excluding main.c) */
static const char *cmark_files[] = {
    "blocks.c", "buffer.c", "cmark_ctype.c", "cmark.c", "commonmark.c",
    "houdini_href_e.c", "houdini_html_e.c", "houdini_html_u.c",
    "html.c", "inlines.c", "iterator.c", "latex.c", "man.c", "node.c",
    "references.c", "render.c", "scanners.c", "utf8.c", "xml.c",
    NULL
};

/* ── Helper: find module entry in the table ─────────────────────────── */

static const StdlibModule *find_module(const char *name) {
    for (int i = 0; stdlib_table[i].module; i++) {
        if (!strcmp(stdlib_table[i].module, name))
            return &stdlib_table[i];
    }
    return NULL;
}

/* ── Helper: check if a word is already in a space-separated list ──── */

static int word_in_list(const char *list, const char *word) {
    size_t wlen = strlen(word);
    const char *p = list;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *end = p;
        while (*end && *end != ' ') end++;
        if ((size_t)(end - p) == wlen && !memcmp(p, word, wlen))
            return 1;
        p = end;
    }
    return 0;
}

/* ── Helper: is a whole flag (possibly "-framework X") already present? ── */

static int flag_in_list(const char *list, const char *flag) {
    /* Space-pad both sides so a substring match is a whole-token match. */
    char hay[1024], needle[160];
    snprintf(hay, sizeof hay, " %s ", list);
    snprintf(needle, sizeof needle, " %s ", flag);
    return strstr(hay, needle) != NULL;
}

/* ── Helper: append .c files for a module to the sources buffer ────── */

/* 138.14: append " <word>" to buf, or set *ovf and leave buf as it was —
 * never a word cut short. */
static void append_word(char *buf, size_t bufsz, const char *word, int *ovf) {
    size_t cur = strlen(buf);
    int w = snprintf(buf + cur, bufsz - cur, " %s", word);
    if (w < 0 || (size_t)w >= bufsz - cur) { buf[cur] = '\0'; *ovf = 1; }
}

/* 138.14: is `word` a whole space-separated word of `list`?  (Replaces a copy
 * of the list into an 8 KB buffer, which itself truncated.) */
static int list_has_word(const char *list, const char *word) {
    size_t wl = strlen(word);
    for (const char *p = strstr(list, word); p; p = strstr(p + 1, word))
        if ((p == list || p[-1] == ' ') && (p[wl] == '\0' || p[wl] == ' ')) return 1;
    return 0;
}

static void append_module_sources(char *buf, size_t bufsz, const char *dir,
                                  const char *c_files, int *ovf) {
    /* c_files is space-separated basenames like "str.c http.c" */
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", c_files);
    char *save = NULL;
    char *tok = strtok_r(tmp, " ", &save);
    while (tok) {
        /* De-dup: several modules share a .c file (e.g. stack/queue/set/vec all
         * map to collections.c, which the core also adds). Linking the same
         * source twice yields duplicate-symbol errors. Append each path once. */
        char path[4096];
        int pw = snprintf(path, sizeof path, "%s/%s", dir, tok);
        if (pw < 0 || (size_t)pw >= sizeof path) { *ovf = 1; return; }
        if (!list_has_word(buf, path))             /* append only if not present */
            append_word(buf, bufsz, path, ovf);
        tok = strtok_r(NULL, " ", &save);
    }
}

/* ── Helper: append extra flags if not already present ──────────────── */

static void append_flags(char *flags, size_t flagsz, const char *extra) {
    if (!extra || !extra[0]) return;
    /* Parse space-separated flags and add each if not already present.
     *
     * 136.3: "-framework X" is two whitespace-separated words but one
     * indivisible flag.  Deduplicating word-by-word dropped the second
     * "-framework" of a pair, so "-framework Security -framework CoreFoundation"
     * degraded to "-framework Security CoreFoundation" and clang then treated
     * "CoreFoundation" as an input filename.  Consume the operand with the
     * flag and dedupe the pair as a unit. */
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s", extra);
    char *save = NULL;
    char *tok = strtok_r(tmp, " ", &save);
    while (tok) {
        char pair[128];
        const char *item = tok;
        if (!strcmp(tok, "-framework")) {
            char *operand = strtok_r(NULL, " ", &save);
            if (!operand) break;   /* malformed: no framework name follows */
            snprintf(pair, sizeof pair, "-framework %s", operand);
            item = pair;
        }
        if (!flag_in_list(flags, item)) {
            size_t cur = strlen(flags);
            snprintf(flags + cur, flagsz - cur, " %s", item);
        }
        tok = strtok_r(NULL, " ", &save);
    }
}

/* ── Public wrapper for append_flags (used by llvm.c compile_binary) ── */

void stdlib_deps_append_flags(char *flags, size_t flagsz, const char *extra) {
    append_flags(flags, flagsz, extra);
}

/* ── Helper: append vendor sources for toml/md ─────────────────────── */

/*
 * require_vendor_file — Story 127.85.
 *
 * tkc hands these vendored .c files straight to clang.  When they are absent
 * the only symptom used to be an opaque E9003 listing "no such file or
 * directory" for up to nineteen cmark paths, naming neither the dependency nor
 * the reason — which is how stdlib/vendor stayed untracked and invisible for
 * as long as it did.  Stop here instead, name the dependency, and say where to
 * read about it.  There is no way to carry on: the compile cannot succeed and
 * the caller in llvm.c ignores a non-zero return from dep resolution.
 */
static void require_vendor_file(const char *path, const char *lib,
                                const char *module) {
    FILE *f = fopen(path, "r");
    if (f) { fclose(f); return; }

    fprintf(stderr,
        "\ntoke: missing vendored dependency '%s', required by module std.%s\n"
        "  expected: %s\n\n"
        "  tkc compiles this source directly into every binary that imports\n"
        "  std.%s, so the compile cannot proceed without it.\n\n"
        "  stdlib/vendor is TRACKED in the toke repository — it is not a\n"
        "  submodule and there is no fetch step.  If it is missing, this\n"
        "  checkout is incomplete or the files were deleted locally:\n"
        "      git checkout -- stdlib/vendor\n\n"
        "  See stdlib/vendor/README.md for provenance and the update\n"
        "  procedure, and `make vendor-check` to test a checkout.\n\n",
        lib, module, path, module);
    exit(1);
}

static void append_vendor_sources(char *buf, size_t bufsz, const char *dir,
                                  const char *module, int *ovf) {
    char vendor[4096];   /* 138.14: was 512 — a long checkout path cut it */
    int vw = snprintf(vendor, sizeof vendor, "%s/../../stdlib/vendor", dir);
    if (vw < 0 || (size_t)vw >= sizeof vendor) { *ovf = 1; return; }

    if (!strcmp(module, "toml")) {
        char path[4200];
        snprintf(path, sizeof path, "%s/tomlc17/tomlc17.c", vendor);
        require_vendor_file(path, "tomlc17", "toml");
        append_word(buf, bufsz, path, ovf);
    } else if (!strcmp(module, "md")) {
        /* One probe is enough: the nineteen cmark sources ship together. */
        char path[4200];
        snprintf(path, sizeof path, "%s/cmark/src/cmark.c", vendor);
        require_vendor_file(path, "cmark", "md");
        for (int i = 0; cmark_files[i]; i++) {
            snprintf(path, sizeof path, "%s/cmark/src/%s", vendor, cmark_files[i]);
            append_word(buf, bufsz, path, ovf);
        }
    } else if (!strcmp(module, "zip")) {
        /* 135.1: nothing is APPENDED here — src/stdlib/zip.c #includes the
         * vendored miniz.c into its own translation unit so that miniz's four
         * required -D switches live in one place (see zip.c).  But the probe
         * still belongs here: without it a checkout missing stdlib/vendor/miniz
         * fails as `fatal error: '../../stdlib/vendor/miniz/miniz.c' file not
         * found` wrapped in E9003, which is exactly the opaque failure 127.85
         * was filed to remove.  Both files are probed because zip.c includes
         * the .c and the .c includes the .h. */
        char path[4200];
        snprintf(path, sizeof path, "%s/miniz/miniz.c", vendor);
        require_vendor_file(path, "miniz", "zip");
        snprintf(path, sizeof path, "%s/miniz/miniz.h", vendor);
        require_vendor_file(path, "miniz", "zip");
    }
}

/* ── resolve_stdlib_deps ────────────────────────────────────────────── */

static int g_need_sc;
void stdlib_deps_need_sc(void) { g_need_sc = 1; }
/* Append the pool's module to the needed list when a program starts tasks. */
static void need_sc_module(char *needed, size_t sz) {
    if (!g_need_sc || word_in_list(needed, "#sc")) return;
    size_t cur = strlen(needed);
    snprintf(needed + cur, sz - cur, "%s#sc", cur ? " " : "");
}

int resolve_stdlib_deps(const char *stdlib_dir, const SymbolTable *st,
                        ResolvedDeps *out) {
    if (!stdlib_dir || !stdlib_dir[0]) return -1;

    out->sources[0] = '\0';
    out->overflow = 0;   /* 138.14 */
    out->flags[0]   = '\0';

    /* Collect the set of needed module names via BFS/iterative closure.
     * We use a simple string list of resolved module names. */
    char needed[2048];    /* space-separated module names */
    needed[0] = '\0';

    /* tk_web_glue.c (static) and glue_gen.c (auto-generated) are always
     * linked and wrap these modules.  Their implementations must always
     * be present even if the user program does not import them, because
     * the glue code references their symbols unconditionally.
     *
     * This list is the union of:
     *   - tk_web_glue.c #includes: str http env log router file path
     *     args toml md crypto math time net sys
     *   - glue_gen.c modules[]: json toon yaml i18n ws */
    static const char *glue_deps[] = {
        "str", "io", "collections", "http", "env", "log", "router",
        "file", "path", "args", "toml", "md", "crypto", "math",
        "time", "net", "sys", "json", "toon", "yaml", "i18n", "ws",
        NULL
    };
    for (int i = 0; glue_deps[i]; i++) {
        size_t cur = strlen(needed);
        snprintf(needed + cur, sizeof needed - cur,
                 "%s%s", cur ? " " : "", glue_deps[i]);
    }

    /* Seed with std.* imports from the symbol table */
    for (int i = 0; i < st->count; i++) {
        const char *path = st->entries[i].module_path;
        if (!path) continue;
        /* module_path is "std.json", "std.str", etc.  138.11: or the bare
         * "std" of `i=std:std;`, whose row pulls in std.process. */
        const char *mod;
        if (!strcmp(path, "std")) mod = "std";
        else if (strncmp(path, "std.", 4) == 0) mod = path + 4;
        else continue;
        if (!word_in_list(needed, mod)) {
            size_t cur = strlen(needed);
            snprintf(needed + cur, sizeof needed - cur, " %s", mod);
        }
    }

    /* Transitive closure: keep expanding until no new deps are found */
    int changed = 1;
    while (changed) {
        changed = 0;
        /* Walk the needed list and add deps for each module */
        char snapshot[2048];
        snprintf(snapshot, sizeof snapshot, "%s", needed);
        char *save = NULL;
        char *tok = strtok_r(snapshot, " ", &save);
        while (tok) {
            const StdlibModule *m = find_module(tok);
            if (m && m->deps[0]) {
                /* Parse deps and add any not yet in needed */
                char deps_copy[512];
                snprintf(deps_copy, sizeof deps_copy, "%s", m->deps);
                char *save2 = NULL;
                char *dep = strtok_r(deps_copy, " ", &save2);
                while (dep) {
                    if (!word_in_list(needed, dep)) {
                        size_t cur = strlen(needed);
                        snprintf(needed + cur, sizeof needed - cur,
                                 " %s", dep);
                        changed = 1;
                    }
                    dep = strtok_r(NULL, " ", &save2);
                }
            }
            tok = strtok_r(NULL, " ", &save);
        }
    }

    /* Always include tk_runtime.c (tk_web_glue.c is now part of the http module)
     * and capabilities.c (124.4: the capability broker is a universal dep —
     * tk_runtime_init calls tk_cap_init, and every gated sink calls tk_cap_check). */
    snprintf(out->sources, sizeof out->sources,
             "%s/tk_runtime.c %s/capabilities.c",
             stdlib_dir, stdlib_dir);
    if (strlen(out->sources) + 1 >= sizeof out->sources) out->overflow = 1;   /* 138.14 */

    /* For each needed module, append its .c files and vendor sources */
    {
        char snap[2048];
        snprintf(snap, sizeof snap, "%s", needed);
        char *save = NULL;
        char *tok = strtok_r(snap, " ", &save);
        while (tok) {
            const StdlibModule *m = find_module(tok);
            if (m) {
                append_module_sources(out->sources, sizeof out->sources,
                                      stdlib_dir, m->c_files, &out->overflow);
                append_flags(out->flags, sizeof out->flags, m->extra_flags);
                append_vendor_sources(out->sources, sizeof out->sources,
                                      stdlib_dir, tok, &out->overflow);
            }
            tok = strtok_r(NULL, " ", &save);
        }
    }

    return out->overflow ? TKC_DEPS_OVERFLOW : 0;   /* 138.14 */
}

/* ── resolve_stdlib_deps_imports_only ────────────────────────────────── */

int resolve_stdlib_deps_imports_only(const char *stdlib_dir,
                                     const SymbolTable *st,
                                     ResolvedDeps *out) {
    if (!stdlib_dir || !stdlib_dir[0]) return -1;

    out->sources[0] = '\0';
    out->overflow = 0;   /* 138.14 */
    out->flags[0]   = '\0';

    /* Collect only the modules actually imported by the program */
    char needed[2048];
    needed[0] = '\0';

    for (int i = 0; i < st->count; i++) {
        const char *path = st->entries[i].module_path;
        if (!path) continue;
        const char *mod;   /* 138.11: the bare "std" too, as above */
        if (!strcmp(path, "std")) mod = "std";
        else if (strncmp(path, "std.", 4) == 0) mod = path + 4;
        else continue;
        if (!word_in_list(needed, mod)) {
            size_t cur = strlen(needed);
            snprintf(needed + cur, sizeof needed - cur,
                     "%s%s", cur ? " " : "", mod);
        }
    }

    need_sc_module(needed, sizeof needed);   /* 127.571 */

    /* Transitive closure over dependencies */
    int changed = 1;
    while (changed) {
        changed = 0;
        char snapshot[2048];
        snprintf(snapshot, sizeof snapshot, "%s", needed);
        char *save = NULL;
        char *tok = strtok_r(snapshot, " ", &save);
        while (tok) {
            const StdlibModule *m = find_module(tok);
            if (m && m->deps[0]) {
                char deps_copy[512];
                snprintf(deps_copy, sizeof deps_copy, "%s", m->deps);
                char *save2 = NULL;
                char *dep = strtok_r(deps_copy, " ", &save2);
                while (dep) {
                    if (!word_in_list(needed, dep)) {
                        size_t cur = strlen(needed);
                        snprintf(needed + cur, sizeof needed - cur,
                                 " %s", dep);
                        changed = 1;
                    }
                    dep = strtok_r(NULL, " ", &save2);
                }
            }
            tok = strtok_r(NULL, " ", &save);
        }
    }

    /* Always-needed modules: str, collections, args are used without
     * explicit imports (built-in array/map/str methods like .push, .get, .len).
     * Add them to the needed list so their transitive deps get resolved. */
    static const char *core_modules[] = { "str", "collections", "args", NULL };
    for (int i = 0; core_modules[i]; i++) {
        if (!word_in_list(needed, core_modules[i])) {
            size_t cur = strlen(needed);
            snprintf(needed + cur, sizeof needed - cur,
                     "%s%s", cur ? " " : "", core_modules[i]);
        }
    }

    /* Re-run transitive closure with the core modules added */
    changed = 1;
    while (changed) {
        changed = 0;
        char snapshot2[2048];
        snprintf(snapshot2, sizeof snapshot2, "%s", needed);
        char *save3 = NULL;
        char *tok3 = strtok_r(snapshot2, " ", &save3);
        while (tok3) {
            const StdlibModule *m = find_module(tok3);
            if (m && m->deps[0]) {
                char deps_copy2[512];
                snprintf(deps_copy2, sizeof deps_copy2, "%s", m->deps);
                char *save4 = NULL;
                char *dep2 = strtok_r(deps_copy2, " ", &save4);
                while (dep2) {
                    if (!word_in_list(needed, dep2)) {
                        size_t cur = strlen(needed);
                        snprintf(needed + cur, sizeof needed - cur, " %s", dep2);
                        changed = 1;
                    }
                    dep2 = strtok_r(NULL, " ", &save4);
                }
            }
            tok3 = strtok_r(NULL, " ", &save3);
        }
    }

    /* Always include tk_runtime.c + capabilities.c (universal deps, 124.4). */
    snprintf(out->sources, sizeof out->sources,
             "%s/tk_runtime.c %s/capabilities.c", stdlib_dir, stdlib_dir);
    if (strlen(out->sources) + 1 >= sizeof out->sources) out->overflow = 1;   /* 138.14 */

    /* Append .c files and vendor sources for each needed module */
    {
        char snap[2048];
        snprintf(snap, sizeof snap, "%s", needed);
        char *save = NULL;
        char *tok = strtok_r(snap, " ", &save);
        while (tok) {
            const StdlibModule *m = find_module(tok);
            if (m) {
                append_module_sources(out->sources, sizeof out->sources,
                                      stdlib_dir, m->c_files, &out->overflow);
                append_flags(out->flags, sizeof out->flags, m->extra_flags);
                append_vendor_sources(out->sources, sizeof out->sources,
                                      stdlib_dir, tok, &out->overflow);
            }
            tok = strtok_r(NULL, " ", &save);
        }
    }

    return out->overflow ? TKC_DEPS_OVERFLOW : 0;   /* 138.14 */
}

/*
 * stdlib_module_registered (127.42) — is `name` a real std.* module?
 *
 * The import resolver uses this as one half of its existence gate: a
 * `std.<name>` import is accepted when the module is registered here (native
 * glue) or ships a .tki interface. Without it the resolver accepted any
 * `std.<anything>` and the generic `tk_<mod>_<m>_w` call rule fabricated
 * symbols, so a typo surfaced only at link time — or never, under --check.
 *
 * Returns 1 if the module is in the dependency table, 0 otherwise.
 */
int stdlib_module_registered(const char *name) {
    if (!name || !*name) return 0;
    return find_module(name) != NULL;
}
