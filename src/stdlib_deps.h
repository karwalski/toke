/*
 * stdlib_deps.h — Selective stdlib linking: dependency table and resolver.
 *
 * Story: 46.1.2 (selective stdlib linking based on imports)
 *
 * Instead of linking every stdlib .c file into every compiled binary,
 * this module maps each stdlib module name to its .c files, transitive
 * dependencies, and extra linker flags.  resolve_stdlib_deps() performs
 * the transitive closure and returns only the files/flags actually needed.
 */

#ifndef TK_STDLIB_DEPS_H
#define TK_STDLIB_DEPS_H

#include "names.h"  /* SymbolTable, ImportEntry */

/* ── StdlibModule — one row in the static dependency table ──────────── */

typedef struct {
    const char *module;      /* "str", "http", "file", etc.              */
    const char *c_files;     /* space-separated .c basenames: "str.c"    */
    const char *deps;        /* space-separated module deps: "encoding log" */
    const char *extra_flags; /* extra linker flags: "-lm", "-lz", etc.   */
} StdlibModule;

/* ── ResolvedDeps — output of resolve_stdlib_deps() ─────────────────── */

/* 138.14 (N-1): the source list was a fixed 8192 bytes and a full buffer
 * cut the last path mid-name, so from a checkout path of ~110+ characters
 * every std.http program (70 sources) failed E9003 "no such file", and
 * --emit-deps printed a truncated list.  The capacity is now 64 KB and a
 * list that still does not fit is REPORTED (overflow = 1, resolve returns
 * TKC_DEPS_OVERFLOW) — never handed to clang cut. */
#ifndef TKC_DEPS_SOURCES_SIZE   /* overridable, so the overflow path can be exercised */
#define TKC_DEPS_SOURCES_SIZE (64 * 1024)
#endif
#define TKC_DEPS_OVERFLOW (-2)
typedef struct {
    char sources[TKC_DEPS_SOURCES_SIZE]; /* space-separated paths to .c files */
    char flags[512];        /* space-separated extra linker flags        */
    int overflow;           /* 138.14: 1 when a path did not fit in sources */
} ResolvedDeps;

/* ── Public API ─────────────────────────────────────────────────────── */

/* 127.571 (ADR-0017 D6): a source file of this build starts an `sc` task, so
 * every later resolution adds the pool (task.c, -lpthread) without an import. */
void stdlib_deps_need_sc(void);

/*
 * resolve_stdlib_deps — Given a SymbolTable (from resolve_imports),
 * collect only the stdlib .c files and linker flags needed.
 *
 * Always includes tk_runtime.c and tk_web_glue.c.
 * Performs transitive closure over the dependency graph.
 *
 * stdlib_dir: path to the stdlib directory (e.g. from TKC_STDLIB_DIR).
 * st:         symbol table containing import entries.
 * out:        caller-supplied ResolvedDeps, filled in by this call.
 *
 * Returns 0 on success, -1 if stdlib_dir is NULL/empty.
 */
int resolve_stdlib_deps(const char *stdlib_dir, const SymbolTable *st,
                        ResolvedDeps *out);

/*
 * resolve_stdlib_deps_imports_only — Like resolve_stdlib_deps but only
 * includes C files and flags for modules the program actually imports.
 * Does NOT add tk_web_glue.c or the blanket glue dependencies.
 * Always includes tk_runtime.c.
 *
 * Intended for --emit-deps output so external build systems can see
 * exactly which stdlib sources a given .tk file needs.
 */
int resolve_stdlib_deps_imports_only(const char *stdlib_dir,
                                     const SymbolTable *st,
                                     ResolvedDeps *out);

/*
 * append_flags — Append space-separated flags to buf if not already present.
 * Used by compile_binary to merge per-module linker flags.
 */
void stdlib_deps_append_flags(char *flags, size_t flagsz, const char *extra);

/*
 * stdlib_module_registered — 1 if `name` (a bare module name such as "io" or
 * "vec", i.e. the tail of "std.<name>") has a row in the dependency table.
 *
 * Story 127.42: the import resolver gates `std.*` imports on this registry
 * plus the .tki interface files, so an unknown module is an E2030 instead of
 * a silently fabricated `tk_<mod>_<m>_w` symbol.
 */
int stdlib_module_registered(const char *name);

#endif /* TK_STDLIB_DEPS_H */
