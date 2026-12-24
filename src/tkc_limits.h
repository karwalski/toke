/*
 * tkc_limits.h — Central registry of all compiler capacity constants.
 *
 * Every numeric limit, buffer size, and capacity cap used by the tkc
 * compiler is defined here.  No other file should hardcode these values.
 *
 * Constants are grouped by subsystem and annotated with:
 *   - what the constant controls
 *   - safe range (minimum value that won't break the compiler)
 *   - whether the constant is a candidate for runtime configuration
 *
 * Story: 10.11.7
 */

#ifndef TKC_LIMITS_H
#define TKC_LIMITS_H

#include <stdio.h>   /* 138.19: FILE, for tkc_emit_cap_globals */

/* ── Parser ───────────────────────────────────────────────────────────── */

/*
 * NODE_INIT_CAP — initial capacity of the dynamically-growing children
 * array in each AST node.  Doubled on overflow via arena reallocation.
 * Safe range: >= 2.  Higher values reduce reallocation for nodes that
 * commonly have many children (NODE_PROGRAM, NODE_STMT_LIST, NODE_ARRAY_LIT).
 * Configurable: no (internal allocation detail).
 */
#ifndef NODE_INIT_CAP
#define NODE_INIT_CAP 8
#endif

/* ── Lexer ────────────────────────────────────────────────────────────── */

/*
 * KW_BUF — stack buffer size for keyword classification.  Must be
 * longer than the longest keyword ("false" = 5 chars).
 * Safe range: >= 6.
 * Configurable: no (compile-time only).
 */
#ifndef KW_BUF
#define KW_BUF 32
#endif

/* ── Name Resolution (names.c) ────────────────────────────────────────── */

/*
 * TKC_MAX_PATH — maximum byte length of a module file path.
 * Safe range: >= 256.
 * Configurable: project-wide (tkc.toml).
 */
#ifndef TKC_MAX_PATH
#define TKC_MAX_PATH 512
#endif

/*
 * TKC_MAX_IMPORTS_IN_FLIGHT — maximum number of concurrently resolving
 * imports for circular-dependency detection.
 * Safe range: >= 8.
 * Configurable: project-wide (tkc.toml).
 */
#ifndef TKC_MAX_IMPORTS_IN_FLIGHT
#define TKC_MAX_IMPORTS_IN_FLIGHT 64
#endif

/*
 * TKC_MAX_AVAIL_MODULES — maximum number of .tk files discovered when
 * scanning a module directory.
 * Safe range: >= 16.
 * Configurable: project-wide (tkc.toml).
 */
#ifndef TKC_MAX_AVAIL_MODULES
#define TKC_MAX_AVAIL_MODULES 256
#endif

/* ── Code Generation (llvm.c) ─────────────────────────────────────────── */

/*
 * TKC_MAX_FUNCS — maximum number of function signatures tracked during
 * codegen.  Programs with more functions than this will fail (E9010).
 * 127.250: 128 -> 1024.  Measured (Batch LM, 138.15): ~2.6 KB RSS per FnSig
 * slot, lookups linear in the number USED, not the cap, so the cost is
 * ~2.3 MB of address space on every compile (--emit-llvm of hello: 3.6 MB ->
 * 6.1 MB maxrss) and nothing per lookup; 128 was met by ordinary programs.
 * Also sizes the .tkir writer's function table (src/tkir.c, on the stack of
 * the main thread: ~240 KB at 1024).
 * Safe range: >= 16.
 * Configurable: per-session (--max-funcs=N) or project-wide (tkc.toml).
 */
#ifndef TKC_MAX_FUNCS
#define TKC_MAX_FUNCS 1024
#endif

/*
 * TKC_MAX_LOCALS — maximum number of local variables tracked per function
 * during codegen.  Also used for name aliases.
 * Safe range: >= 16.
 * Configurable: per-session (--max-locals=N) or project-wide (tkc.toml).
 */
#ifndef TKC_MAX_LOCALS
#define TKC_MAX_LOCALS 128
#endif

/*
 * TKC_MAX_PARAMS — maximum number of parameters per function in codegen.
 * Also sizes FnSig.param_tys[].  It no longer bounds struct fields: since
 * 127.190 StructInfo's field arrays are sized per struct (src/llvm.c), so
 * the field limit is the type checker's MAX_STRUCT_FIELDS.  src/tkir.c's
 * .tkir writer sizes its field tables per struct too (127.207).
 * Safe range: >= 4.
 * Configurable: per-session (--max-params=N) or project-wide (tkc.toml).
 */
#ifndef TKC_MAX_PARAMS
#define TKC_MAX_PARAMS 16
#endif

