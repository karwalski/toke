/* names.c — Import resolver and name-resolution pass for the toke
 *           reference compiler. Story 1.2.3 (import resolver),
 *           extended by the name-resolution pass (resolve_names).
 *
 * This file contains two major subsystems:
 *
 *   1. **Import resolution** (resolve_imports):
 *      Walks the top-level AST produced by the parser, finds every
 *      NODE_IMPORT node, and verifies that the corresponding .tki
 *      interface file exists on disk (or that the module belongs to the
 *      std.* standard-library namespace, which is always treated as
 *      resolved without file I/O).  The output is a flat SymbolTable
 *      mapping alias names to dotted module paths.  Circular-import
 *      detection uses an in-flight stack (InFlight).
 *
 *   2. **Name resolution** (resolve_names):
 *      A second tree walk that builds a lexical scope chain (Scope /
 *      Decl linked lists allocated from an Arena) and checks that every
 *      identifier reference has a visible declaration.  The module scope
 *      is seeded with predefined identifiers (true, false, built-in
 *      types), import aliases from the SymbolTable, and all top-level
 *      declarations (two-pass: register first, then resolve bodies, so
 *      forward references work).
 *
 * Both passes communicate errors through the diagnostic subsystem
 * (diag_emit) and return 0 on success or -1 on any failure.
 */
#include "names.h"
#include "typeid.h"  /* 127.714: module-plus-name type identity */
#include "stdlib_deps.h"   /* 127.42: std.* module existence gate */
#include "types.h"        /* 137.4: E4033 — a type name is not a value */
#include "tkc_limits.h"
#include "tki_scan.h"     /* 127.134a: structural .tki record iteration */
#include "tkc_caps.h"     /* 138.15: the funcs/structs caps, one counting rule */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stdlib/tk_c99_string.h" /* 127.439: C99 strchr & co. on glibc */

/* ── Helpers ──────────────────────────────────────────────────────────── */

/*
 * span_dup — copy a token span into a new heap-allocated string.
 *
 * Parameters:
 *   src   — full source buffer.
 *   start — byte offset into src where the span begins.
 *   len   — number of bytes to copy.
 *
 * Returns a NUL-terminated heap string, or NULL on allocation failure.
 * The caller is responsible for freeing the returned pointer.
 */
static char *span_dup(const char *src, int start, int len) {
    char *s = (char *)malloc((size_t)(len + 1));
    if (!s) return NULL;
    memcpy(s, src + start, (size_t)len);
    s[len] = '\0';
    return s;
}

/*
 * node_path_str — reconstruct a dotted module path from a NODE_MODULE_PATH
 *                 AST node into a caller-supplied buffer.
 *
 * A NODE_MODULE_PATH contains one or more children, each representing a
 * single segment of the dotted path (e.g. "std", "io").  This function
 * concatenates them with '.' separators to produce the canonical string
 * form (e.g. "std.io").
 *
 * Parameters:
 *   mp     — the NODE_MODULE_PATH node whose children are path segments.
 *   src    — the full source buffer (segment text is extracted via
 *            tok_start / tok_len).
 *   buf    — output buffer.
 *   buf_sz — size of buf in bytes.
 *
 * Returns buf on success, or NULL if the path would overflow the buffer.
 */
static char *node_path_str(const Node *mp, const char *src,
                            char *buf, int buf_sz) {
    int pos = 0;
    for (int i = 0; i < mp->child_count; i++) {
        const Node *seg = mp->children[i];
        if (i > 0) { if (pos + 1 >= buf_sz) return NULL; buf[pos++] = '.'; }
        int slen = seg->tok_len;
        if (pos + slen >= buf_sz) return NULL;
        memcpy(buf + pos, src + seg->tok_start, (size_t)slen);
        pos += slen;
    }
    buf[pos] = '\0';
    return buf;
}

/*
 * dots_to_slashes — convert a dotted module path (e.g. "net.http") into
 * a file-system relative path (e.g. "net/http") by replacing every '.'
 * with '/'.  Operates in-place on a mutable string.
 */
static void dots_to_slashes(char *s) { for (; *s; s++) if (*s == '.') *s = '/'; }

/*
 * build_avail_list — scan a directory for available .tki interface files
 *                    and return them as a comma-separated string.
 *
 * This is called when an import fails to resolve so the diagnostic
 * message can suggest available modules (a "did you mean?" affordance).
 *
 * Parameters:
 *   sp        — the search_path directory to scan.
 *   max_avail — compiler limit on the number of modules to collect
 *               (from TkcLimits.max_avail_modules).
 *
 * Returns a heap-allocated string like "foo.tki, bar.tki" or an empty
 * string "" if no .tki files are found.  The caller must free the result.
 * Emits E9010 if the number of .tki files exceeds max_avail.
 */
static char *build_avail_list(const char *sp, int max_avail) {
    char **av = (char **)malloc((size_t)max_avail * sizeof(char *));
    if (!av) { char *e = (char *)malloc(1); if (e) e[0] = '\0'; return e; }
    int n = 0;
    if (sp) {
        DIR *d = opendir(sp);
        if (d) {
            struct dirent *e;
            while (n < max_avail && (e = readdir(d)) != NULL) {
                size_t nl = strlen(e->d_name);
                if (nl > 4 && memcmp(e->d_name + nl - 4, ".tki", 4) == 0) {
                    av[n] = strdup(e->d_name);
                    if (av[n]) n++;
                }
            }
            closedir(d);
            if (n >= max_avail)
                diag_emit(DIAG_ERROR, E9010, 0, 0, 0, "compiler limit exceeded: too many modules in directory", "fix", (const char *)NULL);
        }
    }
    if (n == 0) { free(av); char *e = (char *)malloc(1); if (e) e[0] = '\0'; return e; }
    int total = 0;
    for (int i = 0; i < n; i++) { if (i) total += 2; total += (int)strlen(av[i]); }
    char *out = (char *)malloc((size_t)(total + 1));
    if (!out) { for (int i = 0; i < n; i++) free(av[i]); free(av); return NULL; }
    int pos = 0;
    for (int i = 0; i < n; i++) {
        if (i) { out[pos++] = ','; out[pos++] = ' '; }
        int l = (int)strlen(av[i]);
        memcpy(out + pos, av[i], (size_t)l); pos += l;
        free(av[i]);
    }
    out[pos] = '\0';
    free(av);
    return out;
}

/*
 * tki_exists — check whether a .tki interface file exists and is readable.
 *
 * Constructs the path "<sp>/<rel>.tki" and attempts to fopen it.
 * Returns 1 if the file can be opened (and closes it immediately),
 * or 0 if it cannot be found / opened.
 *
 * Parameters:
 *   sp  — the search directory (defaults to "." if NULL).
 *   rel — the relative path with slashes (already converted from dots
 *          by dots_to_slashes), without the .tki extension.
 */
static int tki_exists(const char *sp, const char *rel) {
    char full[TKC_MAX_PATH * 2];
    /* Try slash-separated path first: mod/a.tki */
    int n = snprintf(full, sizeof(full), "%s/%s.tki", sp ? sp : ".", rel);
    if (n >= 0 && n < (int)sizeof(full)) {
        FILE *f = fopen(full, "r");
        if (f) { fclose(f); return 1; }
    }
    /* Also try dot-separated name: mod.a.tki (Story 81b.7) */
    char dotrel[TKC_MAX_PATH];
    strncpy(dotrel, rel, sizeof(dotrel) - 1);
    dotrel[sizeof(dotrel) - 1] = '\0';
    for (char *p = dotrel; *p; p++) if (*p == '/') *p = '.';
    n = snprintf(full, sizeof(full), "%s/%s.tki", sp ? sp : ".", dotrel);
    if (n >= 0 && n < (int)sizeof(full)) {
        FILE *f = fopen(full, "r");
        if (f) { fclose(f); return 1; }
    }
    return 0;
}

/* ── In-flight set for circular-import detection ─────────────────────── */

/*
 * InFlight — a small stack of module paths currently being resolved.
 *
 * When resolve_imports begins resolving a module it pushes its dotted
 * path onto this stack.  Before starting any new resolution it checks
 * whether the path is already on the stack; if so, a circular import
 * has been detected and E2031 is emitted.  After a module finishes
 * resolving its path is popped.
 *
 * The capacity is bounded by limits->max_imports_in_flight.
 */
typedef struct { const char **paths; int count; int capacity; } InFlight;

/*
 * ifl_has — return 1 if module path p is already on the in-flight stack.
 * Uses strcmp for exact string comparison on the dotted path.
 */
static int  ifl_has (const InFlight *f, const char *p) {
    for (int i = 0; i < f->count; i++) if (strcmp(f->paths[i], p) == 0) return 1;
    return 0;
}
/*
 * ifl_push — push a module path onto the in-flight stack.
 * Emits E9010 and returns without pushing if the stack is full.
 */
static void ifl_push(InFlight *f, const char *p) {
    if (f->count >= f->capacity) {
        diag_emit(DIAG_ERROR, E9010, 0, 0, 0, "compiler limit exceeded: too many imports in flight", "fix", (const char *)NULL);
        return;
    }
    f->paths[f->count++] = p;
}
/* ifl_pop — remove the most recent entry from the in-flight stack. */
static void ifl_pop (InFlight *f)                { if (f->count > 0) f->count--; }

/* ── SymbolTable growth ───────────────────────────────────────────────── */

/*
 * st_push — append an ImportEntry to the SymbolTable.
 *
 * Grows the entries array by one slot via realloc and fills in the new
 * entry with the provided alias, dotted module path, optional version
 * string, and resolved flag.
 *
 * Parameters:
 *   st       — target SymbolTable (entries array may be reallocated).
 *   alias    — heap-allocated alias string (ownership transferred to st).
 *   path     — heap-allocated dotted module path (ownership transferred).
 *   version  — heap-allocated version string, or NULL (ownership transferred).
 *   resolved — 1 if the module was successfully located, 0 if not.
 *
 * Returns 0 on success, -1 on allocation failure.
 *
 * 135.3j (3): all five callers ignored the -1, so an import was silently
 * dropped (its later uses then failed with an unrelated E2xxx) and its three
 * strings leaked.  On failure st_push now frees them, reports E9010, and the
 * callers fold the -1 into resolve_imports' error result.
 */
static int st_push(SymbolTable *st, char *alias, char *path, char *version, int resolved) {
    ImportEntry *ne = (ImportEntry *)realloc(
        st->entries, (size_t)(st->count + 1) * sizeof(ImportEntry));
    if (!ne) {
        char msg[TKC_MAX_PATH + 96];
        snprintf(msg, sizeof msg,
                 "compiler limit exceeded: out of memory recording import '%s'",
                 path ? path : "?");
        diag_emit(DIAG_ERROR, E9010, 0, 0, 0, msg, (void *)0);
        free(alias); free(path); free(version);
        return -1;
    }
    st->entries = ne;
    ne[st->count].alias_name  = alias;
    ne[st->count].module_path = path;
    ne[st->count].version     = version;
    ne[st->count].resolved    = resolved;
    st->count++;
    return 0;
}

/*
 * validate_version — check that a version string conforms to the toke
 *                    versioning scheme: "major.minor" or "major.minor.patch".
 *
 * Each component must consist of one or more decimal digits (no leading
 * signs, no whitespace).  Examples of valid strings: "1.0", "2.3.17".
 * Examples of invalid strings: "", "1", "1.0.0.0", "v1.0".
 *
 * Returns 1 if the string is valid, 0 otherwise.
 */
static int validate_version(const char *v) {
    if (!v || !*v) return 0;
    int parts = 0, digits = 0;
    for (const char *p = v; ; p++) {
        if (*p >= '0' && *p <= '9') { digits++; }
        else if (*p == '.' || *p == '\0') {
            if (digits == 0) return 0;
            parts++; digits = 0;
            if (*p == '\0') break;
        } else { return 0; }
    }
    return (parts == 2 || parts == 3);
}

/*
 * version_major — extract the major (first) component of a version string.
 *
 * Parses decimal digits up to the first '.' or end-of-string.
 * Returns the integer value, or -1 if v is NULL or contains non-digit
 * characters before the first dot.  Used for major-version conflict
 * detection: two imports of the same module with different major
 * versions trigger E2037.
 */
static int version_major(const char *v) {
    if (!v) return -1;
    int maj = 0;
    for (const char *p = v; *p && *p != '.'; p++) {
        if (*p < '0' || *p > '9') return -1;
        maj = maj * 10 + (*p - '0');
    }
    return maj;
}

/* ── Module name normalisation ────────────────────────────────────────── */

/*
 * Known standard-library module names (all lowercase).
 * Used by normalise_module_path() to detect wrongly-cased segments.
 */
static const char * const s_known_modules[] = {
    "json", "str", "http", "file", "env", "log", "time", "process",
    "db", "crypto", "encrypt", "auth", "ws", "sse", "router", "template",
    "csv", "math", "llm", "tool", "chart", "html", "dashboard", "svg",
    "canvas", "image", "dataframe", "analytics", "ml", "toon", "yaml",
    "i18n", "encoding", "gpu", "net", "sys", "std", "fmt", "zip",
    "xlsx",   /* 135.4 */
    "pdf",    /* 135.3 */
    NULL
};

/*
 * std_module_exists (127.42) — does `tail` name a real standard-library
 * module?  `tail` is everything after "std." in an import path.
 *
 * A std.* module is real when EITHER
 *   1. it has a row in the native-glue registry (src/stdlib_deps.c) — this
 *      covers the glue-only modules that ship no interface file (io,
 *      collections, array, xml, soap, …); OR
 *   2. it ships a .tki interface file — either in the repo stdlib directory
 *      (located the same way as the .tki loader further down this file and in
 *      llvm.c: TKC_STDLIB_DIR points at src/stdlib, so ../../stdlib/<m>.tki is
 *      the repo-root stdlib dir) or in one of the user's -I search paths.
 *
 * Before this gate every `std.<anything>` import was accepted unconditionally
 * and the generic `tk_<mod>_<m>_w` call rule fabricated symbols for it, so a
 * typo (`std.bogus`) surfaced only as a link failure — or not at all under
 * `--check`.
 */
static int std_module_exists(const char *tail,
                             const char **sp_list, int sp_count) {
    if (!tail || !*tail) return 0;
    if (stdlib_module_registered(tail)) return 1;

    const char *env_dir = getenv("TKC_STDLIB_DIR");
    const char *base = env_dir ? env_dir : TKC_STDLIB_DIR;
    char tki_path[TKC_MAX_PATH * 2];
    snprintf(tki_path, sizeof tki_path, "%s/../../stdlib/%s.tki", base, tail);
    FILE *f = fopen(tki_path, "r");
    if (f) { fclose(f); return 1; }

    /* Also honour the user's -I search paths (a vendored or overridden
     * stdlib interface). */
    for (int i = 0; i < sp_count; i++)
        if (tki_exists(sp_list[i], tail)) return 1;

    return 0;
}

/*
 * is_known_module — return 1 if the lowercase form of seg (length slen)
 * matches one of the known stdlib module names.
 */
static int is_known_module(const char *seg, int slen) {
    char lower[128];
    if (slen <= 0 || slen >= (int)sizeof(lower)) return 0;
    for (int i = 0; i < slen; i++) lower[i] = (char)tolower((unsigned char)seg[i]);
    lower[slen] = '\0';
    for (int i = 0; s_known_modules[i] != NULL; i++) {
        if (strcmp(lower, s_known_modules[i]) == 0) return 1;
    }
    return 0;
}

/* 127.122 — this was `static int levenshtein(...)`. It is now the one
 * edit-distance routine in the compiler, exported through names.h so that
 * types.c's E4027 "did you mean" can reuse it rather than grow a second
 * implementation that would drift from this one. Case-insensitive, and
 * returns 99 for operands too long to score. */
int tk_edit_distance(const char *a, const char *b) {
    int la = (int)strlen(a);
    int lb = (int)strlen(b);
    if (la == 0) return lb;
    if (lb == 0) return la;
    int prev[128], curr[128];
    if (lb + 1 > (int)(sizeof(prev) / sizeof(prev[0]))) return 99;
    for (int j = 0; j <= lb; j++) prev[j] = j;
    for (int i = 1; i <= la; i++) {
        curr[0] = i;
        char ca = (char)tolower((unsigned char)a[i - 1]);
        for (int j = 1; j <= lb; j++) {
            char cb = (char)tolower((unsigned char)b[j - 1]);
            int cost = (ca == cb) ? 0 : 1;
            int del = prev[j] + 1;
            int ins = curr[j - 1] + 1;
            int sub = prev[j - 1] + cost;
            int mn = del < ins ? del : ins;
            curr[j] = mn < sub ? mn : sub;
        }
        for (int j = 0; j <= lb; j++) prev[j] = curr[j];
    }
    return prev[lb];
}

static const char *find_closest_module(const char *seg) {
    if (strlen(seg) < 3) return NULL;      /* two edits relate any two short names */
    const char *best = NULL;
    int best_dist = 3;
    for (int i = 0; s_known_modules[i] != NULL; i++) {
        int d = tk_edit_distance(seg, s_known_modules[i]);
        if (d < best_dist) {
            best_dist = d;
            best = s_known_modules[i];
        }
    }
    return best;
}

/*
 * normalise_module_path — lowercase each segment of a dotted module path
 * if the segment is a known stdlib module name written with wrong casing.
 *
 * Operates in-place on mpath (a mutable heap string).
 * Returns 1 if any change was made, 0 if the path was already correct.
 *
 * Only segments that match a known module name case-insensitively are
 * lowercased; arbitrary user-defined identifiers are left untouched.
 */