/*
 * TKC_MAX_FALLIBLE_LOCALS — maximum number of let-bound fallible values
 * tracked per function in codegen (135.16).  Each entry records how an
 * ok/err `mt` over that binding must discriminate, and names the local
 * that snapshots @tk_current_error at the binding site.  Overflow is not
 * an error: the binding simply falls back to the value sentinel, which is
 * the pre-135.16 behaviour.
 * Safe range: >= 8.
 */
#ifndef TKC_MAX_FALLIBLE_LOCALS
#define TKC_MAX_FALLIBLE_LOCALS 128
#endif

/*
 * TKC_MAX_PTR_LOCALS — maximum number of pointer-typed locals tracked
 * for struct type resolution in codegen.
 * Safe range: >= 8.
 * Configurable: project-wide (tkc.toml).
 */
#ifndef TKC_MAX_PTR_LOCALS
#define TKC_MAX_PTR_LOCALS 64
#endif

/*
 * TKC_MAX_STRUCT_TYPES — maximum number of struct type definitions
 * registered during codegen (E9010 past it).
 * 127.250: 64 -> 1024.  Every record of an imported std module counts, and
 * 32 std imports alone need 75 (main used to hide that by dropping types).
 * ~150 B RSS per StructInfo slot (~140 KB at 1024), lookups linear in the
 * number used.
 * Safe range: >= 8.
 * Configurable: per-session (--max-structs=N) or project-wide (tkc.toml).
 */
#ifndef TKC_MAX_STRUCT_TYPES
#define TKC_MAX_STRUCT_TYPES 1024
#endif

/*
 * TKC_MAX_IMPORTS — maximum number of import alias mappings tracked
 * during codegen.
 * Safe range: >= 4.
 * Configurable: per-session (--max-imports=N) or project-wide (tkc.toml).
 */
#ifndef TKC_MAX_IMPORTS
#define TKC_MAX_IMPORTS 32
#endif

/*
 * TKC_STR_GLOBALS_SIZE — byte capacity of the buffer used to accumulate
 * string literal global declarations before flushing to the output file.
 * Safe range: >= 4096.
 * Configurable: project-wide (tkc.toml).
 */
#ifndef TKC_STR_GLOBALS_SIZE
#define TKC_STR_GLOBALS_SIZE (64 * 1024)
#endif

/* ── Arena Allocator ──────────────────────────────────────────────────── */

/*
 * TKC_ARENA_BLOCK_SIZE — size of each arena memory block in bytes.
 * Larger blocks reduce allocation overhead but increase minimum memory.
 * Safe range: >= 4096.
 * Configurable: project-wide (tkc.toml).
 */
#ifndef TKC_ARENA_BLOCK_SIZE
#define TKC_ARENA_BLOCK_SIZE (64 * 1024)
#endif

/*
 * TKC_ARENA_ALIGN — memory alignment boundary for arena allocations.
 * Must be a power of 2.
 * Safe range: 4 or 8.
 * Configurable: no (ABI constraint).
 */
#ifndef TKC_ARENA_ALIGN
#define TKC_ARENA_ALIGN 8

/*
 * Maximum source nesting and AST height (story 121.28, audit-120
 * compiler-frontend COM-02).  The parser and every AST pass after it
 * (names, types, llvm, fmt, lint) recurse on the tree, so nesting has to be
 * bounded before any of them runs.  Measured on the default 8 MB stack
 * without the limit: 10000 nested '(' or prefix '-' or '@' crashed the
 * parser (SIGSEGV, no diagnostic); 2000 nested `if(..){` blocks crashed
 * --check; a 3000-term `0+1+1+…` chain (a left-deep tree, no brackets)
 * crashed the build.  Both caps sit well below those points and far above
 * anything written by hand or found in the corpus (see C584).
 *
 * TKC_MAX_NEST_DEPTH bounds what the parser itself recurses on, measured on
 * the token stream before parsing: open brackets, and a run of prefix
 * operators ('-' '!' '~') or type prefixes ('@' '*').
 * TKC_MAX_AST_DEPTH bounds the height of the finished tree, measured
 * without recursion.
 */
#define TKC_MAX_NEST_DEPTH 256
#define TKC_MAX_AST_DEPTH 1000
#endif

/* ── Buffer Sizes ─────────────────────────────────────────────────────── */

/*
 * NAME_BUF — stack buffer size for identifier names, type names, and
 * field names extracted via tok_cp().  Used pervasively in llvm.c,
 * types.c, ir.c, names.c.
 * Safe range: >= 64 (longest plausible identifier).
 * Configurable: no (stack allocation, compile-time only).
 */
#ifndef NAME_BUF
#define NAME_BUF 128
#endif

/*
 * MSG_BUF — stack buffer size for diagnostic messages and error strings
 * assembled at runtime.
 * Safe range: >= 128.
 * Configurable: no (stack allocation, compile-time only).
 */