static int normalise_module_path(char *mpath) {
    int changed = 0;
    char *p = mpath;
    while (*p) {
        char *seg_start = p;
        while (*p && *p != '.') p++;
        int slen = (int)(p - seg_start);
        if (is_known_module(seg_start, slen)) {
            int already_lower = 1;
            for (int i = 0; i < slen; i++) {
                if (seg_start[i] != tolower((unsigned char)seg_start[i])) {
                    already_lower = 0; break;
                }
            }
            if (!already_lower) {
                for (int i = 0; i < slen; i++)
                    seg_start[i] = (char)tolower((unsigned char)seg_start[i]);
                changed = 1;
            }
        }
        if (*p == '.') p++;
    }
    return changed;
}

/* ── Public API ───────────────────────────────────────────────────────── */

/*
 * resolve_imports — walk the top-level AST and resolve every I= import.
 *
 * This is the first semantic pass after parsing.  It iterates over
 * every child of the root NODE_PROGRAM node, picks out NODE_IMPORT
 * nodes, and for each one:
 *
 *   1. Extracts the alias identifier (child[0], NODE_IDENT) and the
 *      dotted module path (child[1], NODE_MODULE_PATH).
 *   2. Optionally extracts a version string (child[2], NODE_STR_LIT)
 *      and validates its format via validate_version().
 *   3. Detects major-version conflicts: if the same module path has
 *      already been imported with a different major version, emits E2037.
 *   4. Short-circuits for standard-library modules ("std.*"): these are
 *      always marked resolved without any file lookup.
 *   5. Checks the InFlight stack for circular imports (E2031).
 *   6. Converts the dotted path to a filesystem path and probes for a
 *      .tki file — first with a versioned suffix, then without.
 *   7. If no .tki file is found, emits E2030 with a list of available
 *      modules in the search directory.
 *
 * Parameters:
 *   ast         — root NODE_PROGRAM from the parser.
 *   src         — the original source text.
 *   search_path — directory to search for .tki interface files.
 *   limits      — compiler limits (max imports in flight, max avail, etc.).
 *   out         — caller-supplied SymbolTable, initialised by this call.
 *
 * Returns 0 if all imports resolved, -1 on any failure.
 */
static NamesPkgHook s_pkg_hook = NULL;   /* 76.1.3c */
void names_set_pkg_hook(NamesPkgHook hook) { s_pkg_hook = hook; }

int resolve_imports(const Node *ast, const char *src,
                    const char **search_paths, int search_path_count,
                    const TkcLimits *limits,
                    SymbolTable *out) {
    if (!ast || !src || !limits || !out) return -1;
    out->entries = NULL; out->count = 0;
    out->search_path = (search_paths && search_path_count > 0) ? search_paths[0] : ".";

    int err = 0;

    /* 138.15 (loke T-56): the import cap, at --check.  Codegen's
     * prepass_imports refuses the (max_imports+1)th NODE_IMPORT with an E9010
     * that names neither the count, the limit nor how to raise it, and only
     * when a binary is built -- `--check` said nothing.  Counted here the
     * way prepass_imports counts (every NODE_IMPORT at program level), so the
     * two cannot disagree about whether a program is over. */
    {
        int nimp = 0;
        for (int i = 0; i < ast->child_count; i++)
            if (ast->children[i] && ast->children[i]->kind == NODE_IMPORT) nimp++;
        if (limits->max_imports >= 0 && nimp > limits->max_imports) {   /* 127.264: 0 is 0 */
            const Node *at = NULL;
            int k = 0;
            for (int i = 0; i < ast->child_count && !at; i++)
                if (ast->children[i] && ast->children[i]->kind == NODE_IMPORT
                    && ++k > limits->max_imports) at = ast->children[i];
            char msg[320], fix[160], exp[32], got[32];
            snprintf(msg, sizeof msg,
                     "compiler limit exceeded: this module has %d imports and "
                     "the limit is %d (max_imports)", nimp, limits->max_imports);
            snprintf(fix, sizeof fix,
                     "raise the limit: pass --max-imports=%d, or set "
                     "max_imports = %d in tkc.toml", nimp, nimp);
            snprintf(exp, sizeof exp, "%d", limits->max_imports);
            snprintf(got, sizeof got, "%d", nimp);
            diag_emit(DIAG_ERROR, E9010, at ? at->start : 0, at ? at->line : 0,
                      at ? at->col : 0, msg, "expected", exp, "got", got,
                      "fix", fix, (const char *)NULL);
            err = 1;
        }
    }

    InFlight inf;
    inf.count = 0;
    inf.capacity = limits->max_imports_in_flight;
    inf.paths = (const char **)malloc((size_t)inf.capacity * sizeof(const char *));
    if (!inf.paths) return -1;

    /* Build effective search path list: at least "." */
    static const char *dot_path[] = { "." };
    const char **sp_list = dot_path;
    int sp_count = 1;
    if (search_paths && search_path_count > 0) {
        sp_list = search_paths;
        sp_count = search_path_count;
    }

    for (int i = 0; i < ast->child_count; i++) {
        const Node *d = ast->children[i];
        if (!d || d->kind != NODE_IMPORT || d->child_count < 2) continue;

        const Node *an = d->children[0];  /* NODE_IDENT — alias       */
        const Node *pn = d->children[1];  /* NODE_MODULE_PATH         */

        char pbuf[TKC_MAX_PATH];
        if (!node_path_str(pn, src, pbuf, TKC_MAX_PATH)) { err = 1; continue; }

        char *alias = span_dup(src, an->tok_start, an->tok_len);
        char *mpath = strdup(pbuf);
        if (!alias || !mpath) { free(alias); free(mpath); err = 1; continue; }

        /* Normalise wrong-cased stdlib module names (Story 38.1.1).
         * If any segment of the dotted path is a known module name written
         * with wrong capitalisation (e.g. "Http", "STD"), lowercase it
         * in-place and emit a W2038 hint so the user can fix the source. */
        {
            char orig[TKC_MAX_PATH];
            strncpy(orig, mpath, TKC_MAX_PATH - 1); orig[TKC_MAX_PATH - 1] = '\0';
            if (normalise_module_path(mpath)) {
                char msg[TKC_MAX_PATH * 2 + 64];
                snprintf(msg, sizeof(msg),
                         "module name '%s' normalised to '%s'", orig, mpath);
                diag_emit(DIAG_WARNING, W2038, d->start, d->line, d->col,
                          msg, "fix",
                          "use all-lowercase module names in import paths",
                          (const char *)NULL);
            }
        }

        /* Extract optional version string (child[2] == NODE_STR_LIT) */
        char *ver = NULL;
        if (d->child_count >= 3 && d->children[2] &&
            d->children[2]->kind == NODE_STR_LIT) {
            const Node *vn = d->children[2];
            /* Token text includes quotes; strip them */
            int vstart = vn->tok_start + 1;
            int vlen   = vn->tok_len - 2;
            if (vlen > 0) {
                ver = span_dup(src, vstart, vlen);
                if (ver && !validate_version(ver)) {
                    char msg[256];
                    snprintf(msg, sizeof(msg),
                             "malformed version string \"%s\" in import", ver);
                    diag_emit(DIAG_ERROR, E2035, vn->start, vn->line, vn->col,
                              msg, "fix", (const char *)NULL);
                    err = 1;
                    free(ver); ver = NULL;
                }
            }
        }

        /* Version conflict detection: same module, different major version */
        if (ver) {
            int new_maj = version_major(ver);
            for (int j = 0; j < out->count; j++) {
                if (strcmp(out->entries[j].module_path, mpath) == 0 &&
                    out->entries[j].version != NULL) {
                    int old_maj = version_major(out->entries[j].version);
                    if (old_maj >= 0 && new_maj >= 0 && old_maj != new_maj) {
                        char msg[256];
                        snprintf(msg, sizeof(msg),
                                 "version conflict for module '%s': "
                                 "\"%s\" vs \"%s\"",
                                 mpath, out->entries[j].version, ver);
                        diag_emit(DIAG_ERROR, E2037, d->start, d->line, d->col,
                                  msg, "fix", (const char *)NULL);
                        err = 1;
                    }
                }
            }
        }

        /* std.* — resolved without a file lookup, but the module must exist
         * (127.42): gate on the native-glue registry + the .tki interfaces. */
        if (strncmp(mpath, "std.", 4) == 0 || strcmp(mpath, "std") == 0) {
            const char *tail = (mpath[3] == '.') ? mpath + 4 : NULL;
            /* 127.572 (ADR-0017 D7): std.task is withdrawn.  It resolves here
             * so that the checker reports the import and every use of the
             * alias in one run, each E2038 (types.c, withdrawn_*). */
            if (tail && !strcmp(tail, "task")) {
                if (st_push(out, alias, mpath, ver, 1) < 0) err = 1;
                continue;
            }
            if (!tail || std_module_exists(tail, sp_list, sp_count)) {
                if (st_push(out, alias, mpath, ver, 1) < 0) err = 1;
                continue;
            }
            char msg[TKC_MAX_PATH + 256];
            const char *near = find_closest_module(tail);
            /* 127.707: a similar name is a guess, so it is in the message and
             * never the `fix` (AGENTS.md section 6, as 127.642). */
            snprintf(msg, sizeof(msg), "standard-library module '%s' not found%s%s%s", mpath,
                     near ? "; the closest one is 'std." : "", near ? near : "", near ? "'" : "");
            diag_emit(DIAG_ERROR, E2030, d->start, d->line, d->col,
                      msg, "fix", (const char *)NULL);
            err = 1;
            (void)st_push(out, alias, mpath, ver, 0);   /* err already set */
            continue;
        }

        /* 76.1.3c: pkg.<name>[.<module>] goes past the package hook first:
         * the package must be locked, pinned and verified before its
         * interface is looked up. */
        if (s_pkg_hook && (strncmp(mpath, "pkg.", 4) == 0 || strcmp(mpath, "pkg") == 0)) {
            char pname[TKC_MAX_PATH];
            const char *pn0 = mpath[3] == '.' ? mpath + 4 : "";
            size_t pl = strcspn(pn0, ".");
            if (pl >= sizeof pname) pl = sizeof pname - 1;
            memcpy(pname, pn0, pl); pname[pl] = '\0';
            char pmsg[TKC_MAX_PATH + 512];
            pmsg[0] = '\0';
            int pcode = s_pkg_hook(pname, pmsg, (int)sizeof pmsg);
            if (pcode != 0) {
                diag_emit(DIAG_ERROR, pcode, d->start, d->line, d->col, pmsg,
                          "fix", (const char *)NULL);
                err = 1; (void)st_push(out, alias, mpath, ver, 0); continue;
            }
        }

        /* Circular import check */
        if (ifl_has(&inf, mpath)) {
            char msg[TKC_MAX_PATH + 80];
            snprintf(msg, sizeof(msg),
                     "circular import detected: '%s' is already being resolved", mpath);
            diag_emit(DIAG_ERROR, E2031, d->start, d->line, d->col, msg, "fix", (const char *)NULL);
            err = 1; (void)st_push(out, alias, mpath, ver, 0); continue;
        }

        /* File lookup — try versioned .tki first, then unversioned */
        char fpath[TKC_MAX_PATH];
        strncpy(fpath, mpath, TKC_MAX_PATH - 1); fpath[TKC_MAX_PATH - 1] = '\0';
        dots_to_slashes(fpath);

        ifl_push(&inf, mpath);

        int found = 0;
        for (int si = 0; si < sp_count && !found; si++) {
            const char *sp = sp_list[si];
            if (ver) {
                /* Try versioned path: module/path.1.2.tki */
                char vfpath[TKC_MAX_PATH * 2];
                snprintf(vfpath, sizeof(vfpath), "%s.%s", fpath, ver);
                if (tki_exists(sp, vfpath)) { found = 1; }
            }
            if (!found && tki_exists(sp, fpath)) { found = 1; }
        }

        if (found) {
            if (st_push(out, alias, mpath, ver, 1) < 0) err = 1;
        } else {
            char *avail = build_avail_list(sp_list[0], limits->max_avail_modules);
            char msg[TKC_MAX_PATH + 512];
            snprintf(msg, sizeof(msg),
                     "module '%s' not found; available: %s", mpath, avail ? avail : "");
            free(avail);
            /* 127.309: no `fix` for a user-module path.  Replacing a missing
             * user module with an edit-distance stdlib guess (`i=lib:lib` ->
             * 'std.log') is not deterministically correct (AGENTS §6); the
             * did-you-mean suggestion is offered only for `std.*` imports,
             * in the branch above. */
            diag_emit(DIAG_ERROR, E2030, d->start, d->line, d->col, msg, "fix", (const char *)NULL);
            err = 1; (void)st_push(out, alias, mpath, ver, 0);
        }

        ifl_pop(&inf);
    }
    free(inf.paths);

    /* 138.15 (loke T-25, T-54): the function-signature and struct-type caps,
     * at --check, counted by the one rule codegen also applies (tkc_caps.h):
     * imported .tki signatures and types count toward them. */
    if (!err && tkc_caps_check(ast, src, search_paths, search_path_count, limits) > 0)
        err = 1;
    return err ? -1 : 0;
}

/*
 * symtab_free — release all heap memory owned by a SymbolTable.
 *
 * Frees each entry's alias_name, module_path, and version strings, then
 * frees the entries array itself.  Does NOT free the SymbolTable struct
 * (it is typically stack-allocated by the caller).  After this call
 * st->entries is NULL and st->count is 0.
 */
void symtab_free(SymbolTable *st) {
    if (!st) return;
    for (int i = 0; i < st->count; i++) {
        free(st->entries[i].alias_name);
        free(st->entries[i].module_path);
        free(st->entries[i].version);
    }
    free(st->entries);
    st->entries = NULL; st->count = 0;
}

/* ── Name resolution ──────────────────────────────────────────────────── */

/* Maximum number of name-resolution errors to collect before stopping
 * further diagnostics.  The resolution pass still completes so that
 * downstream phases receive partial results.  Story 84.1.8. */
#define MAX_NAME_ERRORS 20
static int s_name_error_count = 0;

/*
 * push_scope — allocate a new Scope from the arena and link it to its
 *              parent scope, forming a chain for lexical scoping.
 *
 * The scope chain is walked upward by scope_lookup when resolving
 * identifier references: inner scopes shadow outer ones.  Scopes are
 * created for the module level, each function body, each statement
 * block (NODE_STMT_LIST), each match arm, and each loop.
 *
 * Parameters:
 *   arena  — memory arena for all name-resolution allocations.
 *   parent — enclosing scope, or NULL for the top-level module scope.
 *
 * Returns a pointer to the new Scope, or NULL on allocation failure.
 */
static Scope *push_scope(Arena *arena, Scope *parent) {
    Scope *s = (Scope *)arena_alloc(arena, (int)sizeof(Scope));
    if (!s) return NULL;
    s->head   = NULL;
    s->parent = parent;
    return s;
}

/*
 * scope_lookup — search the entire scope chain for a declaration.
 *
 * Starting from the innermost scope s, walks outward through parent
 * pointers until a Decl with a matching name and length is found.
 * Name comparison uses memcmp (the name pointer is NOT NUL-terminated
 * in all call sites; the length is authoritative).
 *
 * Returns the first matching Decl (innermost scope wins), or NULL if
 * the name is not declared anywhere in the chain.
 */
static Decl *scope_lookup(const Scope *s, const char *name, int len) {
    for (; s; s = s->parent) {
        for (Decl *d = s->head; d; d = d->next) {
            if (d->name_len == len && memcmp(d->name, name, (size_t)len) == 0)
                return d;
        }
    }
    return NULL;
}

/*
 * scope_lookup_local — search only the immediate (current) scope for a
 *                      declaration with the given name and length.
 *
 * Unlike scope_lookup this does NOT walk the parent chain.  It is used
 * by scope_insert to detect duplicate declarations within the same
 * scope (which triggers E3012).
 *
 * Returns the matching Decl, or NULL if no declaration with that name
 * exists in this specific scope.
 */
static Decl *scope_lookup_local(const Scope *s, const char *name, int len) {
    for (Decl *d = s->head; d; d = d->next) {
        if (d->name_len == len && memcmp(d->name, name, (size_t)len) == 0)
            return d;
    }
    return NULL;
}

/*
 * arena_intern — copy a string into the arena, appending a NUL terminator.
 *
 * This produces a stable, NUL-terminated copy of the name that can be
 * stored in Decl.name and will live as long as the arena.  The source
 * string need not be NUL-terminated; exactly len bytes are copied.
 *
 * Returns a pointer to the interned string, or NULL on arena exhaustion.
 */
static const char *arena_intern(Arena *arena, const char *s, int len) {
    char *p = (char *)arena_alloc(arena, len + 1);
    if (!p) return NULL;
    memcpy(p, s, (size_t)len);
    p[len] = '\0';
    return p;
}

/*
 * warn_enclosing_shadow (137.6) — a `let`/`let mut` that introduces a name
 * already bound in an ENCLOSING scope.
 *
 * Shadowing stays legal: story 75.1.7 chose Option A ("allow same-scope and
 * cross-scope shadowing") and the spec publishes `let x = x + 1;` as a valid
 * program.  75.1.7 also reserved the other half — "optional lint rule:
 * mixed-mut-shadow" — and this is it.  Legal is not the same as silent.
 *
 * What it catches is a mistake that reads exactly like the correct code: a
 * `let x = …` inside an `if` or a `lp` body does not assign to the outer x,
 * it declares a second one, and the outer value is unchanged when the block
 * ends.  The 137 migration found 52 of these across 18 files — a privacy
 * opt-out that was never honoured, four job-queue counters (`let i=i+1`)
 * that never advanced, a model registry that could never find a model — and
 * every one of them compiled.
 *
 * Deliberately NOT warned:
 *   - same-scope shadowing (`let p=x; let p=p+1;`), which is the spec's own
 *     published example and cannot be mistaken for an assignment: the two
 *     bindings are adjacent and visibly sequential;
 *   - shadowing a function, type, const or import name — a different
 *     question (E3012 already governs re-declaration) and not the mistake
 *     this rule is about.
 */
static void warn_enclosing_shadow(const Scope *scope, const char *src,
                                  const Node *bname)
{
    if (!scope || !scope->parent || !bname) return;
    const char *name = src + bname->tok_start;
    int len = bname->tok_len;
    if (len <= 0 || len > 200) return;
    /* Same-scope re-binding is the spec's example, not this warning. */
    if (scope_lookup_local(scope, name, len)) return;
    const Decl *outer = scope_lookup(scope->parent, name, len);
    if (!outer) return;
    if (outer->kind != DECL_LET && outer->kind != DECL_MUT &&
        outer->kind != DECL_PARAM && outer->kind != DECL_CLOSURE_PARAM)
        return;
    char nbuf[201];
    memcpy(nbuf, name, (size_t)len); nbuf[len] = '\0';
    char msg[320];
    snprintf(msg, sizeof msg,
             "this 'let' shadows a binding named '%s' in an enclosing scope; "
             "did you mean an assignment to a 'mut'?", nbuf);
    /* No `fix`: the repair depends on which one was meant.  AGENTS.md 3.1 —
     * a confidently wrong fix is worse than none, and both readings
     * ("`%s=…`" and "rename this binding") are real programs. */
    diag_emit(DIAG_WARNING, W3013, bname->start, bname->line, bname->col,
              msg, "got", nbuf, (const char *)NULL);
}

/*
 * scope_insert — declare a new identifier in the current scope.
 *
 * First checks for a duplicate in the same scope via scope_lookup_local;
 * if the name is already declared, emits E3012 ("identifier already
 * declared in this scope") and returns -1.  Otherwise allocates a Decl
 * from the arena, interns the name, and prepends it to the scope's
 * linked list (s->head).
 *
 * Parameters:
 *   s          — the scope to insert into.
 *   arena      — memory arena for the Decl and interned name.
 *   src        — full source buffer.
 *   tok_start  — byte offset of the token (used for diagnostic location).
 *   tok_len    — length of the token (currently unused, reserved).
 *   name_start — byte offset in src where the identifier text begins.
 *   name_len   — length of the identifier text.
 *   kind       — the DeclKind (DECL_FUNC, DECL_LET, DECL_PARAM, etc.).
 *   def_node   — the AST node that defines this declaration (for later
 *                passes that may need to inspect the definition).
 *   node_line  — source line number for diagnostics.
 *   node_col   — source column number for diagnostics.
 *
 * Returns 0 on success, -1 on duplicate or allocation failure.
 */
/*
 * 127.285 — the import table of the module being resolved, so E3012 can say
 * WHICH import a clashing declaration collides with.  Set by resolve_names.
 */
static const SymbolTable *s_symtab = NULL;

/*
 * 127.285 — E3012 text for a function, type or constant whose name is an
 * import alias (`i=json:std.json;` then `t=$json{..}`) or a sub-namespace an
 * imported module registers (`row` with std.db).  The bare "already declared
 * in this scope" named no earlier declaration the reader could find: the
 * alias is not a `t=`/`f=` line.  This states the rule as implemented today
 * (import aliases, sub-namespaces, types, functions and constants share the
 * module scope); it changes no program's verdict.  No `fix`: renaming the
 * declaration and renaming the alias are both right, depending on intent.
 */
static void import_alias_clash_msg(char *msg, size_t cap, const char *name,
                                   DeclKind kind) {
    const char *what = kind == DECL_TYPE  ? "type"
                     : kind == DECL_FUNC  ? "function"
                     : kind == DECL_CONST ? "constant"
                     :                      "declaration";
    const char *mod = NULL;
    if (s_symtab)
        for (int i = 0; i < s_symtab->count; i++) {
            const ImportEntry *ie = &s_symtab->entries[i];
            if (ie->resolved && ie->alias_name && strcmp(ie->alias_name, name) == 0) {
                mod = ie->module_path;
                break;
            }
        }
    if (mod)
        snprintf(msg, cap,
                 "%s '%s' clashes with the import alias '%s' (i=%s:%s): import "
                 "aliases share the module scope with types, functions and "
                 "constants; rename the %s or the alias",
                 what, name, name, name, mod, what);
    else
        snprintf(msg, cap,
                 "%s '%s' clashes with '%s', a sub-namespace of an imported "
                 "module: sub-namespaces share the module scope with types, "
                 "functions and constants; rename the %s",
                 what, name, name, what);
}

static int scope_insert(Scope *s, Arena *arena, const char *src,
                        int tok_start, int tok_len __attribute__((unused)), int name_start, int name_len,
                        DeclKind kind, const Node *def_node,
                        int node_line, int node_col) {
    Decl *existing = scope_lookup_local(s, src + name_start, name_len);
    if (existing) {
        /* let/mut re-declarations shadow the previous binding in the same
         * scope — this is standard behaviour (cf. Rust, JS let).  Other
         * kinds (func, type, const, param, import) still produce E3012. */
        if (kind == DECL_LET || kind == DECL_MUT) {
            existing->kind     = kind;
            existing->def_node = def_node;
            return 0;  /* silently replace */
        }
        /* A user declaration may shadow a seeded predefined identifier
         * ($ok/$err/$none/true/false/...): the seeds exist precisely so they
         * can be shadowed by user names (see seed_predefined below). Replace
         * the predefined seed rather than emitting a spurious E3012. */
        if (existing->kind == DECL_PREDEFINED) {
            existing->kind     = kind;
            existing->def_node = def_node;
            return 0;
        }
        /* Multi-error recovery (story 84.1.8): emit diagnostic but skip
         * the duplicate and continue resolution instead of aborting. */
        s_name_error_count++;
        if (s_name_error_count <= MAX_NAME_ERRORS) {
            char msg[256];
            int mlen = name_len < 200 ? name_len : 200;
            char nbuf[201];
            memcpy(nbuf, src + name_start, (size_t)mlen);
            nbuf[mlen] = '\0';
            if (existing->kind == DECL_IMPORT_ALIAS)
                import_alias_clash_msg(msg, sizeof msg, nbuf, kind);
            else
                snprintf(msg, sizeof(msg),
                         "identifier '%s' is already declared in this scope", nbuf);
            diag_emit(DIAG_ERROR, E3012, tok_start, node_line, node_col, msg,
                      "fix", (const char *)NULL);
        }
        return -1;
    }
    Decl *d = (Decl *)arena_alloc(arena, (int)sizeof(Decl));
    if (!d) return -1;
    d->name     = arena_intern(arena, src + name_start, name_len);
    d->name_len = name_len;
    d->kind     = kind;
    d->def_node = def_node;
    d->next     = s->head;
    s->head     = d;
    return 0;
}

/*
 * seed_predefined — insert a built-in identifier into the module scope.
 *
 * Predefined identifiers (true, false, bool, i64, u64, f64, str, void)
 * are always available without any import or declaration.  They are
 * seeded into the module scope before any user declarations are
 * registered, so they can be shadowed by user-defined names (the scope
 * chain lookup returns the innermost match first).
 *
 * The Decl is allocated from the arena with kind = DECL_PREDEFINED and
 * def_node = NULL (no corresponding AST node).
 *
 * Parameters:
 *   s     — the module-level scope.
 *   arena — memory arena.
 *   name  — the predefined identifier as a C string literal.
 */

/* 136.1: parameter cap for a .tki func record. Generously above
 * TKC_MAX_PARAMS (16) so a declaration the compiler would reject anyway is
 * still read in full rather than silently truncated into a false arity. */
#define TKC_MAX_TKI_PARAMS 64

/* ── Imported .tki export recording (story 127.66) ─────────────────────
 *
 * Registering an imported type name as a predefined identifier is enough to
 * make `$ookecfg` parse, but it tells the type checker nothing about the
 * type's shape.  resolve_type() then produced TY_UNKNOWN and the E4025
 * "struct has no field" check — which only runs on TY_STRUCT — was skipped
 * for every type that crossed a `.tki` boundary: `cfg.logaccess` type-checked
 * clean and codegen lowered the unknown field to slot 0.  The helpers below
 * lift the `"kind":"type"` field lists and the `"kind":"func"` return types
 * out of each imported .tki into the NameEnv, where types.c reads them.
 *
 * The .tki grammar is a small, machine-generated JSON subset (no escapes in
 * names or type spellings, no nested objects inside a field entry), so a
 * brace-matched scan over the "exports" array is sufficient and keeps the
 * compiler frontend free of a JSON dependency (AGENTS.md §6).
 * ──────────────────────────────────────────────────────────────────────── */

/* tki_scan_value / tki_obj_key / tki_str_value moved to tki_scan.h (127.134a)
 * so every .tki scanner in the compiler shares one definition. */

static void nameenv_add_itype(NameEnv *env, Arena *arena,
                              const ImportedType *it) {
    if (!env || !it) return;
    /* First declaration wins: a module imported twice must not be recorded
     * twice, and a locally declared `t=` type is resolved before this table
     * is consulted at all. */
    for (int i = 0; i < env->itype_count; i++)
        if (env->itypes[i].name && strcmp(env->itypes[i].name, it->name) == 0)
            return;
    if (env->itype_count >= env->itype_cap) {
        int nc = env->itype_cap == 0 ? 16 : env->itype_cap * 2;
        ImportedType *na = (ImportedType *)arena_alloc(
            arena, (size_t)nc * sizeof(ImportedType));
        if (!na) return;
        if (env->itypes && env->itype_count > 0)
            memcpy(na, env->itypes,
                   (size_t)env->itype_count * sizeof(ImportedType));
        env->itypes = na;
        env->itype_cap = nc;
    }
    env->itypes[env->itype_count++] = *it;
}

static void nameenv_add_ifunc(NameEnv *env, Arena *arena, const char *alias,
                              const char *fn, const char *ret,
                              const char *okret,
                              const char **ptypes, int pcount) {
    if (!env || !alias || !fn || !ret) return;
    if (env->ifunc_count >= env->ifunc_cap) {
        int nc = env->ifunc_cap == 0 ? 32 : env->ifunc_cap * 2;
        ImportedFunc *na = (ImportedFunc *)arena_alloc(
            arena, (size_t)nc * sizeof(ImportedFunc));
        if (!na) return;
        if (env->ifuncs && env->ifunc_count > 0)
            memcpy(na, env->ifuncs,
                   (size_t)env->ifunc_count * sizeof(ImportedFunc));
        env->ifuncs = na;
        env->ifunc_cap = nc;
    }
    env->ifuncs[env->ifunc_count].alias = arena_intern(arena, alias,
                                                       (int)strlen(alias));
    env->ifuncs[env->ifunc_count].fn    = arena_intern(arena, fn,
                                                       (int)strlen(fn));
    env->ifuncs[env->ifunc_count].ret   = arena_intern(arena, ret,
                                                       (int)strlen(ret));
    env->ifuncs[env->ifunc_count].okret = (okret && okret[0])
        ? arena_intern(arena, okret, (int)strlen(okret)) : NULL;
    /* 136.1: the call spelling is the export name past its last '.', because
     * a handwritten stdlib interface namespaces its exports ("infer.load",
     * "row.str") while ir.c's generated ones do not. */
    {
        const char *dot = strrchr(fn, '.');
        const char *mem = dot ? dot + 1 : fn;
        env->ifuncs[env->ifunc_count].member =
            arena_intern(arena, mem, (int)strlen(mem));
    }
    env->ifuncs[env->ifunc_count].param_types = ptypes;
    env->ifuncs[env->ifunc_count].param_count = ptypes ? pcount : 0;
    env->ifuncs[env->ifunc_count].abi_ret = 0;
    env->ifuncs[env->ifunc_count].internal = 0;
    env->ifuncs[env->ifunc_count].errty = NULL;
    env->ifunc_count++;
}

/*
 * tki_record_exports — walk one .tki buffer's "exports" array and record
 * every type layout and function return type into the NameEnv.
 *
 * `alias` is the name the module was imported under, so `alias.fn` can be
 * resolved later; it may be NULL for a sub-namespace scan.
 */
static void tki_record_exports(NameEnv *env, Arena *arena, const char *alias,
                               const char *buf) {
    if (!env || !buf) return;
    const char *bufend = buf + strlen(buf);
    const char *ex = strstr(buf, "\"exports\"");
    if (!ex) return;
    /* 127.226: the std interfaces are hand-written and drifted; the checker
     * adopts compound field types only from a generated user interface. */
    int is_std = 0;
    {
        char mod[128] = {0};
        const char *top = strchr(buf, '{');
        if (top && tki_str_value(tki_obj_key(top, bufend, "module"), bufend,
                                 mod, (int)sizeof mod)
            && strncmp(mod, "std.", 4) == 0) is_std = 1;
    }
    const char *arr = (const char *)memchr(ex, '[', (size_t)(bufend - ex));
    if (!arr) return;
    const char *p = arr + 1;
    while (p < bufend) {
        while (p < bufend && (*p == ' ' || *p == '\t' || *p == '\n' ||
                              *p == '\r' || *p == ',')) p++;
        if (p >= bufend || *p == ']') return;
        if (*p != '{') return;
        const char *rec = p;
        const char *end = tki_scan_value(rec, bufend);
        if (!end) return;
        p = end;

        char kind[32] = {0};
        if (!tki_str_value(tki_obj_key(rec, end, "kind"), end,
                           kind, (int)sizeof kind))
            continue;
        char name[128] = {0};
        if (!tki_str_value(tki_obj_key(rec, end, "name"), end,
                           name, (int)sizeof name))
            continue;

        if (strcmp(kind, "func") == 0) {
            char ret[128] = {0};
            /* A `T!E` return is spelled as a separate "error" key alongside
             * "return" (ir.c), NOT as `T!E` in the return string. Such a call
             * yields an error union, not a T, so it must stay untyped here —
             * adopting T would put a record struct in `mt` scrutinee position
             * and trip the E4010 variant-exhaustiveness check.  136.1: the
             * record is still *recorded*, with an empty return spelling, so
             * its arity is checkable; imported_func_ret() reports nothing for
             * it exactly as before. */
            if (!alias) continue;
            char okret[128] = {0};
            if (!tki_obj_key(rec, end, "error"))
                (void)tki_str_value(tki_obj_key(rec, end, "return"), end,
                                    ret, (int)sizeof ret);
            else   /* 127.180: kept apart, for an `mt` ok-arm payload only */
                (void)tki_str_value(tki_obj_key(rec, end, "return"), end,
                                    okret, (int)sizeof okret);
            /* 136.1: lift the declared parameter list. A record with no
             * "params" key leaves param_types NULL — arity unknown, and the
             * call is not checked; an empty list is a real zero-arity
             * declaration and gets a (never-read) one-slot array so it is
             * still distinguishable from "not declared". */
            const char **ptypes = NULL;
            int pcount = 0;
            const char *pa = tki_obj_key(rec, end, "params");
            if (pa && pa < end && *pa == '[') {
                const char *pe = tki_scan_value(pa, end);
                if (pe) {
                    const char *pbuf[TKC_MAX_TKI_PARAMS];
                    const char *pp = pa + 1;
                    while (pp < pe && pcount < TKC_MAX_TKI_PARAMS) {
                        while (pp < pe && (*pp == ' ' || *pp == '\t' ||
                                           *pp == '\n' || *pp == '\r' ||
                                           *pp == ',')) pp++;
                        if (pp >= pe || *pp != '"') break;
                        char pt[128] = {0};
                        if (!tki_str_value(pp, pe, pt, (int)sizeof pt)) break;
                        pbuf[pcount++] = arena_intern(arena, pt,
                                                      (int)strlen(pt));
                        const char *next = tki_scan_value(pp, pe);
                        if (!next) break;
                        pp = next;
                    }
                    int slots = pcount > 0 ? pcount : 1;
                    const char **pa_arr = (const char **)arena_alloc(
                        arena, (size_t)slots * sizeof(const char *));
                    if (pa_arr) {
                        if (pcount > 0)
                            memcpy(pa_arr, pbuf,
                                   (size_t)pcount * sizeof(const char *));
                        else
                            pa_arr[0] = NULL;
                        ptypes = pa_arr;
                    }
                }
            }
            int before = env->ifunc_count;
            nameenv_add_ifunc(env, arena, alias, name, ret, okret, ptypes, pcount);
            {   /* 127.202: a generated ABI record's return is a placeholder */
                char gen[16] = {0};
                if (env->ifunc_count > before
                    && tki_str_value(tki_obj_key(rec, end, "gen"), end,
                                     gen, (int)sizeof gen)
                    && strcmp(gen, "abi") == 0)
                    env->ifuncs[env->ifunc_count - 1].abi_ret = 1;
            }
            {   /* 127.225: the error type of a `T!E` export */
                char ety[128] = {0};
                if (env->ifunc_count > before
                    && tki_str_value(tki_obj_key(rec, end, "error"), end,
                                     ety, (int)sizeof ety) && ety[0])
                    env->ifuncs[env->ifunc_count - 1].errty =
                        arena_intern(arena, ety, (int)strlen(ety));
            }
            {   /* 127.220 item 7: `"internal": true` (a bare JSON literal) */
                const char *iv = tki_obj_key(rec, end, "internal");
                if (env->ifunc_count > before && iv && end - iv >= 4
                    && memcmp(iv, "true", 4) == 0)
                    env->ifuncs[env->ifunc_count - 1].internal = 1;
            }
            continue;
        }
        if (strcmp(kind, "type") != 0) continue;

        ImportedType it;
        it.name        = arena_intern(arena, name, (int)strlen(name));
        it.is_sum      = 0;
        it.is_std      = is_std;
        it.is_opaque   = 0;
        it.field_count = 0;
        it.field_names = NULL;
        it.field_types = NULL;
        it.via_module  = NULL;
        {
            const char *sv = tki_obj_key(rec, end, "is_sum");
            if (sv && sv < end && strncmp(sv, "true", 4) == 0) it.is_sum = 1;
        }
        {   /* 138.65: `"opaque": true` (a bare JSON literal) */
            const char *ov = tki_obj_key(rec, end, "opaque");
            it.is_opaque = (ov && end - ov >= 4 && memcmp(ov, "true", 4) == 0);
        }

        const char *fa = tki_obj_key(rec, end, "fields");
        if (fa && fa < end && *fa == '[') {
            const char *fe = tki_scan_value(fa, end);
            if (fe) {
                /* 127.205: sized to the record, not capped at 64 — a wider
                 * imported struct lost its high fields exactly as a local
                 * one did in types.c.  Every field record is a `{`, so
                 * counting the top-level objects bounds the count. */
                int fcap = 0;
                {
                    const char *q = fa + 1;
                    while (q < fe) {
                        while (q < fe && *q != '{') q++;
                        if (q >= fe) break;
                        const char *qe = tki_scan_value(q, fe);
                        if (!qe) break;
                        fcap++;
                        q = qe;
                    }
                }
                const char **names_buf = fcap > 0 ? (const char **)arena_alloc(
                    arena, (size_t)fcap * sizeof(const char *)) : NULL;
                const char **types_buf = fcap > 0 ? (const char **)arena_alloc(
                    arena, (size_t)fcap * sizeof(const char *)) : NULL;
                int fc = 0;
                const char *fp = fa + 1;
                while (names_buf && types_buf && fp < fe && fc < fcap) {
                    while (fp < fe && (*fp == ' ' || *fp == '\t' ||
                                       *fp == '\n' || *fp == '\r' ||
                                       *fp == ',')) fp++;
                    if (fp >= fe || *fp != '{') break;
                    const char *fend = tki_scan_value(fp, fe);
                    if (!fend) break;
                    char fn[128] = {0}, ft[128] = {0};
                    if (tki_str_value(tki_obj_key(fp, fend, "name"),
                                      fend, fn, (int)sizeof fn)) {
                        /* A sum-type variant is spelled `$red` in the .tki;
                         * the parser adds the `$`, so store the bare name. */
                        const char *bare = (fn[0] == '$') ? fn + 1 : fn;
                        if (!tki_str_value(tki_obj_key(fp, fend, "type"),
                                           fend, ft, (int)sizeof ft))
                            ft[0] = '\0';
                        names_buf[fc] = arena_intern(arena, bare,
                                                     (int)strlen(bare));
                        types_buf[fc] = arena_intern(arena, ft,
                                                     (int)strlen(ft));
                        fc++;
                    }
                    fp = fend;
                }
                if (fc > 0) {
                    it.field_names = names_buf;
                    it.field_types = types_buf;
                    it.field_count = fc;
                }
            }
        }
        nameenv_add_itype(env, arena, &it);
    }
}