#ifndef MSG_BUF
#define MSG_BUF 256
#endif

/*
 * PATH_BUF — stack buffer size for output file paths constructed from
 * input file stems.
 * Safe range: >= 256.
 * Configurable: no (stack allocation, compile-time only).
 */
#ifndef PATH_BUF
#define PATH_BUF 280
#endif

/*
 * CMD_BUF — stack buffer size for shell command strings passed to
 * system() (e.g., clang invocations).
 * Safe range: >= 512.
 * Configurable: no (stack allocation, compile-time only).
 */
#ifndef CMD_BUF
#define CMD_BUF 1024
#endif

/*
 * ALIAS_BUF — stack buffer size for import alias and module name fields.
 * Safe range: >= 32.
 * Configurable: no (stack allocation, compile-time only).
 */
#ifndef ALIAS_BUF
#define ALIAS_BUF 64
#endif

/*
 * TYPE_BUF — stack buffer size for type name strings in ir.c and types.c.
 * Safe range: >= 32.
 * Configurable: no (stack allocation, compile-time only).
 */
#ifndef TYPE_BUF
#define TYPE_BUF 64
#endif

/*
 * MAX_STRUCT_FIELDS — maximum number of field nodes collected during
 * struct type resolution in the type checker.
 * Safe range: >= 8.
 * Configurable: project-wide (tkc.toml), shares limit with TKC_MAX_PARAMS.
 */
#ifndef MAX_STRUCT_FIELDS
#define MAX_STRUCT_FIELDS 64
#endif

/*
 * NAME_TRUNC — maximum length of identifiers shown in error messages
 * before truncation with "...".
 * Safe range: >= 32.
 * Configurable: no (cosmetic only).
 */
#ifndef NAME_TRUNC
#define NAME_TRUNC 200
#endif

/* ── Exit Codes ───────────────────────────────────────────────────────── */

/* ── Exit Codes ───────────────────────────────────────────────────────── */

#define TKC_EXIT_COMPILE  1   /* compilation error (lex/parse/type/codegen), every limit E9010 (127.264), input --compress / --decompress refused */
#define TKC_EXIT_INTERNAL 2   /* internal compiler error                   */
#define TKC_EXIT_USAGE    3   /* CLI usage error                           */
/* 127.197: `--migrate` declined (E9026). The source was echoed to stdout
 * unchanged, so nothing failed and nothing was migrated; a migration driver
 * tells this apart from a failed run (1) by the code alone. */
#define TKC_EXIT_DECLINED 4   /* --migrate / --fmt / --pretty (131.157) declined, source echoed unchanged */

/* ── Diagnostic Error Codes ───────────────────────────────────────────── */

/*
 * E9010 — compiler limit exceeded.  Emitted when a program exceeds a
 * configurable capacity limit (e.g., too many functions, locals, imports).
 * The diagnostic message includes the limit name and current value.
 */
#define E9010 9010

/*
 * E9026 — `--migrate` declined (127.197).  The driver echoes the source to
 * stdout byte for byte, emits this record and exits TKC_EXIT_DECLINED (4).
 * The message names the reason: the source already compiles (127.57), or its
 * comments cannot be kept (127.161).
 */
#define E9026 9026  /* --migrate declined; source echoed unchanged */

/*
 * E9037 — `--fmt` declined (131.157).  The formatted text would lex to other
 * tokens than the source, i.e. be a different program: a formatter defect.
 * The driver echoes the source byte for byte, emits this record at the first
 * differing token and exits TKC_EXIT_DECLINED (4).  No `fix`.
 */
#define E9037 9037  /* --fmt declined; formatted text would change the tokens */

/*
 * E9038 — `--fmt` / `--pretty` declined: a comment cannot be kept (131.161).
 * The formatter keeps every comment and writes a `#` / `//` line comment
 * (W1020) as `(* text *)`, W1020's own fix; when the text holds `(*` or `*)`
 * that rewrite would nest or end early, so the driver echoes the source byte
 * for byte, emits this record at the comment and exits TKC_EXIT_DECLINED (4)
 * rather than lose the text.  No `fix` (W1020 offers none there either).
 */
#define E9038 9038  /* --fmt/--pretty declined; a line comment cannot be kept */

/*
 * E9039-E9042 — `--compress` / `--decompress` (131.168).  A refused input
 * (E9039, E9040) exits TKC_EXIT_COMPILE with nothing on stdout and the record
 * at the byte that is wrong; wrong flags (E9041) exit TKC_EXIT_USAGE; failed
 * reading, writing or allocation (E9042) exits TKC_EXIT_INTERNAL.  No `fix`:
 * what the text should have been is not tkc's to guess.
 */