const ImportedType *imported_type_lookup(const NameEnv *env, const char *name) {
    if (!env || !name) return NULL;
    for (int i = 0; i < env->itype_count; i++)
        if (env->itypes[i].name && strcmp(env->itypes[i].name, name) == 0)
            return &env->itypes[i];
    return NULL;
}

const ImportedType *interface_type_lookup(const NameEnv *env, const char *name) {
    const ImportedType *it = imported_type_lookup(env, name);
    if (it || !env || !name) return it;
    for (int i = 0; i < env->dtype_count; i++)
        if (env->dtypes[i].name && strcmp(env->dtypes[i].name, name) == 0)
            return &env->dtypes[i];
    return NULL;
}

/* The whole of an open interface file, closed and NUL-terminated, or NULL. */
static char *read_tki(FILE *f, long max) {
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = (sz > 0 && sz <= max) ? (char *)malloc((size_t)sz + 1) : NULL;
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    return buf;
}

/* std.<tail>'s interface -- TKC_STDLIB_DIR points at src/stdlib, so the
 * repo-root stdlib directory is ../../stdlib from it (as in llvm.c). */
static char *read_std_tki(const char *tail) {
    const char *env_dir = getenv("TKC_STDLIB_DIR");
    const char *base = env_dir ? env_dir : TKC_STDLIB_DIR;
    char path[TKC_MAX_PATH * 2];
    snprintf(path, sizeof path, "%s/../../stdlib/%s.tki", base, tail);
    return read_tki(fopen(path, "r"), 1000000);
}

/* The interface of an import found by its module path, dotted then with '/'
 * for '.', in the current directory and then the -I directories. */
static char *read_import_tki(const ImportEntry *ie,
                             const char **search_paths, int search_path_count) {
    char tki_rel[256], tki_slash[256];
    snprintf(tki_rel, sizeof tki_rel, "%.250s.tki", ie->module_path);
    snprintf(tki_slash, sizeof tki_slash, "%.250s", ie->module_path);
    for (char *p = tki_slash; *p; p++) if (*p == '.') *p = '/';
    memcpy(tki_slash + strlen(tki_slash), ".tki", 5);
    FILE *tf = fopen(tki_rel, "r");
    if (!tf) tf = fopen(tki_slash, "r");
    for (int si = 0; si < search_path_count && !tf; si++) {
        char sp_try[512];
        snprintf(sp_try, sizeof sp_try, "%s/%s", search_paths[si], tki_rel);
        tf = fopen(sp_try, "r");
        if (!tf) {
            snprintf(sp_try, sizeof sp_try, "%s/%s", search_paths[si], tki_slash);
            tf = fopen(sp_try, "r");
        }
    }
    return read_tki(tf, 64 * 1024);
}

/* The spellings `$name` and `name` give a built-in type (types.c resolve_type). */
static int names_a_builtin_type(const char *nm, int len) {
    static const char *const k_bt[] = {
        "str", "i64", "i32", "i16", "i8", "u64", "u32", "u16", "u8", "f64", "f32",
        "bool", "byte", "void", NULL
    };
    for (int i = 0; k_bt[i]; i++)
        if ((int)strlen(k_bt[i]) == len && memcmp(k_bt[i], nm, (size_t)len) == 0) return 1;
    return 0;
}

/*
 * settle_type_identity (127.714) -- before any interface is recorded, tell
 * the type table (typeid.h) every type name in reach and its module: the
 * program's own `t=` declarations, its imports', and those of the std modules
 * its std imports name (127.636).  Every reader of an interface then sees a
 * type two modules declare under two spellings.
 */
static void settle_type_identity(const Node *ast, const char *src,
                                 const SymbolTable *symtab,
                                 const char **search_paths, int search_path_count) {
    tid_begin();
    for (int i = 0; i < ast->child_count; i++) {
        const Node *d = ast->children[i];
        if (d && d->kind == NODE_TYPE_DECL && d->child_count > 0 && d->children[0])
            tid_declare_local(src + d->children[0]->tok_start, d->children[0]->tok_len);
    }
    TkiStdMods mods; mods.n = 0; mods.overflow = 0;
    for (int i = 0; i < symtab->count; i++) {
        const ImportEntry *ie = &symtab->entries[i];
        if (!ie->resolved) continue;
        char *buf = NULL;
        if (strncmp(ie->module_path, "std.", 4) == 0) {
            const char *tail = strrchr(ie->module_path, '.') + 1;
            buf = read_std_tki(ie->module_path + 4);
            (void)tki_std_mods_add(&mods, tail);
        }
        if (!buf) buf = read_import_tki(ie, search_paths, search_path_count);
        tid_add_interface(ie->alias_name, ie->module_path, buf);
        free(buf);
    }
    for (int i = 0; i < mods.n; i++) {   /* the list grows as it is walked */
        char *buf = read_std_tki(mods.v[i]);
        if (!buf) continue;
        tki_std_mods_add_imports(&mods, buf);
        char full[80]; snprintf(full, sizeof full, "std.%s", mods.v[i]);
        tid_add_interface(NULL, full, buf);
        free(buf);
    }
    tid_settle();
}

/*
 * record_interface_types (127.631) -- the type layouts of every std module
 * reached from the program's std imports through their interfaces' own
 * "imports", into env->dtypes.  std.llmtool's error is `llm.llmerr`: codegen
 * registers its layout (127.636, register_tki_struct_types), while the checker
 * did not know the type unless the program also imported std.llm, and passed a
 * `!` that re-raised it with no payload.  Same walk, same order.
 */
static void record_interface_types(NameEnv *env, Arena *arena,
                                   const SymbolTable *symtab) {
    TkiStdMods mods; mods.n = 0; mods.overflow = 0;
    for (int i = 0; i < symtab->count; i++) {
        const ImportEntry *ie = &symtab->entries[i];
        if (!ie->resolved || strncmp(ie->module_path, "std.", 4) != 0) continue;
        const char *tail = strrchr(ie->module_path, '.');
        (void)tki_std_mods_add(&mods, tail + 1);
    }
    const int direct = mods.n;
    NameEnv via; memset(&via, 0, sizeof via);
    for (int i = 0; i < mods.n; i++) {   /* the list grows as it is walked */
        char *buf = read_std_tki(mods.v[i]);
        if (!buf) continue;
        tki_std_mods_add_imports(&mods, buf);   /* overflow: E9010, llvm.c */
        if (i >= direct) {
            const int from = via.itype_count;
            char full[80]; snprintf(full, sizeof full, "std.%s", mods.v[i]);
            (void)tid_rewrite_buf(full, &buf);   /* 127.714 */
            tki_record_exports(&via, arena, NULL, buf);
            for (int k = from; k < via.itype_count; k++)
                via.itypes[k].via_module = arena_intern(arena, full,
                                                        (int)strlen(full));
        }
        free(buf);
    }
    env->dtypes = via.itypes;
    env->dtype_count = via.itype_count;
}

const char *imported_func_ret(const NameEnv *env, const char *alias,
                              const char *fn) {
    if (!env || !alias || !fn) return NULL;
    /*
     * 136.36: match the CALL spelling, not only the export spelling.
     *
     * `fn` is the export name exactly as the .tki writes it.  A handwritten
     * stdlib interface namespaces it ("time.toparts"); a generated one does
     * not ("cfgdefault").  Every caller passes what the source writes —
     * `tm.toparts(0)` passes "toparts" — so for the whole stdlib this loop
     * matched nothing and the call's declared record return was dropped on
     * the floor.  `let p = tm.toparts(0); p.yearr` therefore type-checked
     * clean and codegen lowered the unknown field to slot 0.
     *
     * This is 127.80's defect one more time: the authoritative answer is in
     * the interface file, and the lookup key is a spelling somebody has to
     * keep in sync.  136.1 already computes `member` (fn past its last '.'),
     * which IS the call spelling; key on it, with the exact `fn` preferred so
     * a generated bare export still wins its own name.
     */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < env->ifunc_count; i++) {
            const char *key = pass == 0 ? env->ifuncs[i].fn : env->ifuncs[i].member;
            if (!env->ifuncs[i].alias || !key) continue;
            if (strcmp(env->ifuncs[i].alias, alias) != 0) continue;
            if (strcmp(key, fn) != 0) continue;
            /* 136.1 records error-returning exports too, with an empty return
             * spelling. Keep reporting *nothing* for those: 127.66 left them
             * unadopted on purpose (a T!E is not a T). */
            const char *r = env->ifuncs[i].ret;
            return (r && r[0]) ? r : NULL;
        }
    return NULL;
}

const ImportedFunc *imported_func_lookup(const NameEnv *env, const char *alias,
                                         const char *member) {
    if (!env || !alias || !member) return NULL;
    for (int i = 0; i < env->ifunc_count; i++)
        if (env->ifuncs[i].alias && env->ifuncs[i].member &&
            strcmp(env->ifuncs[i].alias, alias) == 0 &&
            strcmp(env->ifuncs[i].member, member) == 0)
            return &env->ifuncs[i];
    return NULL;
}

int imported_alias_has_funcs(const NameEnv *env, const char *alias) {
    if (!env || !alias) return 0;
    for (int i = 0; i < env->ifunc_count; i++)
        if (env->ifuncs[i].alias && strcmp(env->ifuncs[i].alias, alias) == 0)
            return 1;
    return 0;
}

static void seed_predefined(Scope *s, Arena *arena, const char *name) {
    int len = (int)strlen(name);
    Decl *d = (Decl *)arena_alloc(arena, (int)sizeof(Decl));
    if (!d) return;
    d->name     = arena_intern(arena, name, len);
    d->name_len = len;
    d->kind     = DECL_PREDEFINED;
    d->def_node = NULL;
    d->next     = s->head;
    s->head     = d;
}

/* File-static pointer to the NameEnv being built.  Set at the start of
 * resolve_names() and used by resolve_closure() for capture analysis
 * without threading NameEnv through every resolve_node signature.
 * Safe: the compiler is single-threaded. */
static NameEnv *s_name_env = NULL;

/* Forward declaration — resolve_node and resolve_func are mutually
 * recursive (resolve_node dispatches to resolve_func for NODE_FUNC_DECL,
 * and resolve_func calls resolve_node for sub-expressions). */
static int resolve_node(const Node *node, const char *src,
                        Scope *scope, Arena *arena, int *had_error);

/*
 * foreign_keyword_note — how toke writes what a keyword of another language
 * (Python, Go, JS, Rust, C) stands for, or NULL when `name` is none.
 * Story 84.1.11.  127.707: E3011 says it in the message; it was the `fix`,
 * and "use <expr; for return" is advice, not text to apply.
 */
static const char *foreign_keyword_note(const char *name) {
    static const char *const note[][2] = {
        { "def",      "a function is f=name(a:i64):i64{..};" },
        { "func",     "a function is f=name(a:i64):i64{..};" },
        { "function", "a function is f=name(a:i64):i64{..};" },
        { "fn",       "a function is f=name(a:i64):i64{..};" },
        { "return",   "a function returns with <expr;" },
        { "printf",   "std.io prints, with io.println(..)" },
        { "console",  "std.io prints, with io.println(..)" },
        { "var",      "a variable is let x=mut.1; and one never reassigned let x=1;" },
        { "const",    "a constant is let x=1;" },
        { "null",     "0 stands for a null value" },
        { "None",     "0 stands for a null value" },
    };
    for (size_t i = 0; i < sizeof note / sizeof note[0]; i++)
        if (!strcmp(name, note[i][0])) return note[i][1];
    return NULL;
}

/*
 * resolve_ident — resolve an identifier reference against the scope chain.
 *
 * Looks up the identifier's name (extracted from the source via
 * tok_start / tok_len) in the scope chain.  If not found, emits E3011
 * ("identifier is not declared") and sets *had_error.  If the name
 * matches a known foreign keyword, the message gives the toke equivalent
 * (story 84.1.11).
 *
 * This is called for both NODE_IDENT and NODE_TYPE_IDENT nodes,
 * because toke treats type names and value names in the same namespace.
 *
 * Parameters:
 *   node      — the NODE_IDENT or NODE_TYPE_IDENT AST node.
 *   src       — full source buffer.
 *   scope     — the innermost scope at the point of reference.
 *   had_error — out-parameter; set to 1 if the identifier is unresolved.
 */
/*
 * 127.200 — which declarations E3011's message may point at.
 *
 * s_markers holds the error markers resolve_ident inserts for undeclared
 * names (DECL_PREDEFINED, no def_node — indistinguishable by kind from a
 * real predefined).  Suggestions are only computed while fewer than
 * MAX_NAME_ERRORS names have been reported, so no marker that could be a
 * candidate falls outside the array.
 *
 * A `$name` (NODE_TYPE_IDENT) names a type or a variant: a declared type, or
 * a seeded predefined (built-in and imported types, declared variants) other
 * than true/false and the ok/err/none tags.  A bare name is a
 * value: anything but a type, and of the predefineds only true/false —
 * built-in type names, variant tags and imported type names are not values
 * (137.4 / E4033).
 */
static const Decl *s_markers[MAX_NAME_ERRORS + 1];
static int s_marker_count = 0;

static int suggestion_fits(const Decl *d, int want_type) {
    for (int i = 0; i < s_marker_count; i++)
        if (s_markers[i] == d) return 0;
    int is_bool_lit = strcmp(d->name, "true") == 0 || strcmp(d->name, "false") == 0;
    if (want_type) {
        if (d->kind == DECL_TYPE) return 1;
        if (d->kind != DECL_PREDEFINED || is_bool_lit) return 0;
        /* the result/option tags are seeded values of no declared type */
        return strcmp(d->name, "ok") != 0 && strcmp(d->name, "err") != 0
            && strcmp(d->name, "none") != 0;
    }
    if (d->kind == DECL_TYPE) return 0;
    if (d->kind == DECL_PREDEFINED) return is_bool_lit;
    return 1;
}

/* 127.246 (1): 1 when `nm` can be written in the position being repaired:
 * no `_` (outside the default profile), and after a `$` sigil (a type or a
 * variant) no upper-case letter either -- `$FileErr` is E2002. */
static int name_spellable(const char *nm, int want_type) {
    for (const char *p = nm; *p; p++) {
        if (*p == '_') return 0;
        if (want_type && *p >= 'A' && *p <= 'Z') return 0;
    }
    return 1;
}

/*
 * 127.642 -- the declared name E3011's message may point at, or NULL.
 *
 * The same bounds as E4027's candidate (types.c tki_closest_member, 127.122):
 * both names at least four characters, edit distance 1 or 2, and strictly
 * closer than every other name in scope.  The old search took distance 3 at
 * any length, first of a tie, and `spawn` was offered 'main'.
 */
static const char *closest_name_in_scope(const Scope *scope, const char *nm,
                                         int want_type) {
    if (strlen(nm) < 4) return NULL;
    const char *best = NULL;
    int best_d = 3, tie = 0;
    for (const Scope *sc = scope; sc; sc = sc->parent)
        for (const Decl *d = sc->head; d; d = d->next) {
            if (!d->name || strlen(d->name) < 4) continue;
            /* 127.200: only a name of the kind the position needs;
             * 127.246 (1): only one that can be written there. */
            if (!suggestion_fits(d, want_type)) continue;
            if (!name_spellable(d->name, want_type)) continue;
            int dist = tk_edit_distance(nm, d->name);
            if (dist < best_d) { best_d = dist; best = d->name; tie = 0; }
            else if (best && dist == best_d && strcmp(best, d->name) != 0) tie = 1;
        }
    return tie ? NULL : best;
}

/*
 * 127.251 — the stdlib .tki type names that were renamed.  Forty upper-case
 * names were lower-cased (FileErr -> fileerr); seven whose lower-case
 * spelling is a module or a sub-namespace (or, for Duration, a time.*
 * function) took the `<module><noun>` form instead (owner decision
 * 2026-10-01 §2.5): Json -> jsonval, Row -> dbrow, Toon -> toonval,
 * Yaml -> yamlval, Vec -> vechandle, VecStore -> vecstorehandle,
 * Duration -> timeduration.  The lower-case rows are the `$json`/`$row`
 * spellings the module pages documented, which resolved to the module alias
 * (see resolve_ident) rather than to the type.
 *
 * An old spelling in a type position names exactly one type when its module
 * is imported: the renamed one.  So the fix is offered only when the new
 * name is in scope as a type -- when it is not, the module is not imported
 * and a rename alone would not compile.  The lower-case `$row` has no row
 * here: std.ml declares its own `row`, so `$row` beside std.db may mean
 * either, and a fix must be right in every case (AGENTS §6).
 */
static const struct { const char *old; const char *now; } k_renamed_types[] = {
    {"ArgsErr","argserr"}, {"AuthErr","autherr"}, {"BracketErr","bracketerr"},
    {"DbErr","dberr"}, {"DecryptResult","decryptresult"},
    {"Duration","timeduration"}, {"EncodingErr","encodingerr"},
    {"EnvErr","enverr"}, {"FileErr","fileerr"}, {"Handle","handle"},
    {"I18nErr","i18nerr"}, {"Json","jsonval"}, {"JsonErr","jsonerr"},
    {"JsonStream","jsonstream"}, {"JsonStreamErr","jsonstreamerr"},
    {"JsonToken","jsontoken"}, {"JsonWriter","jsonwriter"},
    {"JwtClaims","jwtclaims"}, {"Keypair","keypair"}, {"MdErr","mderr"},
    {"MdnsErr","mdnserr"}, {"ParseErr","parseerr"},
    {"ProcessErr","processerr"}, {"RegexErr","regexerr"}, {"Row","dbrow"},
    {"SearchResult","searchresult"}, {"SecureBuf","securebuf"},
    {"SliceErr","sliceerr"}, {"StrBuf","strbuf"}, {"TimeErr","timeerr"},
    {"TimeParts","timeparts"}, {"Toon","toonval"}, {"ToonErr","toonerr"},
    {"Vec","vechandle"}, {"VecCollection","veccollection"},
    {"VecEntry","vecentry"}, {"VecErr","vecerr"},
    {"VecStore","vecstorehandle"}, {"Yaml","yamlval"}, {"YamlErr","yamlerr"},
    {"duration","timeduration"}, {"json","jsonval"},
    {"toon","toonval"}, {"vec","vechandle"}, {"vecstore","vecstorehandle"},
    {"yaml","yamlval"},
};

/* "did you mean '$dberr'?" for an old spelling, or NULL.  `sigilled`: the
 * source already wrote the `$` (`$json`), so the fix names the bare type;
 * a bare upper-case `DbErr` needs the sigil (a bare lower-case name is not a
 * type reference). */
static const char *renamed_type_fix(const Scope *scope, const char *nm,
                                    int sigilled, char *buf, size_t cap) {
    for (size_t i = 0; i < sizeof k_renamed_types / sizeof k_renamed_types[0]; i++) {
        if (strcmp(nm, k_renamed_types[i].old) != 0) continue;
        const char *now = k_renamed_types[i].now;
        const Decl *d = scope_lookup(scope, now, (int)strlen(now));
        if (!d || (d->kind != DECL_TYPE && d->kind != DECL_PREDEFINED)) return NULL;
        snprintf(buf, cap, "did you mean '%s%s'?", sigilled ? "" : "$", now);
        return buf;
    }
    return NULL;
}

/* 1 when some declaration named `name` in the scope chain is not a module
 * alias -- a type, a declared variant, a value.  A `$name` resolves to it. */
static int name_has_non_alias_decl(const Scope *scope, const char *name, int len) {
    for (const Scope *sc = scope; sc; sc = sc->parent)
        for (const Decl *d = sc->head; d; d = d->next)
            if (d->name && d->name_len == len && memcmp(d->name, name, (size_t)len) == 0
                && d->kind != DECL_IMPORT_ALIAS)
                return 1;
    return 0;
}

/*
 * 127.292 — does a match-arm label name anything?
 *
 * The label (`$str:v`, `$fileerr:e`, `$notfound:m`, `$ok:v`) is not resolved
 * as a reference (see NODE_MATCH_ARM), and nothing else checked it, so a
 * label that named no type and no variant passed --check.  The old
 * upper-case spellings of the 127.251 types (`ProcessErr:e`, `Handle:h`,
 * `ParseErr:e`) are such labels now: beside `$i64:v` the match lowered
 * positionally and the label was never read; with no recognisable label at
 * all (`{Handle:h ..; ProcessErr:e ..}`) codegen died with E9005 on a
 * program --check had passed, and --migrate (127.197) took the program for
 * clean and declined to rewrite it.
 *
 * A label names something when it is: a result or option label (ok, err,
 * some, none, and the legacy Ok/Err codegen also reads); a primitive type;
 * a type or a variant in scope (local `t=` declarations, imported .tki
 * types and their `$` variants, both seeded into the module scope); a field
 * or variant of a type declared here (a variant spelled without its `$`);
 * or a field or variant of an imported .tki type (std sums such as
 * fileerr's notfound are not seeded as names).  Values -- functions, lets,
 * parameters, module aliases -- are not.  Deliberately wide: this rejects a
 * label that names NOTHING, not one that names the wrong thing.
 */
static int arm_label_names_something(const Scope *scope, const char *src,
                                     const char *name, int len) {
    static const char *const k_labels[] = {
        "ok", "err", "Ok", "Err", "some", "none",
        "str", "i64", "i32", "i16", "i8", "u64", "u32", "u16", "u8",
        "f64", "f32", "bool", "byte", "void", NULL
    };
    for (int i = 0; k_labels[i]; i++)
        if ((int)strlen(k_labels[i]) == len && memcmp(k_labels[i], name, (size_t)len) == 0)
            return 1;
    for (const Scope *sc = scope; sc; sc = sc->parent)
        for (const Decl *d = sc->head; d; d = d->next) {
            if (!d->name || d->name_len != len || memcmp(d->name, name, (size_t)len) != 0)
                continue;
            if (d->kind == DECL_TYPE || d->kind == DECL_PREDEFINED) return 1;
        }
    /* fields / variants of a type declared in this program */
    const Scope *ms = scope;
    while (ms && ms->parent) ms = ms->parent;
    for (const Decl *d = ms ? ms->head : NULL; d; d = d->next) {
        if (d->kind != DECL_TYPE || !d->def_node) continue;
        const Node *td = d->def_node;
        for (int j = 1; j < td->child_count; j++) {
            const Node *ch = td->children[j];
            if (!ch) continue;
            int n = ch->kind == NODE_STMT_LIST ? ch->child_count : 1;
            for (int k = 0; k < n; k++) {
                const Node *f = ch->kind == NODE_STMT_LIST ? ch->children[k] : ch;
                if (f && f->kind == NODE_FIELD && f->tok_len == len &&
                    memcmp(src + f->tok_start, name, (size_t)len) == 0)
                    return 1;
            }
        }
    }
    /* fields / variants of an imported .tki type */
    if (s_name_env)
        for (int i = 0; i < s_name_env->itype_count; i++) {
            const ImportedType *it = &s_name_env->itypes[i];
            for (int k = 0; k < it->field_count; k++) {
                const char *fn = it->field_names ? it->field_names[k] : NULL;
                if (!fn) continue;
                if (fn[0] == '$') fn++;
                if ((int)strlen(fn) == len && memcmp(fn, name, (size_t)len) == 0) return 1;
            }
        }
    return 0;
}

/*
 * 127.292 — 1 when the match is known NOT to be a string-tag match
 * (80.2.7: `mt s {$aa:w ..;$bb:w ..}` over a str compares the scrutinee to
 * each label as a string, so there a label is a string, not a name).  The
 * test mirrors codegen's (llvm.c, str_not_plain): an arm labelled with a
 * result tag or a TYPE makes it a result/type-named match, and so does a
 * fallible scrutinee -- an imported `alias.member(...)` whose interface
 * returns `T!E`, or a call to a function declared `:T!E` here.  A parameter
 * declared with a sum type makes it a sum match, whose labels are variants.
 * Anything else (a str, or a scrutinee whose type is not known here) is
 * left alone: its labels may be strings.
 */
static int label_names_type(const Scope *scope, const char *nm, int len) {
    static const char *const k_tl[] = {
        "ok", "err", "Ok", "Err", "str", "i64", "i32", "i16", "i8", "u64", "u32",
        "u16", "u8", "f64", "f32", "bool", "byte", NULL
    };
    for (int i = 0; k_tl[i]; i++)
        if ((int)strlen(k_tl[i]) == len && memcmp(k_tl[i], nm, (size_t)len) == 0) return 1;
    const Decl *d = scope_lookup(scope, nm, len);
    if (d && d->kind == DECL_TYPE) return 1;
    if (s_name_env)
        for (int i = 0; i < s_name_env->itype_count; i++) {
            char tn[128];
            if (!s_name_env->itypes[i].name) continue;
            tid_base(s_name_env->itypes[i].name, tn, sizeof tn);   /* 127.714 */
            if ((int)strlen(tn) == len && memcmp(tn, nm, (size_t)len) == 0) return 1;
        }
    return 0;
}

static int type_node_is_sum(const Scope *scope, const char *src, const Node *t) {
    if (!t || t->kind != NODE_TYPE_IDENT || t->tok_len <= 0) return 0;
    /* 127.714: `alias.$name` may name a type apart from this module's own */
    char id[TID_NAME_SZ];
    (void)tid_node_type(src, t, id, sizeof id, NULL, 0);
    const char *nm = id; int len = (int)strlen(id);
    const Decl *d = scope_lookup(scope, nm, len);
    if (d && d->kind == DECL_TYPE && d->def_node) {
        const Node *td = d->def_node;
        for (int j = 1; j < td->child_count; j++) {
            const Node *ch = td->children[j];
            if (!ch) continue;
            int n = ch->kind == NODE_STMT_LIST ? ch->child_count : 1;
            for (int k = 0; k < n; k++) {
                const Node *f = ch->kind == NODE_STMT_LIST ? ch->children[k] : ch;
                if (f && f->kind == NODE_FIELD && f->tok_start > 0 && src[f->tok_start - 1] == '$')
                    return 1;
            }
        }
        return 0;
    }
    if (s_name_env)
        for (int i = 0; i < s_name_env->itype_count; i++) {
            const ImportedType *it = &s_name_env->itypes[i];
            if (it->name && (int)strlen(it->name) == len &&
                memcmp(it->name, nm, (size_t)len) == 0) return it->is_sum;
        }
    return 0;
}

static int mt_not_string_match(const Node *m, const char *src, const Scope *scope) {
    for (int i = 1; i < m->child_count; i++) {
        const Node *a = m->children[i];
        if (!a || a->kind != NODE_MATCH_ARM || a->child_count < 1) continue;
        const Node *lab = a->children[0];
        if (lab && lab->kind == NODE_TYPE_IDENT &&
            label_names_type(scope, src + lab->tok_start, lab->tok_len)) return 1;
    }
    const Node *s0 = m->child_count > 0 ? m->children[0] : NULL;
    if (!s0) return 0;
    if (s0->kind == NODE_CALL_EXPR && s0->child_count > 0 && s0->children[0]) {
        const Node *callee = s0->children[0];
        if (callee->kind == NODE_FIELD_EXPR && callee->child_count >= 2 &&
            callee->children[0] && callee->children[0]->kind == NODE_IDENT &&
            callee->children[1] && s_name_env) {
            char ab[128], mb[128];
            int al = callee->children[0]->tok_len, ml = callee->children[1]->tok_len;
            if (al <= 0 || al >= (int)sizeof ab || ml <= 0 || ml >= (int)sizeof mb) return 0;
            const Decl *ad = scope_lookup(scope, src + callee->children[0]->tok_start, al);
            if (!ad || ad->kind != DECL_IMPORT_ALIAS) return 0;
            memcpy(ab, src + callee->children[0]->tok_start, (size_t)al); ab[al] = '\0';
            memcpy(mb, src + callee->children[1]->tok_start, (size_t)ml); mb[ml] = '\0';
            const ImportedFunc *f = imported_func_lookup(s_name_env, ab, mb);
            /* a generated record keeps `E` apart ("error"); a stdlib one
             * spells the return `T!E` */
            return f && (f->errty || f->okret || (f->ret && strchr(f->ret, '!')));
        }
        if (callee->kind == NODE_IDENT) {
            const Decl *fd = scope_lookup(scope, src + callee->tok_start, callee->tok_len);
            if (!fd || fd->kind != DECL_FUNC || !fd->def_node) return 0;
            for (int j = 0; j < fd->def_node->child_count; j++) {
                const Node *rs = fd->def_node->children[j];
                if (rs && rs->kind == NODE_RETURN_SPEC && rs->child_count >= 2) return 1;
            }
        }
        return 0;
    }
    if (s0->kind == NODE_IDENT) {
        const Decl *pd = scope_lookup(scope, src + s0->tok_start, s0->tok_len);
        if (pd && pd->kind == DECL_PARAM && pd->def_node && pd->def_node->child_count > 1)
            return type_node_is_sum(scope, src, pd->def_node->children[1]);
    }
    return 0;
}

/* 127.98 (i): set while the base identifier of a member access is resolved */
static int s_resolving_member_base = 0;

/*
 * 127.603: the withdrawn `spawn &w` form (ADR-0017 D7.2), taken here.
 *
 * `&` is the bitwise and (114.8), so the tokens `spawn & w` are a valid
 * expression whenever a declaration named `spawn` is in scope, and the
 * parser, which cannot know that, reads them as one (parser.c spawn_form).
 * When no declaration named `spawn` is visible, `spawn & w` can only be the
 * withdrawn form: inside an `sc` block the node is turned into the
 * NODE_SPAWN_EXPR the parser built until 127.603 (operand `&w`, or
 * `&alias.f`), which the checker reports as E2038 (127.572).  Only a whole
 * expression is taken (a let initialiser, an argument, a statement), never an operand of another
 * binary operator (`spawn &w|1`, whose old reading `spawn ((&w)|1)` was a
 * type error): outside `sc`, as an operand, or with a right operand other
 * than `w` / `alias.f`, nothing changes and the unbound `spawn` is E3011.
 *
 * s_sc_depth counts the enclosing `sc` blocks, lexically, as the parser's
 * in_sc does (a closure inside a block is inside it).
 */
static int s_sc_depth = 0;
static int s_binary_operand_next = 0;   /* see resolve_node */

static int respawn_form(Node *n, const char *src, const Scope *scope) {
    if (s_sc_depth == 0 || n->kind != NODE_BINARY_EXPR || n->op != TK_AMP ||
        n->child_count != 2)
        return 0;
    Node *l = n->children[0], *r = n->children[1];
    if (!l || !r || l->kind != NODE_IDENT || l->child_count != 0 ||
        l->tok_len != 5 || memcmp(src + l->tok_start, "spawn", 5) != 0 ||
        scope_lookup(scope, "spawn", 5))
        return 0;
    if (r->kind == NODE_IDENT && r->child_count == 0) {
        r->kind = NODE_FUNC_REF;                          /* &w */
    } else if (r->kind == NODE_FIELD_EXPR && r->child_count == 2 &&
               r->children[0] && r->children[0]->kind == NODE_IDENT &&
               r->children[0]->child_count == 0 &&
               r->children[1] && r->children[1]->kind == NODE_IDENT) {
        const Node *a = r->children[0];                   /* &alias.f */
        r->kind = NODE_FUNC_REF;
        r->start = a->start; r->line = a->line; r->col = a->col;
        r->tok_start = a->tok_start; r->tok_len = a->tok_len;
        r->children[0] = r->children[1];
        r->child_count = 1;
    } else {
        return 0;
    }
    n->kind = NODE_SPAWN_EXPR;
    n->op = (TokenKind)0;
    n->start = l->start; n->line = l->line; n->col = l->col;
    n->tok_start = l->tok_start; n->tok_len = l->tok_len;
    n->children[0] = r;
    n->child_count = 1;
    return 1;
}
/* 127.289: the target of the bare `lp(i=e;..)` init being resolved.  E3011
 * there names no similar name: the likely repair is `lp(let i=`, which
 * declares the name. */