#define E9039 9039  /* --compress refused: the input is not JSON records */
#define E9040 9040  /* --decompress refused: not what --compress writes */
#define E9041 9041  /* --compress / --decompress: flags or operands that do not go together */
#define E9042 9042  /* --compress / --decompress: could not read, write or allocate */

/* ── Runtime Limits Struct ─────────────────────────────────────────── */

/*
 * TKC_CAP_MAX_SCOPES — scoped capability grants one build can bake (138.19:
 * tkc.toml [capabilities] arrays plus --allow-x=a,b flags).  A manifest is
 * small -- loke's names under ten scopes -- and a fixed bound keeps TkcLimits
 * a plain value that RunOpts copies.  Exceeding it is a config error.
 * TKC_CAP_MAX_QUOTED — quoted-string grants reported by W9012 per build
 * (138.19 D4); one per class key, so 16 covers every key twice.
 * Configurable: no.
 */
#define TKC_CAP_MAX_SCOPES 64
#define TKC_CAP_MAX_QUOTED 16

/* 138.19: one scope (cls = TK_CAP_IDX_*, text as written, heap copy that
 * lives for the compiler run) and one quoted-string grant for W9012. */
typedef struct { int cls; char *text; } TkcCapScope;
typedef struct { int line; int cls; char *text; } TkcCapQuoted;

/*
 * TkcLimits — runtime-overridable compiler limits.
 *
 * Initialised to compiled defaults by tkc_limits_defaults().
 * Overridden per-session by CLI flags (--max-funcs=N, etc.).
 * Story: 10.11.9
 */
typedef struct {
    int max_funcs;
    int max_locals;
    int max_params;
    int max_struct_types;
    int max_imports;
    int max_imports_in_flight;
    int max_avail_modules;
    int arena_block_size;
    int max_iters;       /* --max-iters=N: loop iteration guard (0 = off) */
    /* 124.4b (ADR-0010): capability grant set baked into the emitted binary.
     * cap_present=1 iff any grant/[capabilities] config was given (only then
     * does the compiler emit the @__tk_cap_baked_* globals). cap_grants is the
     * TK_CAP_* bitmask; cap_enforce bakes deny-by-default enforcement. */
    unsigned cap_grants;
    int cap_present;
    int cap_enforce;
    /* 138.19: scoped grants (D1) and run-time narrowing (D2).  cap_set=1 when
     * a class key, `all`, or an --allow-* flag declared a grant set -- the
     * binary then takes run-time --allow-* flags as a narrowing, unless
     * tkc.toml said runtime = "union" (cap_runtime_union).  `enforce` and
     * --cap-enforce alone set cap_present, not cap_set.  cap_scopes are the
     * classes granted for listed scopes only (cap_grants has no bit for a
     * class granted that way).  cap_quoted are the quoted-string values the
     * D4 warning release reports (W9012), from cap_config. */
    int cap_set;
    int cap_runtime_union;
    /* 138.44: os_enforce = true / --cap-os-enforce bakes @__tk_cap_baked_os
     * (OS-level enforcement behind the broker); sets cap_present, not cap_set. */
    int cap_os;
    int cap_nscopes;
    TkcCapScope cap_scopes[TKC_CAP_MAX_SCOPES];
    int cap_nquoted;
    TkcCapQuoted cap_quoted[TKC_CAP_MAX_QUOTED];
    const char *cap_config;
} TkcLimits;

/* tkc_emit_cap_globals — the @__tk_cap_baked_* definitions for the entry
 * module (124.4b; 138.19 adds the scope table and the run-time mode).
 * Defined in src/config.c. */
void tkc_emit_cap_globals(FILE *out, const TkcLimits *lim);

static inline void tkc_limits_defaults(TkcLimits *lim)
{
    lim->max_funcs       = TKC_MAX_FUNCS;
    lim->max_locals      = TKC_MAX_LOCALS;
    lim->max_params      = TKC_MAX_PARAMS;
    lim->max_struct_types = TKC_MAX_STRUCT_TYPES;
    lim->max_imports     = TKC_MAX_IMPORTS;
    lim->max_imports_in_flight = TKC_MAX_IMPORTS_IN_FLIGHT;
    lim->max_avail_modules     = TKC_MAX_AVAIL_MODULES;
    lim->arena_block_size = TKC_ARENA_BLOCK_SIZE;
    lim->max_iters        = 0;  /* 0 = no limit (off by default) */
    lim->cap_grants       = 0u;
    lim->cap_present      = 0;   /* no capability config -> emit nothing */
    lim->cap_enforce      = 0;
    lim->cap_set          = 0;   /* 138.19 */
    lim->cap_runtime_union = 0;
    lim->cap_os           = 0;   /* 138.44 */
    lim->cap_nscopes      = 0;
    lim->cap_nquoted      = 0;
    lim->cap_config       = 0;
}

#endif /* TKC_LIMITS_H */