static const Node *s_bare_init_target = NULL;

static void resolve_ident(const Node *node, const char *src,
                          Scope *scope, int *had_error) {
    const char *name = src + node->tok_start;
    int         len  = node->tok_len;
    const Decl *found = scope_lookup(scope, name, len);
    /*
     * 137.4 — a BARE type name standing in a value position.
     *
     * toke keeps type names and value names in one namespace (see the note
     * above), and this function used to accept whatever scope_lookup
     * returned without ever inspecting its DeclKind.  So `take(thing)` and
     * `thing.n`, where `thing` is a declared type and no local of that name
     * exists, resolved clean, type-checked clean, and were handed to clang —
     * which failed on `use of undefined value '%thing'`, naming an LLVM
     * temporary rather than the program.  A field access on the `$`-prefixed
     * spelling was already E4033 (types.c, 127.90); the bare spelling was
     * unchecked in EVERY value position.  In the 137 migration it hid a
     * genuinely missing parameter and three functions referencing a `store`
     * declared nowhere, while the sibling function took `store:$store`
     * correctly — the two sat side by side for months.
     *
     * Restricted to NODE_IDENT: a NODE_TYPE_IDENT ($thing) IS a type
     * reference and is resolved through this same function from type
     * positions, so applying it there would reject every annotation.
     */
    /* 127.98 (i) — the BUILT-IN type names.  names.c seeds bool/i64/u64/
     * f64/str/void into module scope as DECL_PREDEFINED, so the 137.4 check
     * above them (DECL_TYPE only) let them through: `let x=str;` checked
     * clean and failed in clang on `%str`, and `mut.@(str:str)` built a
     * one-entry map keyed by the "value" str (E9003).  A bare built-in type
     * name in a value position is E4033 too.  Not for the base of a member
     * access (`str.len(s)` with std.str not imported): types.c reports that
     * one with its own, certain fix (127.135).  No fix here: a string
     * literal, a binding or a typed-empty `@($str:$str)` are all plausible. */
    if (found && found->kind == DECL_PREDEFINED && node->kind == NODE_IDENT
        && !s_resolving_member_base) {
        static const char *const builtin_types[] = {
            "bool", "i64", "u64", "f64", "str", "void", NULL };
        for (int bi = 0; builtin_types[bi]; bi++) {
            if ((int)strlen(builtin_types[bi]) != len ||
                memcmp(builtin_types[bi], name, (size_t)len) != 0) continue;
            s_name_error_count++;
            if (s_name_error_count <= MAX_NAME_ERRORS) {
                char msg[160];
                snprintf(msg, sizeof msg,
                         "'%s' is a built-in type name, not a value",
                         builtin_types[bi]);
                diag_emit(DIAG_ERROR, E4033, node->start, node->line, node->col,
                          msg, "expected", "a value", "got", builtin_types[bi],
                          (const char *)NULL);
            }
            *had_error = 1;
            return;
        }
    }
    if (found && found->kind == DECL_TYPE && node->kind == NODE_IDENT) {
        s_name_error_count++;
        if (s_name_error_count <= MAX_NAME_ERRORS) {
            char nbuf[201];
            int mlen = len < 200 ? len : 200;
            memcpy(nbuf, name, (size_t)mlen); nbuf[mlen] = '\0';
            char msg[300];
            snprintf(msg, sizeof msg,
                     "'%s' is a type name, not a value", nbuf);
            diag_emit(DIAG_ERROR, E4033, node->start, node->line, node->col,
                      msg, "expected", "a value", "got", nbuf,
                      "fix", "bind an instance of that type and use the binding",
                      (const char *)NULL);
        }
        *had_error = 1;
        return;
    }
    /*
     * 127.251 — a `$name` whose only declaration is a module alias or a
     * sub-namespace (`$json` with std.json imported, `$row` with std.db).
     * It resolved here and nothing else checked it: the type checker took
     * `b:$json` for an opaque record and accepted a str where a document
     * belongs.  The module pages documented `$json`, `$row`, `$toon` and
     * `$yaml` for the types now spelled jsonval, dbrow, toonval and yamlval,
     * so those programs compiled against no type at all.  An alias is not a
     * type: E3011, as for any other name no type declares.
     */
    if (found && found->kind == DECL_IMPORT_ALIAS &&
        (node->kind == NODE_TYPE_IDENT || node->kind == NODE_STRUCT_LIT) &&
        !name_has_non_alias_decl(scope, name, len)) {
        s_name_error_count++;
        if (s_name_error_count <= MAX_NAME_ERRORS) {
            char nbuf[201], msg[512], fbuf[128];
            int mlen = len < 200 ? len : 200;
            memcpy(nbuf, name, (size_t)mlen); nbuf[mlen] = '\0';
            snprintf(msg, sizeof msg,
                     "no type '%s' is declared: '%s' is a module alias, not a type", nbuf, nbuf);
            int sig = node->tok_start > 0 && src[node->tok_start - 1] == '$';
            const char *fix = renamed_type_fix(scope, nbuf, sig, fbuf, sizeof fbuf);
            diag_emit(DIAG_ERROR, E3011, node->start, node->line, node->col,
                      msg, "fix", fix, (const char *)NULL);
        }
        *had_error = 1;
        return;
    }
    if (!found) {
        /* Only emit a diagnostic if we have not yet reached the error limit.
         * The diagnostic is emitted BEFORE inserting the error-marker decl so
         * that the closest-name search does not match the very identifier
         * that is missing. */
        s_name_error_count++;
        if (s_name_error_count <= MAX_NAME_ERRORS) {
            char msg[512];
            int mlen = len < 200 ? len : 200;
            char nbuf[201];
            memcpy(nbuf, name, (size_t)mlen);
            nbuf[mlen] = '\0';
            const char *fix = NULL;
            /* 127.289: no note at a bare lp init: `let x=mut.1;` is not what
             * the init clause takes (E2002, 127.283). */
            const char *note = node == s_bare_init_target ? NULL : foreign_keyword_note(nbuf);
            /* 127.251: an old stdlib type spelling has one right answer. */
            char ren_fix[128];
            if (!note && (node->kind == NODE_TYPE_IDENT || node->kind == NODE_STRUCT_LIT))
                fix = renamed_type_fix(scope, nbuf,
                                       node->tok_start > 0 && src[node->tok_start - 1] == '$',
                                       ren_fix, sizeof ren_fix);
            snprintf(msg, sizeof(msg), "identifier '%s' is not declared", nbuf);
            /* 127.642: a similar name in scope is a guess -- the misspelt
             * name may as well be a missing `let`, parameter or import -- so
             * it is never the `fix` (AGENTS.md section 6).  A close one is
             * named in the message instead.  Not at a bare lp init, whose
             * likely repair is `lp(let i=` (127.289). */
            if (note) {
                size_t ml = strlen(msg);
                snprintf(msg + ml, sizeof msg - ml, "; in toke %s", note);
            } else if (!fix && node != s_bare_init_target) {
                const char *near = closest_name_in_scope(scope, nbuf,
                    node->kind == NODE_TYPE_IDENT || node->kind == NODE_STRUCT_LIT);
                size_t ml = strlen(msg);
                if (near)
                    snprintf(msg + ml, sizeof msg - ml,
                             "; the closest declared name is '%s'", near);
            }
            diag_emit(DIAG_ERROR, E3011, node->start, node->line, node->col,
                      msg, "fix", fix, (const char *)NULL);
        }

        /* Mark the identifier as "error" in the current scope so that
         * (a) subsequent references to the same name do not re-report, and
         * (b) downstream phases see a declaration and can produce partial
         * results.  Story 84.1.8. */
        if (s_name_env && s_name_env->arena && scope) {   /* 138.9: analyzer */
            Decl *ed = (Decl *)arena_alloc(s_name_env->arena, (int)sizeof(Decl));
            if (ed) {
                ed->name     = arena_intern(s_name_env->arena, name, len);
                ed->name_len = len;
                ed->kind     = DECL_PREDEFINED; /* treated as built-in "error" */
                if (s_marker_count < MAX_NAME_ERRORS + 1)
                    s_markers[s_marker_count++] = ed;
                ed->def_node = NULL;
                ed->next     = scope->head;
                scope->head  = ed;
            }
        }

        *had_error = 1;
    }
}

/* ── Closure free-variable analysis (story 76.1.9b) ───────────────── */

/*
 * scope_contains_decl — return 1 if the given Decl lives in exactly
 * this scope (not a parent), 0 otherwise.
 */
static int scope_contains_decl(const Scope *s, const Decl *decl) {
    for (const Decl *d = s->head; d; d = d->next) {
        if (d == decl) return 1;
    }
    return 0;
}

/*
 * collect_captures — walk the AST below a closure node and find every
 * NODE_IDENT that resolves to a Decl in an ancestor scope (not the
 * closure's own scope, not the module scope, and not a func/type/import
 * declaration).  Captured names are collected into a temporary array
 * and then stored into the NameEnv capture side-table.
 *
 * Parameters:
 *   node          — subtree to scan (the closure body).
 *   src           — source buffer.
 *   closure_scope — the scope created for the closure's own params.
 *   module_scope  — the top-level module scope.
 *   names         — temporary name accumulator (arena-allocated pointers).
 *   count         — in/out count of names collected so far.
 *   cap           — capacity of the names array.
 *   arena         — memory arena.
 */
static void collect_captures(const Node *node, const char *src,
                             const Scope *closure_scope,
                             const Scope *module_scope,
                             const char **names, int *count, int cap,
                             Arena *arena) {
    if (!node) return;

    if (node->kind == NODE_IDENT || node->kind == NODE_TYPE_IDENT) {
        const char *name = src + node->tok_start;
        int         len  = node->tok_len;

        /* Look up in the full chain starting from closure_scope */
        Decl *decl = scope_lookup(closure_scope, name, len);
        if (!decl) return; /* unresolved — already reported by resolve_ident */

        /* Skip if declared in the closure's own scope */
        if (scope_contains_decl(closure_scope, decl)) return;

        /* Skip if declared in the module scope */
        if (scope_contains_decl(module_scope, decl)) return;

        /* Skip func/type/import/predefined declarations — these are not
         * runtime values that need to be captured in a closure env. */
        if (decl->kind == DECL_FUNC || decl->kind == DECL_TYPE ||
            decl->kind == DECL_IMPORT_ALIAS || decl->kind == DECL_PREDEFINED)
            return;

        /* Check for duplicates in collected list */
        for (int i = 0; i < *count; i++) {
            if (decl->name_len == len &&
                memcmp(names[i], name, (size_t)len) == 0)
                return; /* already collected */
        }

        /* Add to capture list */
        if (*count < cap) {
            names[*count] = arena_intern(arena, name, len);
            (*count)++;
        }
        return;
    }

    /* For field expressions, only recurse into the base (child[0]),
     * not the field name (child[1]). */
    if (node->kind == NODE_FIELD_EXPR) {
        if (node->child_count > 0)
            collect_captures(node->children[0], src, closure_scope,
                             module_scope, names, count, cap, arena);
        return;
    }

    /* Generic: recurse into all children */
    for (int i = 0; i < node->child_count; i++)
        collect_captures(node->children[i], src, closure_scope,
                         module_scope, names, count, cap, arena);
}

/*
 * nameenv_add_capture — append a CaptureInfo entry to the NameEnv
 * side-table.  Grows the arena-allocated captures array as needed.
 */
static void nameenv_add_capture(NameEnv *env, Arena *arena,
                                const Node *closure_node,
                                const char **cap_names, int cap_count) {
    if (cap_count == 0) return;

    /* Grow captures array if needed */
    if (env->capture_count >= env->capture_cap) {
        int new_cap = env->capture_cap == 0 ? 8 : env->capture_cap * 2;
        CaptureInfo *new_arr = (CaptureInfo *)arena_alloc(
            arena, (size_t)new_cap * sizeof(CaptureInfo));
        if (!new_arr) return;
        if (env->captures && env->capture_count > 0) {
            memcpy(new_arr, env->captures,
                   (size_t)env->capture_count * sizeof(CaptureInfo));
        }
        env->captures   = new_arr;
        env->capture_cap = new_cap;
    }

    /* Copy the names array into the arena */
    const char **stored = (const char **)arena_alloc(
        arena, (size_t)cap_count * sizeof(const char *));
    if (!stored) return;
    memcpy(stored, cap_names, (size_t)cap_count * sizeof(const char *));

    CaptureInfo *ci = &env->captures[env->capture_count++];
    ci->closure_node = closure_node;
    ci->cap_names    = stored;
    ci->cap_count    = cap_count;
}

/*
 * resolve_closure — resolve identifiers inside a closure expression and
 *                   perform free-variable capture analysis.
 *
 * A NODE_CLOSURE has the same child layout as NODE_FUNC_DECL but without
 * a name child:
 *   children[0..N-2]: NODE_PARAM (closure parameters)
 *   children[N-1]:    NODE_STMT_LIST (closure body)
 *
 * Steps:
 *   1. Push a new scope whose parent is the enclosing scope (NOT the
 *      module scope — closures can capture from any enclosing scope).
 *   2. Insert closure parameters into the new scope.
 *   3. Resolve the closure body.
 *   4. Walk the body collecting identifiers that resolved to ancestor
 *      scopes (not the closure's own scope and not module scope).
 *   5. Store the capture list in the NameEnv side-table.
 */
static int resolve_closure(const Node *node, const char *src,
                           Scope *enclosing_scope, Arena *arena,
                           int *had_error) {
    Scope *module_scope = s_name_env->module_scope;
    Scope *cl_scope = push_scope(arena, enclosing_scope);
    if (!cl_scope) return -1;

    /* Insert closure parameters and resolve the body */
    for (int i = 0; i < node->child_count; i++) {
        const Node *ch = node->children[i];
        if (!ch) continue;

        if (ch->kind == NODE_PARAM) {
            const Node *pname = ch->child_count > 0 ? ch->children[0] : NULL;
            if (pname && (pname->kind == NODE_IDENT ||
                          pname->kind == NODE_TYPE_IDENT)) {
                scope_insert(cl_scope, arena, src,
                             pname->start, pname->tok_len,
                             pname->tok_start, pname->tok_len,
                             DECL_CLOSURE_PARAM, ch,
                             pname->line, pname->col);
            }
            /* Resolve type expression in param */
            if (ch->child_count > 1)
                resolve_node(ch->children[1], src, cl_scope, arena, had_error);
        } else {
            /* Body (NODE_STMT_LIST) or return-type annotations */
            resolve_node(ch, src, cl_scope, arena, had_error);
        }
    }

    /* Capture analysis: collect free variables from the closure body */
    #define MAX_CLOSURE_CAPTURES 64
    const char *cap_names[MAX_CLOSURE_CAPTURES];
    int cap_count = 0;

    for (int i = 0; i < node->child_count; i++) {
        const Node *ch = node->children[i];
        if (!ch) continue;
        if (ch->kind == NODE_PARAM) continue; /* skip param subtrees */
        collect_captures(ch, src, cl_scope, module_scope,
                         cap_names, &cap_count, MAX_CLOSURE_CAPTURES, arena);
    }

    if (cap_count > 0)
        nameenv_add_capture(s_name_env, arena, node, cap_names, cap_count);

    return 0;
}

/*
 * resolve_func — resolve identifiers inside a function declaration.
 *
 * Creates a new scope (fn_scope) whose parent is the module scope,
 * then iterates over the function's children:
 *
 *   - NODE_PARAM: registers the parameter name in fn_scope (via
 *     scope_insert with DECL_PARAM), then resolves the type expression
 *     in the parameter (child[1]) within fn_scope.
 *   - NODE_STMT_LIST (the function body): resolved recursively in
 *     fn_scope, which will push further nested scopes as needed.
 *   - Other children (e.g. return-type annotations): resolved
 *     recursively in fn_scope.
 *
 * Note: child[0] is the function's own name (NODE_IDENT), which was
 * already registered in the module scope by the first pass of
 * resolve_names.  resolve_func does NOT re-resolve or re-register it.
 *
 * Parameters:
 *   node         — the NODE_FUNC_DECL AST node.
 *   src          — full source buffer.
 *   module_scope — the enclosing module scope (parent of fn_scope).
 *   arena        — memory arena.
 *   had_error    — out-parameter; set to 1 on any resolution failure.
 *
 * Returns 0 on success, -1 on allocation failure.
 */
static int resolve_func(const Node *node, const char *src,
                        Scope *module_scope, Arena *arena, int *had_error) {
    /* child[0]: name (NODE_IDENT), child[1..]: params/return/body */
    Scope *fn_scope = push_scope(arena, module_scope);
    if (!fn_scope) return -1;

    for (int i = 0; i < node->child_count; i++) {
        const Node *ch = node->children[i];
        if (!ch) continue;
        if (ch->kind == NODE_PARAM) {
            /* NODE_PARAM child[0] = name, child[1] = type */
            const Node *pname = ch->child_count > 0 ? ch->children[0] : NULL;
            if (pname && (pname->kind == NODE_IDENT ||
                          pname->kind == NODE_TYPE_IDENT)) {
                scope_insert(fn_scope, arena, src,
                             pname->start, pname->tok_len,
                             pname->tok_start, pname->tok_len,
                             DECL_PARAM, ch,
                             pname->line, pname->col);
            }
            /* Resolve type expression in param */
            if (ch->child_count > 1)
                resolve_node(ch->children[1], src, fn_scope, arena, had_error);
        } else if (ch->kind == NODE_STMT_LIST) {
            resolve_node(ch, src, fn_scope, arena, had_error);
        } else {
            /* return type expression or other sub-nodes */
            resolve_node(ch, src, fn_scope, arena, had_error);
        }
    }
    return 0;
}

/*
 * type_ref_owner (127.714) -- a type reference whose name more than one module
 * declares.  `$name` is this module's own declaration, else the one its
 * imports give; when two imports declare it the program has not said which
 * (E3014).  `alias.$name` is that module's: when the module has no such type
 * but another in reach has, the reference used to take the other's (E3011).
 */
static void type_ref_owner(const Node *node, const char *src, int *had_error) {
    char id[TID_NAME_SZ], hint[256], msg[512];
    TidStatus st = tid_node_type(src, node, id, sizeof id, hint, sizeof hint);
    if (st == TID_OK) return;
    *had_error = 1;
    if (++s_name_error_count > MAX_NAME_ERRORS) return;
    if (st == TID_AMBIGUOUS) {
        /* No fix field: which of them is meant is the author's to say. */
        snprintf(msg, sizeof msg, "type '$%.120s' is ambiguous: more than one import "
                 "declares it; name it as %s", id, hint);
        diag_emit(DIAG_ERROR, E3014, node->start, node->line, node->col, msg,
                  "expected", hint, (const char *)NULL);
    } else {
        snprintf(msg, sizeof msg, "module '%.*s' exports no type '$%.120s'",
                 node->qual_len < 120 ? node->qual_len : 120, src + node->qual_start, id);
        diag_emit(DIAG_ERROR, E3011, node->start, node->line, node->col, msg,
                  (const char *)NULL);
    }
}

/*
 * resolve_node — the main recursive name-resolution dispatcher.
 *
 * Dispatches on the AST node kind to perform the appropriate scope and
 * resolution actions.  The key cases are:
 *
 *   NODE_IDENT / NODE_TYPE_IDENT:
 *     Resolve as an identifier reference via resolve_ident.
 *
 *   NODE_FIELD_EXPR (e.g. x.field):
 *     Only resolve the base expression (child[0]); the field name
 *     (child[1]) is NOT resolved here — it is a struct member name
 *     that will be validated later by the type checker.
 *
 *   NODE_FUNC_DECL:
 *     Delegated to resolve_func (opens a new scope for parameters and
 *     body).
 *
 *   NODE_BIND_STMT / NODE_MUT_BIND_STMT (let / mut bindings):
 *     Resolves the right-hand side first, then inserts the new name
 *     into the current scope.  This ordering prevents self-reference
 *     in the initialiser (e.g. "let x = x + 1" where x is not yet
 *     declared).
 *
 *   NODE_STMT_LIST:
 *     Pushes a new block scope and resolves all children within it.
 *
 *   NODE_MATCH_STMT:
 *     Resolves the subject expression in the current scope, then
 *     resolves each match arm (which gets its own arm scope).
 *
 *   NODE_MATCH_ARM:
 *     Opens an arm scope, inserts the binding name (child[1]) into it,
 *     and resolves the arm body (child[2]) within that scope.  The
 *     variant label (child[0]) is not resolved as a reference; it must
 *     name a type or a variant (arm_label_names_something, 127.292).
 *
 *   NODE_LOOP_STMT (lp):
 *     Opens a loop scope for the init variable, then resolves the
 *     condition, step, and body within that scope so the loop variable
 *     is visible throughout.
 *
 *   Default:
 *     Recursively walks all children (covers literals, binary ops,
 *     call expressions, etc. that do not introduce new scopes).
 *
 * Parameters:
 *   node      — the AST node to resolve.
 *   src       — full source buffer.
 *   scope     — the innermost scope at this point in the tree.
 *   arena     — memory arena for scope/decl allocations.
 *   had_error — out-parameter; set to 1 on any resolution failure.
 *
 * Returns 0 on success, -1 on allocation failure.
 */
static int resolve_node(const Node *node, const char *src,
                        Scope *scope, Arena *arena, int *had_error) {
    if (!node) return 0;
    /* 127.603: whether this node is an operand of a binary operator is
     * known to its parent only; read it once, then clear it for the rest. */
    const int as_operand = s_binary_operand_next;
    s_binary_operand_next = 0;

    switch (node->kind) {
    case NODE_IDENT:
        resolve_ident(node, src, scope, had_error);
        break;

    case NODE_TYPE_IDENT:
        /* 127.714: which module's type this names */
        type_ref_owner(node, src, had_error);
        /* Qualified type references (module.$type) are marked with op==TK_DOT
         * by the parser.  Skip name resolution — the module's type is not in
         * local scope; the type checker resolves it. (story 75.5) */
        if (node->op == TK_DOT) break;
        /* Type identifiers are resolved the same way as regular identifiers. */
        resolve_ident(node, src, scope, had_error);
        break;

    case NODE_FIELD_EXPR: {
        /* expr.field — child[0] is the base expression (resolve recursively),
         * child[1] is the field name (NODE_IDENT — do NOT resolve as an
         * identifier; it is a struct member name, resolved by the type checker).
         * When child[0] is a simple IDENT, verify it is declared. */
        if (node->child_count > 0) {
            int saved_mb = s_resolving_member_base;
            s_resolving_member_base =
                node->children[0] && node->children[0]->kind == NODE_IDENT;
            resolve_node(node->children[0], src, scope, arena, had_error);
            s_resolving_member_base = saved_mb;
        }
        /* child[1] (field name) intentionally skipped — not a standalone ref. */
        break;
    }

    case NODE_FUNC_DECL:
        /* name is child[0] — already registered in module scope; skip it,
         * then open a function scope for params and body. */
        resolve_func(node, src, scope, arena, had_error);
        break;

    case NODE_CLOSURE:
        /* Closure expression — push scope, insert params, resolve body,
         * then perform free-variable capture analysis (story 76.1.9b). */
        resolve_closure(node, src, scope, arena, had_error);
        break;

    case NODE_BIND_STMT:
    case NODE_MUT_BIND_STMT: {
        /* child[0] = name, child[1] = type (optional), child[2] = init expr */
        /* Resolve RHS before inserting name (no self-reference). */
        for (int i = 1; i < node->child_count; i++)
            resolve_node(node->children[i], src, scope, arena, had_error);
        const Node *bname = node->child_count > 0 ? node->children[0] : NULL;
        if (bname) {
            warn_enclosing_shadow(scope, src, bname);   /* 137.6 */
            DeclKind dk = (node->kind == NODE_MUT_BIND_STMT) ? DECL_MUT : DECL_LET;
            int r = scope_insert(scope, arena, src,
                                 bname->start, bname->tok_len,
                                 bname->tok_start, bname->tok_len,
                                 dk, node, bname->line, bname->col);
            if (r < 0) *had_error = 1;
        }
        break;
    }

    case NODE_STMT_LIST: {
        Scope *block = push_scope(arena, scope);
        if (!block) { *had_error = 1; return -1; }
        for (int i = 0; i < node->child_count; i++)
            resolve_node(node->children[i], src, block, arena, had_error);
        break;
    }

    case NODE_MATCH_STMT: {
        /* expr | { Arm ; ... }
         * children[0]: subject expr — resolve in current scope
         * children[1..]: NODE_MATCH_ARM — each has its own arm scope */
        if (node->child_count > 0)
            resolve_node(node->children[0], src, scope, arena, had_error);
        /* 127.292: in a match that is not a string-tag match, every arm
         * label must name a type or a variant.  E3011 when one names
         * nothing; the fix only for an old spelling of a 127.251 type whose
         * module is imported (renamed_type_fix), as in a type position. */
        int check_labels = mt_not_string_match(node, src, scope);
        for (int i = 1; i < node->child_count; i++) {
            const Node *arm = node->children[i];
            const Node *lab = (check_labels && arm && arm->kind == NODE_MATCH_ARM &&
                               arm->child_count > 0) ? arm->children[0] : NULL;
            if (lab && lab->kind == NODE_TYPE_IDENT && lab->tok_len > 0 &&
                !arm_label_names_something(scope, src, src + lab->tok_start, lab->tok_len)) {
                s_name_error_count++;
                if (s_name_error_count <= MAX_NAME_ERRORS) {
                    char nbuf[201], msg[512], fbuf[128];
                    int mlen = lab->tok_len < 200 ? lab->tok_len : 200;
                    memcpy(nbuf, src + lab->tok_start, (size_t)mlen); nbuf[mlen] = '\0';
                    int sig = lab->tok_start > 0 && src[lab->tok_start - 1] == '$';
                    snprintf(msg, sizeof msg,
                             "match arm label '%s%s' names no type or variant in scope",
                             sig ? "$" : "", nbuf);
                    const char *fix = renamed_type_fix(scope, nbuf, sig, fbuf, sizeof fbuf);
                    diag_emit(DIAG_ERROR, E3011, lab->start, lab->line, lab->col,
                              msg, "fix", fix, (const char *)NULL);
                }
                *had_error = 1;
            }
            resolve_node(node->children[i], src, scope, arena, had_error);
        }
        break;
    }

    case NODE_MATCH_ARM: {
        /* Variant : binding body
         * children[0]: NODE_TYPE_IDENT (variant label — not a standalone ref)
         * children[1]: NODE_IDENT (binding name — insert into arm scope)
         * children[2]: body expr (resolve in arm scope) */
        Scope *arm_scope = push_scope(arena, scope);
        if (!arm_scope) { *had_error = 1; return -1; }
        /* children[0] (variant label) is checked above, not resolved */
        const Node *bname = node->child_count > 1 ? node->children[1] : NULL;
        if (bname && bname->kind == NODE_IDENT) {
            DeclKind dk = DECL_LET;
            int r = scope_insert(arm_scope, arena, src,
                                 bname->start, bname->tok_len,
                                 bname->tok_start, bname->tok_len,
                                 dk, node, bname->line, bname->col);
            if (r < 0) *had_error = 1;
        }
        if (node->child_count > 2)
            resolve_node(node->children[2], src, arm_scope, arena, had_error);
        break;
    }

    case NODE_LOOP_STMT: {
        /* lp(let i=0; cond; step){ body }
         * children[0]: NODE_LOOP_INIT  — optional init (may be NULL or no-op)
         * children[1]: condition expr
         * children[2]: step expr/stmt
         * children[3]: NODE_STMT_LIST body
         * The loop init variable must be visible in cond/step/body. */
        Scope *lp_scope = push_scope(arena, scope);
        if (!lp_scope) { *had_error = 1; return -1; }

        const Node *init = node->child_count > 0 ? node->children[0] : NULL;
        if (init && init->kind == NODE_LOOP_INIT && !loop_init_declares(init)) {
            /* 127.289: a bare `lp(i=e;..)` init is an ASSIGNMENT to the
             * binding of `i` in force at the loop (owner decision 2026-10-01
             * §2.18 (a); v0.3 §11.10 "a binding or assignment").  Resolve it
             * as `i=e` is resolved: the target, then the value.  No binding
             * in force is E3011 here, at the init, and the error marker
             * resolve_ident leaves in lp_scope keeps the condition, step and
             * body from reporting the same name again.  The type checker
             * owns mutability (E4070).  The E3011 names no similar name
             * (s_bare_init_target). */
            const Node *saved_bt = s_bare_init_target;
            s_bare_init_target = init->child_count > 0 ? init->children[0] : NULL;
            if (init->child_count > 0)
                resolve_node(init->children[0], src, lp_scope, arena, had_error);
            s_bare_init_target = saved_bt;
            if (init->child_count > 1)
                resolve_node(init->children[1], src, lp_scope, arena, had_error);
        } else if (loop_init_declares(init)) {
            /* `lp(let i=e;..)`: resolve the init expression first (RHS),
             * then bind the name. */
            if (init->child_count > 1)
                resolve_node(init->children[1], src, lp_scope, arena, had_error);
            const Node *vname = init->child_count > 0 ? init->children[0] : NULL;
            if (vname) {
                /* Loop variables are implicitly mutable — the loop
                 * step reassigns them on every iteration. */
                warn_enclosing_shadow(lp_scope, src, vname);   /* 137.6 */
                DeclKind dk = DECL_MUT;
                int r = scope_insert(lp_scope, arena, src,
                                     vname->start, vname->tok_len,
                                     vname->tok_start, vname->tok_len,
                                     dk, init, vname->line, vname->col);
                if (r < 0) *had_error = 1;
            }
        }

        /* Resolve condition, step, and body in loop scope.
         * For while-loop form lp(expr){body}, children[0] is the condition
         * (not NODE_LOOP_INIT), so start resolving from index 0. */
        int start = (init && init->kind == NODE_LOOP_INIT) ? 1 : 0;
        for (int i = start; i < node->child_count; i++)
            resolve_node(node->children[i], src, lp_scope, arena, had_error);
        break;
    }

    case NODE_SCOPE_STMT: {
        /* sc { ... } — open a new scope for the structured concurrency block
         * so that let-bindings inside are scoped to the block (story 76.1.1b). */
        Scope *sc_scope = push_scope(arena, scope);
        s_sc_depth++;                                     /* 127.603 */
        for (int i = 0; i < node->child_count; i++)
            resolve_node(node->children[i], src, sc_scope, arena, had_error);
        s_sc_depth--;
        break;
    }

    case NODE_CALL_EXPR:
        /* 127.714: `$name(x)` constructs a variant; its callee is resolved as
         * a name and is no type reference (E4072 judges a shared variant). */
        for (int i = 0; i < node->child_count; i++) {
            const Node *ch = node->children[i];
            if (i == 0 && ch && ch->kind == NODE_TYPE_IDENT && ch->op != TK_DOT)
                resolve_ident(ch, src, scope, had_error);
            else resolve_node(ch, src, scope, arena, had_error);
        }
        break;

    case NODE_BINARY_EXPR:
        /* 127.603: `spawn & w` with no `spawn` declared is the withdrawn
         * form (respawn_form).  The rewritten node's children are walked as
         * the parser-built NODE_SPAWN_EXPR's were before 127.603. */
        if (!as_operand) (void)respawn_form((Node *)node, src, scope);
        for (int i = 0; i < node->child_count; i++) {
            /* only a whole expression is taken: in `spawn &w|1` the `&` is
             * an operand of `|`, and is left to E3011 */
            s_binary_operand_next = node->kind == NODE_BINARY_EXPR;
            resolve_node(node->children[i], src, scope, arena, had_error);
        }
        break;

    case NODE_STRUCT_LIT:
        /* 138.9 (T-42): the literal's own token is its TYPE name, and nothing
         * resolved it -- `$ghost{name:"a"}`, a type declared nowhere, was
         * accepted, typed unknown, and read positionally through whatever
         * struct the value later met (`r.label` printed the ghost's first
         * field).  Resolve it as a type reference, exactly as a `$name` in a
         * type position is; a qualified `mod.$t{..}` is left to the module
         * (story 75.5), as for NODE_TYPE_IDENT. */
        if (node->op != TK_DOT && node->tok_len > 0) {
            type_ref_owner(node, src, had_error);   /* 127.714 */
            resolve_ident(node, src, scope, had_error);
        }
        for (int i = 0; i < node->child_count; i++)
            resolve_node(node->children[i], src, scope, arena, had_error);
        break;

    case NODE_TYPE_DECL:
        /* child[0] is the declared name, registered in the first pass.
         * Resolving it again found nothing new when that insert succeeded
         * and, when it failed (E3012), found the clashing declaration and
         * cascaded: against an import alias it raised E3011 "'json' is a
         * module alias, not a type" with a fix renaming the user's own type
         * to the stdlib's (127.285).  Resolve the fields only. */
        for (int i = 1; i < node->child_count; i++)
            resolve_node(node->children[i], src, scope, arena, had_error);
        break;

    case NODE_FUNC_REF:
        /* 127.729: the member of `&alias.f` is a name of the other module; the
         * checker looks it up there (NODE_FUNC_REF, types.c).  Resolved here, it
         * was E3011 unless this module declared the same name. */
        if (node->child_count > 0) {
            char ab[128];
            int al = node->tok_len < (int)sizeof ab - 1 ? node->tok_len : (int)sizeof ab - 1;
            memcpy(ab, src + node->tok_start, (size_t)al); ab[al] = '\0';
            const Decl *d = scope_lookup(scope, ab, al);
            if (!d) resolve_ident(node, src, scope, had_error);
            else if (d->kind != DECL_IMPORT_ALIAS) {
                char msg[256];
                const Decl *im = NULL;
                for (const Scope *s = scope; s && !im; s = s->parent)
                    for (const Decl *q = s->head; q && !im; q = q->next)
                        if (q->kind == DECL_IMPORT_ALIAS && q->name_len == al && !memcmp(q->name, ab, (size_t)al)) im = q;
                if (im) snprintf(msg, sizeof msg, "'%s' here is a local name that shadows the import "
                                 "alias '%s'; rename one of them", ab, ab);
                else snprintf(msg, sizeof msg, "'%s' is not an imported module: '&%s.f' refers to a "
                              "function of one", ab, ab);
                if (++s_name_error_count <= MAX_NAME_ERRORS)
                    diag_emit(DIAG_ERROR, E3011, node->start, node->line, node->col, msg,
                              "fix", (const char *)NULL);
                *had_error = 1;
            }
        } else if (node->tok_len > 0 && node->tok_len < 128) {     /* these reached the linker */
            const Decl *d = scope_lookup(scope, src + node->tok_start, node->tok_len);
            if (!d) resolve_ident(node, src, scope, had_error);
            int fn = 0;                /* a local may hide the function; & still means it */
            for (const Scope *k = scope; k && !fn; k = k->parent)
                for (const Decl *q = k->head; q && !fn; q = q->next)
                    fn = (q->kind == DECL_FUNC || q->kind == DECL_PREDEFINED) && q->name_len == node->tok_len
                         && !memcmp(q->name, src + node->tok_start, (size_t)q->name_len);
            if (d && !fn) {
                char msg[256];
                snprintf(msg, sizeof msg, "'%.*s' is not a function of this module: '&' refers to one",
                         node->tok_len, src + node->tok_start);
                if (++s_name_error_count <= MAX_NAME_ERRORS)
                    diag_emit(DIAG_ERROR, E3011, node->start, node->line, node->col, msg,
                              "fix", (const char *)NULL);
                *had_error = 1;
            }
        }
        break;

    default:
        /* Generic: walk all children */
        for (int i = 0; i < node->child_count; i++)
            resolve_node(node->children[i], src, scope, arena, had_error);
        break;
    }
    return 0;
}

/*
 * resolve_names — top-level entry point for name resolution.
 *
 * This is the second semantic pass (after resolve_imports).  It builds
 * a lexical scope chain and verifies that every identifier reference in
 * the AST has a visible declaration.  The algorithm is:
 *
 *   1. Create the module scope (no parent).
 *   2. Seed predefined identifiers: true, false, bool, i64, u64, f64,
 *      str, void.  These are always in scope.
 *   3. Register import aliases from the SymbolTable (only resolved
 *      imports; unresolved ones were already reported by
 *      resolve_imports).
 *   4. **First pass** over the AST: register all module-level
 *      declarations (F=, T=, const) into the module scope.  This is
 *      done before resolving bodies so that forward references between
 *      top-level declarations work (e.g. function A can call function B
 *      even if B is defined after A).
 *   5. **Second pass** over the AST: recursively resolve every
 *      identifier reference inside function bodies, type definitions,
 *      and constant initialisers via resolve_node.
 *
 * The output NameEnv contains the module scope and arena pointer so
 * later passes can inspect declarations if needed.
 *
 * Parameters:
 *   ast    — root NODE_PROGRAM from the parser.
 *   src    — the original source text.
 *   symtab — output of resolve_imports (import alias table).
 *   arena  — memory arena (all Scope/Decl allocations go here).
 *   out    — caller-supplied NameEnv, filled by this call.
 *
 * Returns 0 on success, -1 if any identifier could not be resolved.
 */
int resolve_names(const Node *ast, const char *src,
                  const SymbolTable *symtab, Arena *arena, NameEnv *out,
                  const char **search_paths, int search_path_count) {
    if (!ast || !src || !symtab || !arena || !out) return -1;

    /* Build module scope */
    Scope *mscope = push_scope(arena, NULL);
    if (!mscope) return -1;

    out->module_scope  = mscope;
    out->arena         = arena;
    out->captures      = NULL;
    out->capture_count = 0;
    out->capture_cap   = 0;
    /* 127.66: imported .tki type layouts / function return types */
    out->itypes        = NULL;
    out->itype_count   = 0;
    out->itype_cap     = 0;
    out->dtypes        = NULL;
    out->dtype_count   = 0;
    out->ifuncs        = NULL;
    out->ifunc_count   = 0;
    out->ifunc_cap     = 0;

    /* Make NameEnv available to resolve_closure via file-static pointer */
    s_name_env = out;
    s_symtab = symtab;   /* 127.285 */

    /* Reset the multi-error counter (story 84.1.8) */
    s_name_error_count = 0;
    s_marker_count = 0;   /* 127.200 */
    s_sc_depth = 0;       /* 127.603 */
    s_binary_operand_next = 0;

    /* Seed predefined identifiers */
    static const char *predefined[] = {
        "true", "false", "bool", "i64", "u64", "f64", "str", "void",
        "ok", "err",  /* result type variants — used by ! and mt */
        "none",       /* option type variant — used by T!$none */
        NULL
    };
    for (int i = 0; predefined[i]; i++)
        seed_predefined(mscope, arena, predefined[i]);

    /* Register import aliases */
    for (int i = 0; i < symtab->count; i++) {
        const ImportEntry *ie = &symtab->entries[i];
        if (!ie->resolved) continue;
        int alen = (int)strlen(ie->alias_name);
        Decl *d = (Decl *)arena_alloc(arena, (int)sizeof(Decl));
        if (!d) return -1;
        d->name     = arena_intern(arena, ie->alias_name, alen);
        d->name_len = alen;
        d->kind     = DECL_IMPORT_ALIAS;
        d->def_node = NULL;
        d->next     = mscope->head;
        mscope->head = d;
    }

    settle_type_identity(ast, src, symtab, search_paths, search_path_count);

    /* Register type names from imported .tki files so they can be used
     * as type annotations ($color, $point) in the importing module.
     * For sum types, also register variant names ($red, $green) as
     * predefined identifiers. (Story 81b — cross-module types) */
    for (int i = 0; i < symtab->count; i++) {
        const ImportEntry *ie = &symtab->entries[i];
        if (!ie->resolved) continue;
        char *tbuf = read_import_tki(ie, search_paths, search_path_count);
        if (!tbuf) continue;
        (void)tid_rewrite_buf(ie->module_path, &tbuf);   /* 127.714 */
        /* 127.66: record the full export surface (type layouts + function
         * return types) so the type checker can apply E4025 across the
         * import boundary instead of falling through to TY_UNKNOWN. */
        tki_record_exports(out, arena, ie->alias_name, tbuf);
        /* Parse type exports */
        /* 127.134a: records by structure, not by the next "kind" substring. */
        const char *tcur1 = NULL, *trec1 = NULL, *trend1 = NULL; char tkind1[32];
        while (tki_next_record(tbuf, &tcur1, &trec1, &trend1, tkind1, (int)sizeof tkind1)) {
            char *tp = (char *)trec1;
            char *next_k = (char *)trend1;
            if (strcmp(tkind1, "type") != 0) continue;
            /* Extract type name */
            char *tnk = tki_keypos(tp, next_k, "name");
            if (!tnk || (next_k && tnk > next_k)) { continue; }
            char *tq1 = strchr(tnk + 6, '"');
            if (!tq1) break;
            char *tq2 = strchr(tq1 + 1, '"');
            if (!tq2) break;
            int tnlen = (int)(tq2 - tq1 - 1);
            char tname[128];
            if (tnlen >= (int)sizeof(tname)) tnlen = (int)sizeof(tname) - 1;
            memcpy(tname, tq1 + 1, (size_t)tnlen);
            tname[tnlen] = '\0';
            tid_base(tname, tname, sizeof tname);   /* 127.714 */
            /* Register type name as predefined so $typename is valid */
            seed_predefined(mscope, arena, tname);
            /* Check for is_sum and register variants */
            char *sum_check = strstr(tp, "\"is_sum\"");
            if (sum_check && (!next_k || sum_check < next_k)) {
                /* Parse field names and register $-prefixed variants */
                char *farr = strstr(sum_check, "\"fields\"");
                if (farr && (!next_k || farr < next_k)) {
                    char *fa = strchr(farr, '[');
                    char *fe = fa ? strchr(fa, ']') : NULL;
                    if (fa && fe) {
                        char *fp2 = fa + 1;
                        while (fp2 < fe) {
                            char *vnk = strstr(fp2, "\"name\"");
                            if (!vnk || vnk >= fe) break;
                            char *vq1 = strchr(vnk + 6, '"');
                            if (!vq1 || vq1 >= fe) break;
                            char *vq2 = strchr(vq1 + 1, '"');
                            if (!vq2 || vq2 > fe) break;
                            int vlen = (int)(vq2 - vq1 - 1);
                            char vname[128];
                            if (vlen >= (int)sizeof(vname)) vlen = (int)sizeof(vname) - 1;
                            memcpy(vname, vq1 + 1, (size_t)vlen);
                            vname[vlen] = '\0';
                            /* Strip $ prefix for registration (it's added by the parser) */
                            char *vbare = (vname[0] == '$') ? vname + 1 : vname;
                            seed_predefined(mscope, arena, vbare);
                            fp2 = vq2 + 1;
                        }
                    }
                }
            }
        }
        free(tbuf);
    }

    record_interface_types(out, arena, symtab);   /* 127.631 */

    /* Register sub-namespace prefixes from .tki exports (Story 7.6.1).
     *
     * Some stdlib modules export functions whose dot-prefix differs from the
     * module alias.  For example, std.db exports "row.str", "row.i64", etc.
     * When the user writes `row.str(r;"col")`, the name resolver sees `row`
     * as a NODE_IDENT and must find it in scope.  We scan each resolved
     * import's .tki file for function names with a dot prefix that differs
     * from the import alias and register those prefixes as DECL_IMPORT_ALIAS
     * entries so they pass name resolution. */
    for (int i = 0; i < symtab->count; i++) {
        const ImportEntry *ie = &symtab->entries[i];
        if (!ie->resolved) continue;
        if (strncmp(ie->module_path, "std.", 4) != 0) continue;

        const char *mod_tail = ie->module_path + 4; /* after "std." */
        char *tki_buf = read_std_tki(mod_tail);
        if (!tki_buf) continue;
        (void)tid_rewrite_buf(ie->module_path, &tki_buf);   /* 127.714 */

        /* 127.66: std.* .tki files are found only by this loop (the loop above
         * probes module-path / -I dirs, not TKC_STDLIB_DIR), so record their
         * export surface here — an unchecked field on `http.res` or
         * `time.timeparts` is the same type-safety hole. */
        tki_record_exports(out, arena, ie->alias_name, tki_buf);

        /* Story 114.18: register "kind":"type" names (e.g. vechandle, jwtclaims) as
         * predefined identifiers so they're usable in `:Type` annotations on
         * params/returns. The first .tki loop above does this but can't locate
         * std.* files (it probes module-path/-I dirs, not TKC_STDLIB_DIR); this
         * loop finds them, so register type names here too. Mirrors 1500-1517. */
        {
            /* 127.134a: records by structure, not by the next "kind" substring. */
            const char *tcur2 = NULL, *trec2 = NULL, *trend2 = NULL; char tkind2[32];
            while (tki_next_record(tki_buf, &tcur2, &trec2, &trend2, tkind2, (int)sizeof tkind2)) {
                char *typ = (char *)trec2;
                char *next_k2 = (char *)trend2;
                if (!strcmp(tkind2, "type")) {
                    char *nmk = tki_keypos(typ, next_k2, "name");
                    if (nmk && (!next_k2 || nmk < next_k2)) {
                        char *a1 = strchr(nmk + 6, '"');
                        char *a2 = a1 ? strchr(a1 + 1, '"') : NULL;
                        if (a1 && a2) {
                            int nl2 = (int)(a2 - a1 - 1);
                            char tnm[128];
                            if (nl2 >= (int)sizeof tnm) nl2 = (int)sizeof tnm - 1;
                            memcpy(tnm, a1 + 1, (size_t)nl2); tnm[nl2] = '\0';
                            tid_base(tnm, tnm, sizeof tnm);   /* 127.714 */
                            seed_predefined(mscope, arena, tnm);
                        }
                    }
                }
            }
        }

        /* Scan for "name": "prefix.method" patterns; collect unique prefixes
         * that differ from the import alias. */
        char sub_ns[16][64];
        int  sub_count = 0;
        const char *cursor = tki_buf;
        while ((cursor = strstr(cursor, "\"name\"")) != NULL) {
            /* Advance past "name" and find the value string */
            cursor += 6; /* skip "name" */
            const char *q1 = strchr(cursor, '"');
            if (!q1) break;
            q1++; /* opening quote of value */
            const char *q2 = strchr(q1, '"');
            if (!q2) break;
            int vlen = (int)(q2 - q1);

            /* Look for a dot in the value */
            const char *dot = (const char *)memchr(q1, '.', (size_t)vlen);
            if (dot) {
                int plen = (int)(dot - q1);
                if (plen > 0 && plen < 64) {
                    /* Check if this prefix differs from the import alias */
                    int alias_len = (int)strlen(ie->alias_name);
                    if (plen != alias_len || memcmp(q1, ie->alias_name, (size_t)plen) != 0) {
                        /* Check if prefix differs from the module tail too */
                        int mtlen = (int)strlen(mod_tail);
                        if (plen != mtlen || memcmp(q1, mod_tail, (size_t)plen) != 0) {
                            /* Check uniqueness among collected sub-namespaces */
                            int dup = 0;
                            for (int s = 0; s < sub_count; s++) {
                                if ((int)strlen(sub_ns[s]) == plen &&
                                    memcmp(sub_ns[s], q1, (size_t)plen) == 0) {
                                    dup = 1; break;
                                }
                            }
                            if (!dup && sub_count < 16) {
                                memcpy(sub_ns[sub_count], q1, (size_t)plen);
                                sub_ns[sub_count][plen] = '\0';
                                sub_count++;
                            }
                        }
                    }
                }
            }
            cursor = q2 + 1;
        }
        free(tki_buf);

        /* Register each discovered sub-namespace as an import alias */
        for (int s = 0; s < sub_count; s++) {
            int slen = (int)strlen(sub_ns[s]);
            /* Skip if already declared in scope */
            if (scope_lookup(mscope, sub_ns[s], slen)) continue;
            Decl *sd = (Decl *)arena_alloc(arena, (int)sizeof(Decl));
            if (!sd) continue;
            sd->name     = arena_intern(arena, sub_ns[s], slen);
            sd->name_len = slen;
            sd->kind     = DECL_IMPORT_ALIAS;
            sd->def_node = NULL;
            sd->next     = mscope->head;
            mscope->head = sd;
        }
    }

    /* First pass: register all module-scope declarations (forward-decl). */
    for (int i = 0; i < ast->child_count; i++) {
        const Node *d = ast->children[i];
        if (!d) continue;
        DeclKind dk;
        const Node *name_node = NULL;

        if (d->kind == NODE_FUNC_DECL) {
            dk = DECL_FUNC;
            name_node = d->child_count > 0 ? d->children[0] : NULL;
        } else if (d->kind == NODE_TYPE_DECL) {
            dk = DECL_TYPE;
            name_node = d->child_count > 0 ? d->children[0] : NULL;
        } else if (d->kind == NODE_CONST_DECL) {
            dk = DECL_CONST;
            name_node = d->child_count > 0 ? d->children[0] : NULL;
        } else {
            continue;
        }

        if (!name_node) continue;
        /* 127.760: `$u8` always spells the scalar, so a record called u8 is
         * one no value has: `e.x` on it was read as a field of a number. */
        if (dk == DECL_TYPE && names_a_builtin_type(src + name_node->tok_start, name_node->tok_len)
            && ++s_name_error_count <= MAX_NAME_ERRORS) {
            char msg[160];
            snprintf(msg, sizeof msg, "type '%.*s' has the name of a built-in type; give it another name",
                     name_node->tok_len, src + name_node->tok_start);
            diag_emit(DIAG_ERROR, E3012, name_node->start, name_node->line, name_node->col, msg,
                      "fix", (const char *)NULL);
        }
        scope_insert(mscope, arena, src,
                     name_node->start, name_node->tok_len,
                     name_node->tok_start, name_node->tok_len,
                     dk, d, name_node->line, name_node->col);

        /* For sum types: register variant names ($red, $green, etc.) as
         * predefined so they can be used as constructors: $red(val).
         * Sum type variants have $ before the field name in source. */
        if (dk == DECL_TYPE) {
            for (int j = 1; j < d->child_count; j++) {
                const Node *ch = d->children[j];
                if (!ch) continue;
                /* Fields may be wrapped in NODE_STMT_LIST */
                const Node *fields_parent = ch;
                if (ch->kind == NODE_STMT_LIST) fields_parent = ch;
                else if (ch->kind != NODE_FIELD) continue;
                int fc_start = (fields_parent->kind == NODE_STMT_LIST) ? 0 : -1;
                int fc_end = (fields_parent->kind == NODE_STMT_LIST) ? fields_parent->child_count : 0;
                if (fc_start < 0) { /* single NODE_FIELD as direct child */
                    if (ch->kind == NODE_FIELD && ch->tok_start > 0 && src[ch->tok_start - 1] == '$') {
                        char vname[128];
                        int vlen = ch->tok_len < 127 ? ch->tok_len : 127;
                        memcpy(vname, src + ch->tok_start, (size_t)vlen);
                        vname[vlen] = '\0';
                        seed_predefined(mscope, arena, vname);
                    }
                } else {
                    for (int k = fc_start; k < fc_end; k++) {
                        const Node *fld = fields_parent->children[k];
                        if (!fld || fld->kind != NODE_FIELD) continue;
                        if (fld->tok_start > 0 && src[fld->tok_start - 1] == '$') {
                            char vname[128];
                            int vlen = fld->tok_len < 127 ? fld->tok_len : 127;
                            memcpy(vname, src + fld->tok_start, (size_t)vlen);
                            vname[vlen] = '\0';
                            seed_predefined(mscope, arena, vname);
                        }
                    }
                }
            }
        }
    }

    /* Second pass: resolve references inside each top-level declaration. */
    int had_error = 0;
    for (int i = 0; i < ast->child_count; i++) {
        const Node *d = ast->children[i];
        if (!d) continue;
        /* Skip nodes that are purely declarations with no expressions */
        if (d->kind == NODE_MODULE) continue;
        if (d->kind == NODE_IMPORT) continue;
        resolve_node(d, src, mscope, arena, &had_error);
    }

    return had_error ? -1 : 0;
}
