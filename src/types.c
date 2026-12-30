/*
 * types.c — Type checker for the toke Profile 1 reference compiler.
 *
 * =========================================================================
 * Role in the compiler pipeline
 * =========================================================================
 * The type checker is the third stage of compilation, running after lexing
 * and parsing/name-resolution.  It walks the AST produced by the parser and
 * enforces the 10 Profile-1 type rules defined in toke-spec-v02 Section 13.6.
 *
 * The type checker is purely a validation pass — it does not transform the
 * AST.  All diagnostics are emitted via diag_emit() and the pass returns
 * 0 (success) or -1 (one or more type errors found).
 *
 * =========================================================================
 * Profile 1 type system (Section 13.6)
 * =========================================================================
 * Profile 1 provides six primitive types and four composite type forms:
 *
 *   Primitives:  void, bool, i64, u64, f64, str
 *   Composites:  [T] (array), [K:V] (map), T (struct), T!Err (error union)
 *   FFI-only:    *T  (raw pointer, extern functions only — E2010)
 *
 * Key rules enforced here:
 *   1. Arithmetic operators (+, -, *, /) require matching numeric types on
 *      both sides.  No implicit widening or narrowing.
 *   2. Comparison operators (<, >, ==) require matching types.
 *   3. Unary minus (-) requires i64 or f64.
 *   4. Explicit casts via 'as' are the only coercion mechanism — there are
 *      no implicit coercions in Profile 1.
 *   5. Assignment and binding type annotations must match the initialiser.
 *   6. Function call arguments must match parameter types.
 *   7. Return values must match the declared return type.
 *   8. Error-union functions (T!Err) may return either T or Err; the !
 *      propagation operator unwraps the success type.
 *   9. Array indexing requires an integer index (i64 or u64).
 *  10. Struct field access is validated against the struct definition.
 *
 * =========================================================================
 * Type inference strategy
 * =========================================================================
 * Inference is bottom-up: the infer() function recursively descends into
 * sub-expressions and returns the inferred Type* for each node.  Literals
 * have fixed types; identifiers are resolved via the name table; binary
 * expressions check operand compatibility and return the result type.
 *
 * TY_UNKNOWN acts as a "poison" sentinel — when a sub-expression has already
 * emitted a type error, its type is set to TY_UNKNOWN.  Any operation
 * involving TY_UNKNOWN silently succeeds to avoid cascading diagnostics.
 *
 * =========================================================================
 * Error handling strategy (diagnostic codes)
 * =========================================================================
 *   E2010 — Pointer type *T used outside an extern (bodyless) function.
 *   E3020 — Error propagation (!) applied to a non-error-union value.
 *   E4010 — Non-exhaustive match statement (missing boolean arm).
 *   E4011 — Match arms have inconsistent types.
 *   E4025 — Struct field access on a field name that does not exist.
 *   E4026 — Wrong argument count in function call.
 *   E4027 — Module has no exported member with that name (136.1).
 *   E4031 — Type mismatch (the general-purpose type error code); also
 *            a `str` in a stdlib parameter the runtime unpacks as a
 *            toke `[byte]` array (124.2f).
 *   E4043 — Inconsistent key or value types in a map literal.
 *   E5001 — Value escapes arena scope.
 *   E5002 — Unreachable code after return statement.
 *   W1001 — Lossy cast warning (e.g. f64 to i64).
 *
 * Every diagnostic includes a "fix" hint when a reasonable suggestion can
 * be generated (e.g. "cast RHS to i64 using 'as'").
 *
 * =========================================================================
 * Memory allocation
 * =========================================================================
 * All Type nodes and interned strings are allocated from the caller-supplied
 * Arena.  No malloc/free calls occur in this file.
 *
 * Story: 1.2.5  Branch: feature/compiler-type-checker
 * =========================================================================
 */
#include "types.h"
#include "typeid.h"  /* 127.714: module-plus-name type identity */
#include "lexer.h"   /* 123.11-fu: re-lex interpolation sub-expressions */
#include "parser.h"  /* 123.11-fu: re-parse interpolation sub-expressions */
#include <string.h>
#include "stdlib/tk_c99_string.h" /* 127.439: C99 strchr & co. on glibc */
#include <stdio.h>

/*
 * ty_intern — intern (copy) a NUL-terminated string into the arena.
 *
 * Returns an arena-allocated copy of `s`.  Used to persist type and field
 * names so they outlive any stack buffers they were extracted into.
 *
 * 135.3j (3): on arena exhaustion this used to return `s` itself — and every
 * caller passes a stack buffer (a TOKSTR copy), so the Type kept a pointer
 * into a dead frame.  It now reports the exhaustion (E9010) and returns a
 * static empty name, which is never a dangling pointer; the error stops the
 * compile before anything reads the name for meaning.
 */
static const char *ty_intern(Arena *arena, const char *s) {
    int len = (int)strlen(s);
    char *p = (char *)arena_alloc(arena, len + 1);
    if (!p) {
        diag_emit(DIAG_ERROR, E9010, 0, 0, 0,
                  "compiler limit exceeded: out of memory interning a type name",
                  (void *)0);
        return "";
    }
    memcpy(p, s, (size_t)len + 1);
    return p;
}

/*
 * mk_type — allocate and zero-initialise a new Type node.
 *
 * Every Type node created by the checker flows through this function.
 * The node is allocated from the arena and all fields are set to safe
 * defaults: kind = k, name/elem = NULL, field_count = 0.
 *
 * Returns NULL only if the arena is exhausted.
 */
static Type *mk_type(Arena *arena, TypeKind k) {
    Type *t = (Type *)arena_alloc(arena, (int)sizeof(Type));
    if (!t) return NULL;
    t->kind = k; t->name = NULL; t->elem = NULL;
    t->field_count = 0; t->field_names = NULL; t->field_types = NULL;
    t->slot_lower = NULL;
    return t;
}

/*
 * type_name — return a human-readable name for a Type.
 *
 * Used exclusively in diagnostic messages.  For primitives the name is a
 * fixed string ("i64", "str", ...).  For TY_STRUCT, returns the user-defined
 * struct name if available.  TY_ERROR_TYPE renders both sides, `T!$E`
 * (127.244 -- it printed only T).
 *
 * 127.54 — composites are rendered STRUCTURALLY (`@(i64)`, `@(str:i64)`)
 * rather than as the bare kind ("array", "map", "func").  The bare spelling
 * is what produced `type mismatch: expected 'array', got 'array'`: a
 * diagnostic that reports a mismatch between a type and itself, which gives
 * an automated repair loop nothing to act on (AGENTS.md 2 — a wrong error
 * message is worse than a missing feature).  Any two types that compare
 * unequal must now print differently, unless they differ only in a detail
 * the Type carries no record of.
 *
 * Composite renderings are built into a small rotating pool of static
 * buffers, because callers routinely hold several results live at once
 * (emit_mm passes type_name(exp) and type_name(got) to one snprintf and then
 * to one diag_emit — four simultaneously).  Primitives and struct names
 * return their own storage and consume no slot.
 *
 * Returns "unknown" for NULL or unrecognised kinds.
 */
#define TN_SLOTS 8
#define TN_LEN   192

static const char *type_name(const Type *t);
static int func_has_sig(const Type *t);   /* 124.0c item 2 */

/* Render `t` into `buf`.  `depth` bounds recursion: a malformed or cyclic
 * Type must not take the compiler down inside its own error path. */
static void type_name_into(const Type *t, char *buf, size_t n, int depth) {
    if (n == 0) return;
    if (!t || depth > 6) { snprintf(buf, n, "%s", t ? "..." : "unknown"); return; }
    switch (t->kind) {
    case TY_ARRAY: {
        char e[TN_LEN];
        if (t->elem && t->elem->kind != TY_UNKNOWN) {
            type_name_into(t->elem, e, sizeof e, depth + 1);
            snprintf(buf, n, "@(%s)", e);
        } else {
            /* An empty or untyped array literal: the element type is genuinely
             * not established, and saying so is the distinguishing detail. */
            snprintf(buf, n, "@(?)");
        }
        return;
    }
    case TY_MAP: {
        char k[TN_LEN], v[TN_LEN];
        const Type *vt = (t->field_count > 0 && t->field_types) ? t->field_types[0] : NULL;
        if (t->elem && t->elem->kind != TY_UNKNOWN)
            type_name_into(t->elem, k, sizeof k, depth + 1);
        else snprintf(k, sizeof k, "?");
        if (vt && vt->kind != TY_UNKNOWN)
            type_name_into(vt, v, sizeof v, depth + 1);
        else snprintf(v, sizeof v, "?");
        snprintf(buf, n, "@(%s:%s)", k, v);
        return;
    }
    case TY_FUNC: {
        if (func_has_sig(t)) {           /* 124.0c item 2: `(i64;str):bool` */
            int w = snprintf(buf, n, "(");
            for (int i = 0; i < t->field_count && w < (int)n; i++) {
                char p[TN_LEN];
                type_name_into(t->field_types[i], p, sizeof p, depth + 1);
                w += snprintf(buf + w, n - (size_t)w, "%s%s", i ? ";" : "", p);
            }
            if (w < (int)n) {
                char r[TN_LEN];
                /* 127.244: a union renders its own `!$E` now; this keeps the
                 * signature's established spelling, so take its T. */
                const Type *rt = (t->elem && t->elem->kind == TY_ERROR_TYPE)
                                 ? t->elem->elem : t->elem;
                if (rt) type_name_into(rt, r, sizeof r, depth + 1);
                else snprintf(r, sizeof r, "?");
                /* 127.276: the error type is part of the signature -- a
                 * fallible and an infallible signature printed alike
                 * ("expected '(i64):i64', got '(i64):i64'"). */
                const Type *et = t->elem;
                if (et && et->kind == TY_ERROR_TYPE)
                    snprintf(buf + w, n - (size_t)w, "):%s!%s%s", r,
                             et->name && et->name[0] != '$' ? "$" : "",
                             et->name ? et->name : "?");
                else
                    snprintf(buf + w, n - (size_t)w, "):%s", r);
            }
            return;
        }
        /* TY_FUNC carries its return type in ->elem and nothing else, so the
         * parameter list cannot be rendered.  Naming the return type still
         * separates two func types the checker treats as different. */
        if (t->elem && t->elem->kind != TY_UNKNOWN) {
            char r[TN_LEN];
            type_name_into(t->elem, r, sizeof r, depth + 1);
            snprintf(buf, n, "func->%s", r);
        } else snprintf(buf, n, "func");
        return;
    }
    case TY_ERROR_TYPE: {
        /* 127.244: both sides of the union.  Rendering only the success
         * type printed a mismatch between `i64!$e` and `i64` as
         * "expected 'i64', got 'i64'".  The error type is spelled as a
         * program writes it: `$name`, bare for a number or bool. */
        char r[TN_LEN];
        if (t->elem && t->elem->kind != TY_UNKNOWN)
            type_name_into(t->elem, r, sizeof r, depth + 1);
        else snprintf(r, sizeof r, "?");
        const char *en = t->name ? t->name : "?";
        static const char *const bare[] = { "i8","i16","i32","i64","u8","u16",
            "u32","u64","f32","f64","bool","byte","?" };
        int dollar = en[0] != '$';
        for (size_t i = 0; dollar && i < sizeof bare / sizeof bare[0]; i++)
            if (!strcmp(en, bare[i])) dollar = 0;
        snprintf(buf, n, "%s!%s%s", r, dollar ? "$" : "", en);
        return;
    }
    case TY_TASK: {
        /* 127.570: a task handle is spelled as it is written, `sc():T`,
         * with T rendered as a function's result is (`sc():i64!$e`). */
        char r[TN_LEN];
        if (t->elem && t->elem->kind != TY_UNKNOWN)
            type_name_into(t->elem, r, sizeof r, depth + 1);
        else snprintf(r, sizeof r, "?");
        snprintf(buf, n, "sc():%s", r);
        return;
    }
    default:
        snprintf(buf, n, "%s", type_name(t));
        return;
    }
}

static const char *type_name(const Type *t) {
    if (!t) return "unknown";
    switch (t->kind) {
    case TY_VOID: return "void"; case TY_BOOL: return "bool"; case TY_I64: return "i64";
    case TY_U64: return "u64";   case TY_F64: return "f64";   case TY_STR: return "str";
    case TY_I8: return "i8";     case TY_I16: return "i16";   case TY_I32: return "i32";
    case TY_U8: return "u8";     case TY_U16: return "u16";   case TY_U32: return "u32";
    case TY_F32: return "f32";
    case TY_STRUCT: return t->name?t->name:"struct";
    case TY_PTR: return "ptr";
    case TY_ARRAY: case TY_MAP: case TY_FUNC: case TY_ERROR_TYPE:   /* 127.244 */
    case TY_TASK: {                                                  /* 127.570 */
        static char pool[TN_SLOTS][TN_LEN];
        static int  slot;
        char *buf = pool[slot];
        slot = (slot + 1) % TN_SLOTS;
        type_name_into(t, buf, TN_LEN, 0);
        return buf;
    }
    default: return "unknown";
    }
}

/*
 * types_equal — structural type equality check.
 *
 * Profile 1 uses nominal equality for structs (same name => same type)
 * and structural equality for everything else.
 *
 * Special cases:
 *   - TY_PTR: recursive equality on the pointed-to type.
 *   - TY_MAP: recursive equality on both key (->elem) and value
 *     (->field_types[0]) types.  A TY_UNKNOWN key or value is considered
 *     compatible with any type (mirrors empty-literal behaviour).
 *   - TY_ARRAY, TY_FUNC, TY_ERROR_TYPE: recursive equality on ->elem.
 *     A TY_UNKNOWN elem matches anything (e.g. empty array literal []).
 *   - All other kinds (primitives): equal iff the kind enum matches.
 *
 * Returns 0 if either pointer is NULL (defensive).
 */
/*
 * opaque_handle_type (136.36) — a `.tki` record declared with NO fields.
 *
 * `std.vec`'s vechandle and `std.securemem`'s securebuf are C handles: the
 * interface states `"fields": []` because their real C layout is not toke's
 * i64-slot layout and nothing in them is readable from toke.  At the ABI such
 * a value simply IS the i64 handle, and idiomatic code passes it where `i64`
 * is declared.  Keying imported_func_ret on the call spelling made those
 * returns typed for the first time, so the arity/return checks began
 * rejecting that working code.  Field ACCESS on such a record stays an error
 * (that is 127.86); only the scalar compatibility is restored.
 */
static int opaque_handle_type(const Type *t) {
    return t && t->kind==TY_STRUCT && t->field_count==0 && t->name && t->name[0];
}
static int scalar_int_type(const Type *t) {
    if (!t) return 0;
    switch (t->kind) {
    case TY_I64: case TY_U64: case TY_I8: case TY_I16: case TY_I32:
    case TY_U8: case TY_U16: case TY_U32: case TY_BOOL: return 1;
    default: return 0;
    }
}

/* 127.702: the error types of two unions `T!E` are known and differ; one not
 * known here ('?') is not judged.  127.725: a map lookup's `$err` is a miss
 * without a payload, which is `$none` and no other error type. */
/* The error-type name map_get_union gives a map lookup's union: compared by
 * pointer, as a user type may be named `err` too (127.602). */
static const char MAP_LOOKUP_ERR[] = "err";
/* An error type's name as it is compared: no '$', and `byte` is u8
 * (semantics.md), which an interface may spell either way (127.725). */
static const char *err_name_canon(const char *nm) {
    if (nm[0] == '$') nm++;
    return strcmp(nm, "byte") ? nm : "u8";
}
static int err_names_differ(const Type *a, const Type *b) {
    const char *x = a->name, *y = b->name;
    if (!x || !y) return 0;
    x = x == MAP_LOOKUP_ERR ? "none" : err_name_canon(x);
    y = y == MAP_LOOKUP_ERR ? "none" : err_name_canon(y);
    if (x[0] == '?' || y[0] == '?'
        || strchr(x, '.') || strchr(y, '.')) return 0;
    return strcmp(x, y) != 0;
}
static int types_equal(const Type *a, const Type *b) {
    if (!a||!b) return 0; if (a==b) return 1;
    if ((opaque_handle_type(a)&&scalar_int_type(b))||
        (opaque_handle_type(b)&&scalar_int_type(a))) return 1;
    if (a->kind!=b->kind) return 0;
    if (a->kind==TY_STRUCT) return a->name&&b->name&&strcmp(a->name,b->name)==0;
    if (a->kind==TY_PTR) return types_equal(a->elem, b->elem);
    if (a->kind==TY_MAP) {
        /* TY_UNKNOWN key/value is compatible with any (mirrors array behavior). */
        if ((a->elem&&a->elem->kind==TY_UNKNOWN)||(b->elem&&b->elem->kind==TY_UNKNOWN)) return 1;
        if (!types_equal(a->elem,b->elem)) return 0;
        Type *av=a->field_count>0&&a->field_types?a->field_types[0]:NULL;
        Type *bv=b->field_count>0&&b->field_types?b->field_types[0]:NULL;
        if (!av||!bv) return av==bv;
        if ((av->kind==TY_UNKNOWN)||(bv->kind==TY_UNKNOWN)) return 1;
        return types_equal(av,bv);
    }
    /* 124.0c item 2: two known signatures agree parameter by parameter
     * (TY_UNKNOWN matching anything, as for elements below). */
    if (func_has_sig(a)&&func_has_sig(b)) {
        if (a->field_count!=b->field_count) return 0;
        for (int i=0;i<a->field_count;i++) {
            const Type *x=a->field_types[i], *y=b->field_types[i];
            if (!x||!y||x->kind==TY_UNKNOWN||y->kind==TY_UNKNOWN) continue;
            if (!types_equal(x,y)) return 0;
        }
    }
    if (a->kind==TY_ERROR_TYPE&&err_names_differ(a,b)) return 0;      /* 127.702 */
    /* 127.570 (semantics.md 3.1 item 7): sc():T == sc():U iff T == U. */
    if (a->kind==TY_ARRAY||a->kind==TY_FUNC||a->kind==TY_ERROR_TYPE||a->kind==TY_TASK) {
        /* TY_UNKNOWN elem is compatible with any elem (e.g. empty array literal []). */
        if ((a->elem&&a->elem->kind==TY_UNKNOWN)||(b->elem&&b->elem->kind==TY_UNKNOWN)) return 1;
        return types_equal(a->elem,b->elem);
    }
    return 1;
}

/*
 * int_widens_to (127.114 / 127.53) — the implicit integer-width coercion rule.
 *
 * OWNER DECISION 2026-09-22: toke widens implicitly to i64 rather than making
 * authors spell a cast for a distinction the language does not otherwise
 * surface.  i64 is toke's one arithmetic integer: every narrower or unsigned
 * integer already occupies a full i64 slot at the ABI (map values, array
 * elements and the `.len` header word alike), so the coercion is a no-op in
 * codegen and cannot lose a value that toke can represent.
 *
 * Widening is DIRECTIONAL — only *to* i64.  i64 -> u64 stays an error,
 * because that one can turn a negative into a huge positive silently, and
 * nothing in the corpus asks for it.
 *
 * Sources:
 *   u64  — `arr.len`, `map.len`, `str.len`.  This is the whole of 127.53:
 *          `i<arr.len`, `p*(arr.len-1)/100`, `f(arr.len)`.
 *   bool — a bool stored in an i64 slot and read back, which is what a
 *          bool-valued map yields: `m=@("a":true); ck(...;m.get("a");1)`
 *          (test_127_27).  Same slot argument, same no-op in codegen.
 *
 * f64 is NOT here: int <-> float has no implicit promotion (ADR-0004), 127.64
 * depends on that staying an error, and it is not width, it is representation.
 *
 * The narrower widths (i8/i16/i32, u8/u16/u32) are NOT here either, and that
 * is a deliberate narrowing of the decision to what evidence supports: the
 * slot argument would cover them too, but a --check sweep of all 23,382
 * regen_v04 records produces no E4031 that wants them, so nothing is being
 * kept broken by leaving them out.  Adding them later is a strict superset of
 * this rule and needs no re-decision -- the direction is the load-bearing
 * part, not the source list.
 *
 * BOOL IS A VALUE-FLOW-ONLY SOURCE.  types_compat() is the only caller that
 * sees it; the binary arithmetic/comparison path below gates on is_integer(),
 * which excludes TY_BOOL on purpose.  Otherwise `exp&1==1` -- which parses as
 * `exp & (1==1)`, a real precedence bug present in corpus record
 * A-MTH-0058v52 -- would silently become `exp & true` instead of E4031.
 */
static int int_widens_to(const Type *from, const Type *to) {
    if (!from||!to||to->kind!=TY_I64) return 0;
    switch (from->kind) {
    case TY_U64: case TY_BOOL: return 1;
    /* 127.230 item 4: u8, and only u8, from the narrower widths -- held to
     * what the evidence needs, the same method as the note above.
     * Resolving lower-case `byte` to u8 made every element of a @byte a u8,
     * and `<b.get(i)` from an i64 function (bench CRY-041) E4031.  The
     * signed narrow widths stay out: D027/D042 pin `<a` of an i32 from an
     * i64 function as E4031, and moving that is an owner decision. */
    case TY_U8: return 1;
    default: return 0;
    }
}

/*
 * int_operand_widens (127.230 item 4) — the OPERAND form of the widening rule,
 * for binary arithmetic, comparison and bitwise operators only: int_widens_to
 * plus the narrower integer widths into i64.  Resolving lower-case `byte` to
 * u8 made every `b.get(i)` on a @byte a u8, and `rem*256+w.get(i)` /
 * `b.get(o)<<8` (bench CRY-041) E4031.  Mixing a narrow operand into i64
 * arithmetic is value-preserving.  Value flow (argument, return, binding)
 * keeps int_widens_to unchanged -- D027/D042 pin `<a` of an i32 from an i64
 * function as E4031, and that decision is not this story's.
 */
static int int_operand_widens(const Type *from, const Type *to) {
    if (int_widens_to(from, to)) return 1;
    if (!from || !to || to->kind != TY_I64) return 0;
    switch (from->kind) {
    case TY_U8: case TY_U16: case TY_U32:
    case TY_I8: case TY_I16: case TY_I32: return 1;
    default: return 0;
    }
}

/*
 * types_compat(from, to) — "may a value of type `from` stand where `to` is
 * declared".  types_equal, plus int_widens_to.
 *
 * DIRECTIONAL, and the argument order is load-bearing: this is the predicate
 * every *value-flow* check uses (call argument -> parameter, initialiser ->
 * `let x:T`, RHS -> LHS, returned value -> declared return type), and each of
 * those has a source and a destination.  A symmetric version would accept
 * `let n:u64 = someI64` as readily as `let n:i64 = someU64`, which is the one
 * direction the decision deliberately does not take.
 *
 * types_equal stays the answer where identity is what is meant, not flow:
 * map key/value agreement, match-arm agreement, binary-operand agreement
 * (the binary case widens explicitly, before it reaches a reject).
 */
static int types_compat(const Type *from, const Type *to) {
    return types_equal(from,to)||int_widens_to(from,to);
}

/*
 * is_numeric — return 1 if `t` is one of the three numeric types.
 *
 * Profile 1 numeric types are: i64 (signed 64-bit integer),
 * u64 (unsigned 64-bit integer), and f64 (64-bit float).
 * Used to validate operands of arithmetic operators.
 */
static int is_numeric(const Type *t) {
    return t && (t->kind==TY_I64 || t->kind==TY_U64 || t->kind==TY_F64
              || t->kind==TY_I8  || t->kind==TY_I16 || t->kind==TY_I32
              || t->kind==TY_U8  || t->kind==TY_U16 || t->kind==TY_U32
              || t->kind==TY_F32);
}

/*
 * is_integer — return 1 if `t` is an integer type (signed or unsigned).
 *
 * Used to validate operands of bitwise and modulo operators, which
 * require integer operands (no floats, strings, or bools).
 */
static int is_integer(const Type *t) {
    return t && (t->kind==TY_I64 || t->kind==TY_U64
              || t->kind==TY_I8  || t->kind==TY_I16 || t->kind==TY_I32
              || t->kind==TY_U8  || t->kind==TY_U16 || t->kind==TY_U32);
}

/* is_narrow_int -- an integer type narrower than 64 bits. */
static int is_narrow_int(const Type *t) {
    return is_integer(t) && t->kind != TY_I64 && t->kind != TY_U64;
}

/*
 * cast_fix_certain (127.230 item 4) — may an E4031 between a value of type
 * `from` and a destination of type `to` carry the fix "cast … to <to> using
 * 'as'"?  AGENTS.md §6: only when the cast is the repair in every case, i.e.
 * it compiles AND cannot change the value: any integer into i64, or f32 into
 * f64.  This is the rule the return path has used since 886bdb0.  Narrowing
 * (`300 as u8` is 44), int<->float (127.64) and every non-scalar (`as` does
 * not turn an array into an array of another element type, nor anything into
 * a str -- C218) have no certain repair, so no fix is offered.
 */
static int cast_fix_certain(const Type *from, const Type *to) {
    if (!from || !to) return 0;
    return (to->kind==TY_I64 && is_integer(from))
        || (to->kind==TY_F64 && from->kind==TY_F32);
}

/*
 * lit_narrows (127.230 item 4) — an integer LITERAL (or a negated one) stands
 * where a narrower or unsigned integer type is declared when its value fits:
 * `let b:u8=5`, `let n:u64=0`, `f(7)` into an i32 parameter.  An integer
 * literal is i64 by default, and without this every one of those was E4031
 * with a cast "fix", while the binary-operator path already let a literal
 * adopt the other operand's integer type.  An array literal narrows when
 * every element does (or already has the element type): `let a:@(u8)=@(1;2)`,
 * nested arrays included.  A literal that does not fit (`let z:u8=300`,
 * `let w:u64=-1`) is still E4031.  Every integer slot is a full i64 at the
 * ABI (int_widens_to), so accepting a fitting literal changes no lowering.
 */
static int lit_int_value(const char *src, const Node *n, int *neg,
                         unsigned long long *mag) {
    if (!n) return 0;
    *neg = 0;
    if (n->kind == NODE_UNARY_EXPR && n->op == TK_MINUS && n->child_count == 1
        && n->children[0] && n->children[0]->kind == NODE_INT_LIT) {
        *neg = 1;
        n = n->children[0];
    }
    if (n->kind != NODE_INT_LIT || n->tok_len <= 0 || n->tok_len > 20) return 0;
    unsigned long long v = 0;
    for (int i = 0; i < n->tok_len; i++) {
        char ch = src[n->tok_start + i];
        if (ch < '0' || ch > '9') return 0;
        unsigned d = (unsigned)(ch - '0');
        if (v > (0xFFFFFFFFFFFFFFFFULL - d) / 10ULL) return 0;
        v = v * 10ULL + d;
    }
    *mag = v;
    return 1;
}
static int lit_fits_int(const char *src, const Node *n, const Type *to) {
    int neg; unsigned long long m;
    if (!to || !is_integer(to) || !lit_int_value(src, n, &neg, &m)) return 0;
    unsigned long long pmax, nmax;   /* largest magnitude, positive / negative */
    switch (to->kind) {
    case TY_I8:  pmax = 127ULL;                 nmax = 128ULL; break;
    case TY_I16: pmax = 32767ULL;               nmax = 32768ULL; break;
    case TY_I32: pmax = 2147483647ULL;          nmax = 2147483648ULL; break;
    case TY_I64: pmax = 9223372036854775807ULL; nmax = 9223372036854775808ULL; break;
    case TY_U8:  pmax = 255ULL;                 nmax = 0; break;
    case TY_U16: pmax = 65535ULL;               nmax = 0; break;
    case TY_U32: pmax = 4294967295ULL;          nmax = 0; break;
    /* u64 stops at the i64 range: the literal is emitted as an i64 constant. */
    case TY_U64: pmax = 9223372036854775807ULL; nmax = 0; break;
    default: return 0;
    }
    return neg ? (m <= nmax) : (m <= pmax);
}
/*
 * forged_handle_arg (138.35, owner answer T-67) -- an INTEGER value where an
 * opaque std handle (a `.tki` record with no fields: process's `handle`,
 * vechandle, strbuf, ...) is declared.  The runtime dereferences such a
 * slot, so `process.wait(5)` and a helper `h:i64` passing any integer on
 * passed --check and died with SIGSEGV.  Only the literal `0` -- the null
 * handle a `$err:e 0` arm yields, which the runtime answers -1 / `$err` --
 * may stand for one.  A value of the handle's own type, a handle where an
 * integer is declared (136.36), and an untyped value are not judged here.
 * E4031, no `fix`: retyping the helper parameter or passing the handle
 * itself are both repairs, and which is meant is not certain.
 */
static int int_lit_zero(const char *src, const Node *n) {
    int neg; unsigned long long m;
    return n && n->kind == NODE_INT_LIT && lit_int_value(src, n, &neg, &m)
           && !neg && m == 0;
}
/* 138.55: a bool is judged as an integer is.  It reached the slot through
 * scalar_int_type (136.36's handle-as-integer compatibility), and
 * `process.wait(true)` handed the runtime handle 1.  `false` is not the
 * literal 0 and is refused too: the null handle is spelled 0. */
static int forged_handle_arg(const char *src, const Node *an, const Type *at,
                             const Type *pt) {
    return opaque_handle_type(pt)
           && (is_integer(at) || (at && at->kind == TY_BOOL))
           && !int_lit_zero(src, an);
}
static int lit_narrows(const char *src, const Node *n, const Type *to) {
    if (!n || !to) return 0;
    if (is_integer(to)) return lit_fits_int(src, n, to);
    if (to->kind == TY_ARRAY && to->elem && n->kind == NODE_ARRAY_LIT
        && n->child_count > 0) {
        for (int i = 0; i < n->child_count; i++) {
            const Node *e = n->children[i];
            if (!e) return 0;
            if (lit_narrows(src, e, to->elem)) continue;
            if (e->rtype && e->rtype->kind != TY_UNKNOWN
                && types_compat(e->rtype, to->elem)) continue;
            return 0;
        }
        return 1;
    }
    return 0;
}

/* lit_operand_wide (127.632) -- is one operand of the binary `n` (types l, r)
 * an integer literal that does not fit the other's narrow type? */
static int lit_operand_wide(const char *src, const Node *n,
                            const Type *l, const Type *r) {
    const Node *a = n->children[0], *b = n->children[1];
    if (a && a->kind == NODE_INT_LIT && is_narrow_int(r)) return !lit_fits_int(src, a, r);
    if (b && b->kind == NODE_INT_LIT && is_narrow_int(l)) return !lit_fits_int(src, b, l);
    return 0;
}

/*
 * tc_lookup — look up a name in the scope chain.
 *
 * Walks from the innermost scope `s` outward through parent scopes,
 * searching each scope's declaration list for a Decl whose name matches
 * the given (name, len) pair.  Returns the first match, or NULL if the
 * name is not found in any enclosing scope.
 *
 * This is the type checker's counterpart to the name resolver's lookup;
 * it reuses the same Scope/Decl structures populated during name
 * resolution (names.c).
 */
static Decl *tc_lookup(const Scope *s, const char *name, int len) {
    for (; s; s = s->parent)
        for (Decl *d = s->head; d; d = d->next)
            if (d->name_len==len && memcmp(d->name,name,(size_t)len)==0)
                return d;
    return NULL;
}

/*
 * TOKSTR — extract a NUL-terminated token string from the source buffer.
 *
 * Copies up to sizeof(buf)-1 bytes from src at the node's token position
 * into buf[], then NUL-terminates.  Used throughout the checker to convert
 * AST node tokens (stored as offset+length into the source) into C strings
 * for name lookups and diagnostic messages.
 */
/* 127.714: a qualified type `alias.$name` whose name another module declares
 * too reads as its identity (typeid.h), not as the bare name. */
#define TOKSTR(buf,src,node) do { \
    if ((node)->op==TK_DOT&&tid_node_renamed((src),(node),(buf),sizeof(buf))) break; \
    int _l=(node)->tok_len<(int)(sizeof(buf)-1)?(node)->tok_len:(int)(sizeof(buf)-1); \
    memcpy(buf,(src)+(node)->tok_start,(size_t)_l); buf[_l]='\0'; \
} while(0)

/*
 * Ctx — per-invocation context for the type checker walk.
 *
 *   env       — the TypeEnv holding the arena and name table.
 *   src       — raw source text (used with TOKSTR to extract identifiers).
 *   fn_ret    — the declared return type of the current function, or NULL
 *               when outside any function.  Used to validate return stmts.
 *   had_error — set to 1 when any diagnostic is emitted; drives the final
 *               return value of type_check().
 *   fn_node   — the NODE_FUNC_DECL of the enclosing function, or NULL.
 *               Used to look up parameter types when an identifier is not
 *               found at module scope.
 */
/*
 * BindDepth — record the scope depth at which a local binding was created.
 * Used by escape analysis (E5001) to detect when a return statement
 * references a value allocated in a nested scope (if/lp/arena block).
 */
#define MAX_BIND_DEPTH 256
typedef struct {
    const char *name;
    int         name_len;
    int         depth;
} BindDepth;

/* Maximum number of type errors to collect per function before
 * suppressing further diagnostics.  Story 84.1.9. */
#define MAX_TYPE_ERRORS 20
/* 136.36: cap on the "already reported" set; beyond it a repeat may double-report,
 * which is far better than dropping a real diagnostic. */
#define TKC_MAX_TYPE_REPORTED 512
/* 127.195: nesting cap for `mt` arm bindings tracked while inferring bodies. */
#define TKC_MAX_ARM_BINDS 32

typedef struct { TypeEnv *env; const char *src;
                 Type *fn_ret; int had_error;
                 const Node *fn_node;
                 int scope_depth;              /* nesting level within function */
                 BindDepth binds[MAX_BIND_DEPTH];
                 int bind_count;
                 int fn_error_count;           /* errors in current function (story 84.1.9) */
                 struct HeldCache *held;       /* 127.725: held_union's lookups */
                 struct BindMemo *bmemo;       /* 127.786: name lookups already answered */
                 int bind_infer_depth;         /* 127.40: recursion guard for binding-init inference */
                 const Node *root;             /* 127.14: NODE_PROGRAM, for import-alias lookup */
                 /* 136.36: nodes already reported on.  infer() has no memo —
                  * it re-walks — and bind_init_type() re-enters an
                  * initialiser, so a diagnostic raised on a binding's RHS was
                  * emitted twice.  Pre-existing checks never noticed because
                  * they sit on nodes the binding path does not re-enter. */
                 const Node *reported[TKC_MAX_TYPE_REPORTED]; int reported_count;
                 /* 127.195: `mt` arm bindings in force while an arm body is
                  * inferred (innermost last), and the match whose value is
                  * discarded because it stands as a statement. */
                 struct { const char *name; int len; Type *ty; const Node *body; }
                     armb[TKC_MAX_ARM_BINDS];
                 int armb_count;
                 const Node *mt_discard;
                 /* 127.252 (2): the `if` standing as a statement (its value
                  * discarded), and the branch block of an expression-if whose
                  * tail statement IS the if's value -- so a match there is
                  * not a discarded statement. */
                 const Node *if_discard; const Node *valued_block;
                 /* 127.221: the string literal whose `\(..)` sub-parse
                  * is being inferred — its nodes are not in the tree. */
                 const Node *interp_host;
                 /* 138.13 (T-52): the struct declarations resolve_type is
                  * inside, so a field that names its own struct -- directly
                  * or through @/pointer -- does not recurse forever. */
                 const Node *resolving[32]; Type *resolving_ty[32]; int resolving_n;
                 /* 127.570: the program holds an ADR-0017 form (`sc E` or
                  * `sc():T`).  Every new task-handle judgement is gated on
                  * it, so a program without one is checked exactly as
                  * before. */
                 int has_sc;
                 /* 127.714: tki_compound_type is reading a spelling only to
                  * compare it (nominal_spell). */
                 int nominal;
                 int nominal_scan;   /* nominal_stored is searching */
                 struct NomStore { const Node *b; const Type *t; } *nom_store;
                 int nom_store_n, nom_store_cap;   /* nominal_stored's answers */
                 int nominal_steps;  /* nominal_of: what is left of one search */
                 int settling;       /* settle_types is running */
               } Ctx;

/* tc_first_report — 1 the first time `n` is reported on, 0 afterwards. */
static int tc_first_report(Ctx *cx, const Node *n) {
    if (!n) return 1;
    for (int i = 0; i < cx->reported_count; i++)
        if (cx->reported[i] == n) return 0;
    if (cx->reported_count < TKC_MAX_TYPE_REPORTED)
        cx->reported[cx->reported_count++] = n;
    return 1;
}

/* 127.40: an un-annotated binding's type is recovered by re-inferring its
 * initialiser. A self-referential initialiser (`let x=f(x)`) would otherwise
 * recurse forever, so cap the depth of that specific re-entry. */
#define MAX_BIND_INFER_DEPTH 8

/*
 * record_bind_depth — record the scope depth at which a binding is created.
 * Called from NODE_BIND_STMT / NODE_MUT_BIND_STMT handling.
 */
static void record_bind_depth(Ctx *cx, const char *name, int name_len, int depth) {
    if (cx->bind_count >= MAX_BIND_DEPTH) return;
    cx->binds[cx->bind_count].name     = name;
    cx->binds[cx->bind_count].name_len = name_len;
    cx->binds[cx->bind_count].depth    = depth;
    cx->bind_count++;
}

/*
 * lookup_bind_depth — return the scope depth at which a binding was created,
 * or -1 if not found in the side-table.
 */
static int lookup_bind_depth(const Ctx *cx, const char *name, int name_len) {
    /* Search backwards so the most recent binding with the same name wins
     * (handles shadowing within the same function). */
    for (int i = cx->bind_count - 1; i >= 0; i--) {
        if (cx->binds[i].name_len == name_len &&
            memcmp(cx->binds[i].name, name, (size_t)name_len) == 0)
            return cx->binds[i].depth;
    }
    return -1;
}

/*
 * tc_region_bound — 1 when a value of type t is heap-allocated, so that a
 * store of it out of an {arena} block is an escape (E5001, 127.526): str,
 * array, map, struct or sum, closure, or an error union whose value is one
 * of those.  Scalars, void, pointers and unknown types are not.
 */
static int tc_region_bound(const Type *t) {
    if (!t) return 0;
    switch (t->kind) {
    case TY_STR: case TY_ARRAY: case TY_MAP: case TY_STRUCT: case TY_FUNC:
        return 1;
    case TY_ERROR_TYPE:
        return tc_region_bound(t->elem);
    default:
        return 0;
    }
}

/*
 * is_param — return 1 if the identifier name matches a parameter of the
 * current function.  Parameters are always safe to return (caller owns them).
 */
static int is_param(const Ctx *cx, const char *name, int name_len) {
    if (!cx->fn_node) return 0;
    for (int i = 0; i < cx->fn_node->child_count; i++) {
        const Node *ch = cx->fn_node->children[i];
        if (!ch || ch->kind != NODE_PARAM || ch->child_count < 1) continue;
        const Node *pn = ch->children[0];
        if (pn && pn->tok_len == name_len &&
            memcmp(cx->src + pn->tok_start, name, (size_t)name_len) == 0)
            return 1;
    }
    return 0;
}

/* Forward declaration: infer() is the main recursive type-inference walker. */
static Type *infer(Ctx *cx, const Node *node);
static Type *arm_bind_lookup(Ctx *cx, const char *nb, int nlen, const Node *use);
static int alias_shadowed(Ctx *cx, const Node *id);   /* 127.214 */
/* Forward decl: local-binding lookup (defined below; used by the 123.11-fu
 * interp check to resolve a bare composite-local identifier). */
static const Node *find_binding_node(const Node *root, const char *src,
                                     const char *name, int nlen);
static const Node *find_binding_before(const Node *root, const char *src,
                                       const char *name, int nlen,
                                       const Node *use);
static const Node *tk_binder_at(const Node *root, const char *src, const Node *use,
                                const char *name, int nlen, const Node *anchor);

/* Shift a freshly-parsed sub-AST's token offsets by `delta` so they point into
 * the real source instead of the throwaway wrap buffer (123.11-fu).
 *
 * 127.116: the offsets were the only thing rebased.  `line` and `col` stayed
 * as the throwaway wrapper's own counters — which start at line 1 — so every
 * diagnostic infer() raised on this sub-AST (E4025, E4033, E4035, and any
 * future one) reported `line 1` and a column measured from the wrapper
 * prefix, while `offset` and `source_line` stayed correct and disagreed with
 * them.  A confidently wrong location is worse than none: it is what points
 * the automated repair loop at the wrong line, the same harm AGENTS.md §3.1
 * guards against for the `fix` field.  `anchor` is the enclosing string
 * literal, whose line/col are real; a column is recovered from the (now
 * real) offset, exactly as parser.c's interp_reloc does for the sub-AST it
 * attaches.  Safe only for single-use arena nodes. */
static void shift_tok_offsets(Node *n, int delta, const Node *anchor) {
    if (!n) return;
    n->tok_start += delta;
    n->start     += delta;
    if (n->qual_len > 0) n->qual_start += delta;   /* 127.714: `alias.$name` */
    if (anchor) {
        n->line = anchor->line;
        n->col  = anchor->col + (n->tok_start - anchor->tok_start);
    }
    for (int i = 0; i < n->child_count; i++)
        shift_tok_offsets(n->children[i], delta, anchor);
}

/*
 * check_interp_composites (123.11-fu) — make E4032 visible under `--check`.
 *
 * `\(expr)` interpolations are re-lexed from the string's raw text at codegen
 * time, so the type checker normally never sees them. Here, for each
 * interpolation we replay the same wrap/lex/parse the codegen does and infer
 * the expression's type against the real environment: a *definite* composite
 * (array / struct / map) is an error. Expressions the checker can only type as
 * TY_UNKNOWN (e.g. array/map locals, which infer deliberately leaves unknown to
 * avoid E4031 blast radius) fall through to the codegen E4032 backstop.
 *
 * Only E4032 is raised here; the sub-expression is one codegen also compiles,
 * so inferring it introduces no new diagnostics for valid programs.
 */
static int tc_can_emit(Ctx *cx);
static int union_value_use(Ctx *cx, const Node *at, const Type *t,
                           const char *exp, const char *where);   /* 127.323 */
static int handle_value_use(Ctx *cx, const Node *at, const Type *t,
                            const char *where);   /* 127.570 */
static const Type *judged(Ctx *cx, const Node *e, const Type *t);
static void check_interp_composites(Ctx *cx, const Node *strnode) {
    if (!strnode || strnode->tok_len <= 3) return;
    int tl = strnode->tok_len;
    /* 127.709: read in place.  A 1024-byte copy skipped every literal longer
     * than that, so its segments were never type-checked. */
    const char *raw = cx->src + strnode->tok_start;
    Arena *A = cx->env->arena;

    int content_end = tl - 1;                     /* the closing `"` */
    for (int i = 0; i + 1 < tl; i++) {
        /* 127.47: step over an ordinary escape exactly as the lowering does
         * (llvm.c, STR_LIT), so `\\(` is a backslash and a paren, not an
         * interpolation the lowering never sees. */
        if (raw[i] == '\\' && raw[i + 1] != '(') { i++; continue; }
        if (raw[i] != '\\' || raw[i + 1] != '(') continue;
        /* 127.47 — where does this interpolation end?  Three scanners answer:
         *   the lexer   (lexer.c): counts every paren, strings and escapes
         *                          included — this is the source of truth, it
         *                          is what delimited the literal;
         *   the lowering (llvm.c): counts parens but steps over every `\x`
         *                          pair, so the `(` of a nested `\(` is not
         *                          counted while its `)` is;
         * and the loop below (string-aware).  Where the lowering's end is
         * not the lexer's, codegen sub-parses a different slice from the one
         * the source wrote: `"\(tag("\(n)"))"` passed --check and failed
         * the build with E2002/E2004 reported at a wrapper-buffer offset.
         * Say so here, at the literal's real position.  No `fix`: lifting
         * the inner string into a `let` can reorder side effects of the
         * other interpolations in the same literal. */
        {
            int lx = i + 2, ld = 1;
            while (lx < tl && ld > 0) {
                if (raw[lx] == '(') ld++;
                else if (raw[lx] == ')') { if (--ld == 0) break; }
                lx++;
            }
            int cg = i + 2, cd = 1;
            while (cg < content_end && cd > 0) {
                char ch = raw[cg];
                if (ch == '\\' && cg + 1 < content_end) { cg += 2; continue; }
                if (ch == '(') cd++;
                else if (ch == ')') { if (--cd == 0) break; }
                cg++;
            }
            if (ld == 0 && lx != cg) {
                if (tc_first_report(cx, strnode) && tc_can_emit(cx))
                    diag_emit(DIAG_ERROR, E4073, strnode->start, strnode->line,
                              strnode->col,
                              "a string interpolation '\\(..)' contains a nested "
                              "interpolation, which the interpolation lowering "
                              "cannot delimit; bind the inner string to a 'let' "
                              "and interpolate that",
                              "expected", "an interpolated expression with no nested '\\('",
                              "got", "nested '\\(' inside '\\(..)'",
                              "fix", (const char *)NULL);
                return;
            }
        }
        /* Find the matching ')' with paren depth, ignoring nested strings.
         * 127.709: the parser's scan (parser.c attach_interp), which steps
         * over an escape pair: a quote after `\\` closes the string, and
         * taking it for an escaped one ran off the segment and left it, and
         * every later one, unchecked. */
        int depth = 1, j = i + 2, instr = 0;
        for (; j < content_end && depth > 0; j++) {
            char c = raw[j];
            if (c == '\\' && j + 1 < content_end) { j++; continue; }
            if (instr) { if (c == '"') instr = 0; continue; }
            if (c == '"') instr = 1;
            else if (c == '(') depth++;
            else if (c == ')') { depth--; if (depth == 0) break; }
        }
        if (depth != 0) break;                    /* unbalanced — leave to codegen */
        int elen = j - (i + 2);
        if (elen <= 0) { i = j; continue; }

        /* 127.224: the parser attached this segment's expression to the
         * STR_LIT as a child (127.24), in the checked tree and in real
         * coordinates; the emitter lowers THAT node and reads its rtype to
         * pick unsigned/bool/str rendering and receiver glue.  Inferring a
         * private re-parse left the child untyped, so `\(e)` on a u8 and
         * `\(b.words.get(1))` lowered on the backend's guesses.  Infer the
         * child itself; the re-parse is only the fallback for literals the
         * parser did not attach (non-default profile or depth cap). */
        const Node *attached = NULL;
        for (int q = 0; q < strnode->child_count; q++) {
            const Node *ch = strnode->children[q];
            if (!ch) continue;
            int ts = ch->tok_start - strnode->tok_start;
            if (ts >= i + 2 && ts < j) { attached = ch; break; }
        }
        static const char WRAP_PREFIX[] = "m=i;f=e():$str{<";
        int wrap_cap = elen + 48;
        char *wrap = (char *)arena_alloc(A, wrap_cap);
        int wlen = snprintf(wrap, (size_t)wrap_cap,
                            "%s%.*s;};", WRAP_PREFIX, elen, raw + i + 2);
        /* Map sub-AST offsets back onto the real source so identifier lookups
         * (which read enclosing bindings from cx->src) resolve correctly. */
        int delta = (strnode->tok_start + i + 2) - (int)(sizeof(WRAP_PREFIX) - 1);
        int tcap = elen + 32;
        Token *toks = (Token *)arena_alloc(A, (size_t)tcap * sizeof(Token));
        /* 127.690: a segment the parser attached has been lexed, parsed and
         * reported there, before name resolution.  Only one it did not
         * attach (above) is lexed and parsed here, and its errors are
         * reported inside the literal, not at the wrapper's offset on
         * line 1 (127.186). */
        Node *ast = NULL;
        if (!attached) {
            diag_rebase_push((int)(sizeof(WRAP_PREFIX) - 1), strnode->tok_start + i + 2, elen);
            int tc = lex(wrap, wlen, toks, tcap, 0 /* PROFILE_DEFAULT */);
            if (tc > 0) ast = parse(toks, tc, wrap, A, 0);
            diag_rebase_pop();
        }
        if (attached || ast) {
            Node *expr = NULL, *fn = NULL;
            if (ast) {
                for (int k = 0; k < ast->child_count; k++) {
                    Node *ch = ast->children[k];
                    if (ch && ch->kind == NODE_FUNC_DECL) { fn = ch; break; }
                    if (ch && ch->kind == NODE_MODULE) {
                        for (int m = 0; m < ch->child_count; m++)
                            if (ch->children[m] && ch->children[m]->kind == NODE_FUNC_DECL) {
                                fn = ch->children[m]; break;
                            }
                        if (fn) break;
                    }
                }
            }
            if (fn) {
                for (int k = 0; k < fn->child_count && !expr; k++) {
                    Node *ch = fn->children[k];
                    if (ch && ch->kind == NODE_STMT_LIST)
                        for (int m = 0; m < ch->child_count; m++) {
                            Node *st = ch->children[m];
                            if (st && st->kind == NODE_RETURN_STMT && st->child_count > 0) {
                                expr = st->children[0]; break;
                            }
                        }
                }
            }
            if (attached) expr = (Node *)attached;
            else if (expr)
                /* Re-home the sub-expression onto the real source, then infer
                 * against the real environment (no src swap). */
                shift_tok_offsets(expr, delta, strnode);
            if (expr) {
                const Node *saved_host = cx->interp_host;
                cx->interp_host = strnode;
                Type *t = infer(cx, expr);
                cx->interp_host = saved_host;
                /* 127.323: a fallible result interpolated prints its zero
                 * filler on a failure -- it is read as a value, so it is
                 * E4031 (register 1.1: rejected, not printed). */
                if (union_value_use(cx, expr, t, NULL, "a string interpolation '\\(..)'"))
                    { i = j; continue; }
                /* 127.570: and so is a task handle (semantics.md 7.1.4). */
                if (cx->has_sc && handle_value_use(cx, expr, t, "a string interpolation '\\(..)'"))
                    { i = j; continue; }
                /* 127.758: also what infer() leaves unknown and judged() knows,
                 * a sum or record a lookup gave: its address was printed */
                const Type *jt = judged(cx, expr, t);
                int composite = jt && (jt->kind == TY_ARRAY || jt->kind == TY_MAP ||
                                       jt->kind == TY_STRUCT);
                /* 123.11-fu: a bare composite *local* (`\(arrVar)`) infers
                 * TY_UNKNOWN — the global NODE_IDENT case deliberately leaves
                 * array/map locals unknown to avoid corpus-wide E4031s. Resolve
                 * just this interpolated identifier locally (no global change):
                 * if it's an un-annotated `let x = @(...)/@(k:v)` binding, infer
                 * that array/map literal init directly. */
                if (!composite && expr->kind == NODE_IDENT) {
                    char nb[128]; TOKSTR(nb, cx->src, expr);
                    /* 127.175: the binding IN FORCE at this literal, not the
                     * first one in the function — `let s=@(1;2); ..;
                     * let s="abc"; "\(s)"` drew a false E4032 from the
                     * array binding.  The literal is the use: it is in the
                     * tree, so `let s="\(s)"` skips its own binding. */
                    const Node *bn = arm_bind_lookup(cx, nb, (int)strlen(nb), strnode)
                        ? NULL   /* 127.195: an `mt` arm binding, not a let */
                        : find_binding_before(cx->fn_node, cx->src,
                                              nb, (int)strlen(nb), strnode);
                    if (bn && (bn->kind == NODE_BIND_STMT || bn->kind == NODE_MUT_BIND_STMT)
                        && bn->child_count > 1 && bn->children[1]) {
                        NodeKind ik = bn->children[1]->kind;   /* [1]=init when un-annotated */
                        if (ik == NODE_ARRAY_LIT || ik == NODE_MAP_LIT) {
                            Type *it = infer(cx, bn->children[1]);
                            if (it && (it->kind == TY_ARRAY || it->kind == TY_MAP))
                                composite = 1;
                        }
                    }
                }
                if (composite) {
                    diag_emit(DIAG_ERROR, E4032, strnode->start, strnode->line, strnode->col,
                              "cannot interpolate a composite value (array/struct/map) into a string",
                              "fix",
                              "convert it to a string first (e.g. str.concat, or interpolate its fields/elements)",
                              (const char *)NULL);
                    cx->had_error = 1;
                }
            }
        }
        i = j;   /* resume scanning after this interpolation */
    }
}

/*
 * find_binding_node — search the AST tree for a binding whose name matches.
 * Returns the binding node (NODE_BIND_STMT/NODE_MUT_BIND_STMT/NODE_LOOP_INIT),
 * or NULL if not found.  Used by NODE_IDENT to resolve local variable types.
 */
static const Node *find_binding_node(const Node *root, const char *src,
                                     const char *name, int nlen) {
    if (!root) return NULL;
    if ((root->kind==NODE_BIND_STMT||root->kind==NODE_MUT_BIND_STMT
         ||loop_init_declares(root))
        &&root->child_count>0&&root->children[0]) {
        int tl=root->children[0]->tok_len;
        if (tl==nlen&&memcmp(src+root->children[0]->tok_start,name,(size_t)nlen)==0)
            return root;
    }
    for (int i=0;i<root->child_count;i++) {
        const Node *r=find_binding_node(root->children[i],src,name,nlen);
        if (r) return r;
    }
    return NULL;
}

/*
 * find_binding_before — the binding of `name` that is in force at `use`.
 *
 * find_binding_node returns the FIRST binding of the name anywhere in the
 * function, which is the wrong one whenever a name is re-bound in the same
 * scope with a different type — a shape toke permits (test_shadow_retype.tk):
 *
 *     let s="abc"; io.println(s); let s=@(1;2); let c=s.get(0);
 *
 * `s.get(0)` was typed against `let s="abc"`.  While string literal bindings
 * were TY_UNKNOWN that was harmless; once 127.157 typed them it became a
 * false E4031 on a correct program, and the mirror-image shape (array first,
 * string second) was already one at 444a55c: `io.println(s)` after
 * `let s="abc"` was rejected as "expected 'str', got '@(i64)'".
 *
 * The binding in force is the nearest one that starts before the use, does
 * not contain it (`let x=x+1` must not resolve `x` to itself), and is not in
 * a block that closed before the use (127.206).  If no binding precedes the
 * use, the old first-found answer is kept, so nothing that resolved before
 * stops resolving.
 */
static int node_contains(const Node *root, const Node *n) {
    if (!root) return 0;
    if (root == n) return 1;
    for (int i = 0; i < root->child_count; i++)
        if (node_contains(root->children[i], n)) return 1;
    return 0;
}
static void find_binding_before_rec(const Node *root, const char *src,
                                    const char *name, int nlen,
                                    const Node *use, const Node **best) {
    if (!root) return;
    if ((root->kind==NODE_BIND_STMT||root->kind==NODE_MUT_BIND_STMT
         ||loop_init_declares(root))
        &&root->child_count>0&&root->children[0]) {
        int tl=root->children[0]->tok_len;
        if (tl==nlen&&memcmp(src+root->children[0]->tok_start,name,(size_t)nlen)==0
            && root->start < use->start
            && (!*best || root->start > (*best)->start)
            && !node_contains(root, use))
            *best = root;
    }
    for (int i=0;i<root->child_count;i++) {
        const Node *ch=root->children[i];
        /* 127.206: a block that does not contain the use has closed by the
         * time the use runs, and its bindings with it — codegen restores
         * the outer binding on block exit (`let s="abc"; if(..){let
         * s=@(1;2)}; "\(s)"` prints abc). */
        /* 127.196: so has an `lp` that does not contain the use, and its
         * `let` loop variable with it (the variable is scoped to the
         * loop, not to the block around it). */
        if (ch && (ch->kind==NODE_STMT_LIST||ch->kind==NODE_LOOP_STMT)
            && !node_contains(ch,use)) continue;
        find_binding_before_rec(ch,src,name,nlen,use,best);
    }
}
/* The in-tree node that starts last at or before `pos` (the deepest on a
 * tie) — nothing in the tree starts strictly between it and `pos`. */
static void tree_anchor_rec(const Node *r, int pos, const Node **a) {
    if (!r) return;
    if (r->start <= pos && (!*a || r->start >= (*a)->start)) *a = r;
    for (int i = 0; i < r->child_count; i++) tree_anchor_rec(r->children[i], pos, a);
}
static const Node *find_binding_before(const Node *root, const char *src,
                                       const char *name, int nlen,
                                       const Node *use) {
    const Node *best = NULL;
    /* A use re-homed from a sub-parse (check_interp_composites re-parses
     * each `\(..)` and shifts its offsets onto the real source) is not in
     * `root`, so 127.206's closed-block test would find no block containing
     * it and skip the whole body: `let s=@(1;2); ..; let s="abc"; "\(s)"`
     * fell back to the array binding (C054).  Stand in the in-tree node
     * that starts last at or before it — the literal's own position. */
    if (use && root && !node_contains(root, use)) {
        const Node *a = NULL;
        tree_anchor_rec(root, use->start, &a);
        if (a) use = a;
    }
    /* 127.625: a closure parameter in force at the use answers, not a
     * same-named `let` of the enclosing function.  The position search
     * below sees only let/loop bindings, so in `let fv=fn(a:i64):i64{<a};
     * let a="x"` (or with the `let` first) the closure's `a` was typed as
     * the str: a false E4031 on a valid program.  The lexical binder
     * (tk_binder_at, the walk name resolution follows) is asked first; a
     * NODE_PARAM it returns is handed back as is, and every caller types
     * only BIND/MUT_BIND/LOOP_INIT, so the name is left to the parameter. */
    if (use) {
        const Node *lb = tk_binder_at(root, src, use, name, nlen, NULL);
        if (lb && lb->kind == NODE_PARAM) return lb;
        find_binding_before_rec(root, src, name, nlen, use, &best);
    }
    /* 127.753: none in force, so the name is a module-level binding (or is
     * undefined).  This used to answer the first binding of that name in the
     * function, whose block had ended: `let k="m";f=d(c:bool){if(c){let
     * k=@(1;2);..};"\(k)"}` was a false E4032. */
    return best;
}

static int ident_same(const Node *x, const char *src, const char *nm, int nl) {
    return x && x->tok_len == nl && nl > 0
        && memcmp(src + x->tok_start, nm, (size_t)nl) == 0;
}
/* bare_init_step (127.289) -- 1 when `asg` is the step of an `lp` inside
 * `root` whose init is BARE and assigns the same name: `lp(i=0;..;i=i+1)`.
 * The init and the step then assign one binding, and an E4070 on the step
 * has the init's two repairs (`let i=mut.`, `lp(let i=`) that run
 * differently, so it carries no `fix` either.
 *
 * 127.468 (2): so does any other assignment inside that loop -- its body --
 * that assigns the binding the bare init assigns.  In `let i=7;
 * lp(i=0;i<5;i=i+1){ i=i+2 }` the body's `i=i+2` kept the `let` fix, and the
 * two repairs still run differently (`let i=mut.7` exits 6, `lp(let i=0;..`
 * exits 7).  An assignment to an inner binding of the same name (a `let i`
 * in the body) is that binding's own and is not judged here. */
static const Node *tk_binder_at(const Node *root, const char *src, const Node *use,
                                const char *name, int nlen, const Node *anchor);
static int bare_init_step_rec(const Node *fn, const Node *root, const char *src,
                              const Node *asg) {
    if (!root || !asg) return 0;
    if (root->kind == NODE_LOOP_STMT && root->child_count == 4
        && root->children[0] != asg && node_contains(root, asg)) {
        const Node *ini = root->children[0];
        if (ini && ini->kind == NODE_LOOP_INIT && !loop_init_declares(ini)
            && ini->child_count > 0 && ini->children[0]
            && asg->child_count > 0 && asg->children[0]) {
            const Node *an = asg->children[0];
            const char *nm = src + an->tok_start;
            if (ident_same(ini->children[0], src, nm, an->tok_len)) {
                if (root->children[2] == asg) return 1;
                if (tk_binder_at(fn, src, an, nm, an->tok_len, NULL)
                    == tk_binder_at(fn, src, ini->children[0], nm, an->tok_len, NULL))
                    return 1;
            }
        }
    }
    for (int i = 0; i < root->child_count; i++)
        if (bare_init_step_rec(fn, root->children[i], src, asg)) return 1;
    return 0;
}
static int bare_init_step(const Node *root, const char *src, const Node *asg) {
    return bare_init_step_rec(root, root, src, asg);
}
/* let_mut_fix (127.468 (1)) -- the E4070 `fix` for an immutable `let` that
 * `decl` (a NODE_BIND_STMT) declares, worded from the declaration's own
 * spelling: "change 'let g=' to 'let g=mut.'", or for a typed binding
 * "change 'let g:i64=' to 'let g:i64=mut.'" (the rewrite --migrate makes).
 * The fixed text "let g=" did not occur in `let g:i64=5`.  The spelling is
 * the source from `let` through the first `=`; 0 (no fix, AGENTS 6) when
 * that is not found on the line, or when the spelling occurs more than once
 * in the file -- a redeclared name (`let g=1;` ... `let g=2;`), or the same
 * spelling elsewhere, where the edit would not say which declaration. */
static int let_mut_fix(const char *src, const Node *decl, char *fix, size_t fsz) {
    if (!src || !decl || decl->kind != NODE_BIND_STMT) return 0;
    const char *s = src + decl->start;
    if (strncmp(s, "let", 3) != 0 || !(s[3] == ' ' || s[3] == '\t')) return 0;
    int k = 3;
    while (s[k] && s[k] != '=' && s[k] != '\n' && s[k] != ';' && k < 200) k++;
    if (s[k] != '=') return 0;
    char sp[208]; memcpy(sp, s, (size_t)k + 1); sp[k + 1] = '\0';
    int occ = 0;
    for (const char *p = strstr(src, sp); p; p = strstr(p + 1, sp)) occ++;
    if (occ != 1) return 0;
    snprintf(fix, fsz, "change '%s' to '%smut.' to make it mutable", sp, sp);
    return 1;
}
/* lex_binder_rec — the node that binds `nm` lexically at `use` (a NODE_PARAM,
 * NODE_LOOP_INIT, NODE_MATCH_ARM, or a NODE_BIND_STMT / NODE_MUT_BIND_STMT),
 * innermost scope first and, within one statement list, the NEAREST earlier
 * `let` (a same-scope rebinding replaces the earlier one).  NULL when no
 * enclosing scope inside `a` binds it.  `*found` reports whether `use` is
 * inside `a` at all. */
static const Node *lex_binder_rec(const Node *a, const char *src, const Node *use,
                                  const char *nm, int nl, int *found) {
    if (!a) return NULL;
    if (a == use) { *found = 1; return NULL; }
    for (int i = 0; i < a->child_count; i++) {
        int f = 0;
        const Node *b = lex_binder_rec(a->children[i], src, use, nm, nl, &f);
        if (!f) continue;
        *found = 1;
        if (b) return b;
        /* children[i] holds `use`: is the name bound at this level? */
        for (int j = i - 1; j >= 0; j--) {
            const Node *st = a->children[j];
            if (st && (st->kind == NODE_BIND_STMT || st->kind == NODE_MUT_BIND_STMT)
                && st->child_count > 0 && ident_same(st->children[0], src, nm, nl))
                return st;
        }
        if (a->kind == NODE_MATCH_ARM && i == 2 && a->child_count > 1
            && ident_same(a->children[1], src, nm, nl)) return a;
        if (a->kind == NODE_LOOP_STMT && i > 0 && a->children[0]
            && loop_init_declares(a->children[0])
            && a->children[0]->child_count > 0
            && ident_same(a->children[0]->children[0], src, nm, nl))
            return a->children[0];
        if (a->kind == NODE_FUNC_DECL || a->kind == NODE_CLOSURE)
            for (int j = 0; j < a->child_count; j++) {
                const Node *pc = a->children[j];
                if (pc && pc->kind == NODE_PARAM && pc->child_count > 0
                    && ident_same(pc->children[0], src, nm, nl)) return pc;
            }
        return NULL;
    }
    return NULL;
}
static const Node *tk_binder_at(const Node *root, const char *src, const Node *use,
                                const char *name, int nlen, const Node *anchor) {
    int found = 0;
    if (!root || !src || !use || !name || nlen <= 0) return NULL;
    const Node *b = lex_binder_rec(root, src, use, name, nlen, &found);
    if (found || !anchor) return b;
    /* `use` is not in the tree: an interpolation's sub-parse.  Ask at the
     * string literal that holds it. */
    return lex_binder_rec(root, src, anchor, name, nlen, &found);
}
/*
 * local_in_force (127.169, 127.196) — the local `let`/`mut`/loop binding of
 * `name` in force at `use`, or NULL when the name there means a module
 * declaration (or a parameter / `mt` arm binding, which callers ask about
 * separately).
 *
 * Lexical, like name resolution (docs/spec/semantics.md §4.1, §4.5): the
 * innermost enclosing scope that binds the name answers, and within one
 * statement list the nearest earlier `let`.  A `let` in a block that has
 * closed is out of scope, so after
 *
 *     f=sum(..)..;  if(c){let sum=fn..;};  sum(a)
 *
 * `sum` is the module function again.  Until 127.196 this followed the
 * emitter's one flat locals table per function, where the closed block's
 * `let` stayed in force; the emitter now ends a block's bindings with the
 * block (llvm.c NODE_STMT_LIST), so both stages scope the same way.
 */
/* closure_between — 1 when a NODE_CLOSURE inside `root` contains `n`. */
static int closure_between(const Node *root, const Node *n) {
    if (!root || root == n) return 0;
    for (int i = 0; i < root->child_count; i++) {
        const Node *c = root->children[i];
        if (!c || !node_contains(c, n)) continue;
        if (c->kind == NODE_CLOSURE) return 1;
        return closure_between(c, n);
    }
    return 0;
}

/*
 * in_tree_use (127.221) — the node that stands for `use` in the function
 * tree.  check_interp_composites infers each `\(..)` from a fresh sub-parse
 * whose nodes are re-homed onto the real source but are NOT in the tree, so
 * every node_contains() test below answered "no" for them: a closure or an
 * `mt` arm body never contained an interpolated use.  Measured on main
 * (8f4a843): `mt r{$ok:t io.println("\(t.upper())")};let t=@("x")` drew a
 * false E4036 — the arm binding was skipped and the later array `let` was
 * found instead.  The literal holding the interpolation is in the tree and is
 * at the same place, so it answers for the use.  find_binding_before, which
 * has no Ctx, anchors on its own (tree_anchor_rec).
 */
static const Node *in_tree_use(const Ctx *cx, const Node *use) {
    if (!use || !cx->interp_host) return use;
    const Node *root = cx->fn_node ? cx->fn_node : cx->root;
    if (root && !node_contains(root, use)) return cx->interp_host;
    return use;
}

/* is_param where `use` stands: 0 when a local binding shadows it (127.751). */
static int is_param_at(const Ctx *cx, const char *name, int nlen, const Node *use) {
    if (!is_param(cx, name, nlen)) return 0;
    const Node *b = tk_binder_at(cx->fn_node, cx->src, in_tree_use(cx, use), name, nlen, NULL);
    return !b || b->kind == NODE_PARAM;
}

/* 127.786: which binding a name means at a use is a walk of the whole function,
 * and the same question is asked again for every assignment that is judged: the
 * check of n assignments to one `mut` took time in n^3 (85 s for 1,200).  Each
 * answer is kept, by what was asked: the tree does not change while it is
 * checked.  An interpolation's sub-parse is not in the tree and is asked anew. */
enum { BM_LOCAL = 1, BM_BINDING, BM_BEFORE };
typedef struct { const Node *root, *use, *ans; const char *name; int nlen, what; } BindAns;
struct BindMemo { BindAns *a; int n, cap; };
static size_t bind_hash(const Node *root, const Node *use, const char *name, int nlen, int what) {
    size_t h = ((size_t)use >> 4) * 31 + ((size_t)root >> 4) + (size_t)what;
    for (int i = 0; i < nlen; i++) h = h * 31 + (unsigned char)name[i];
    return h * 2654435761u;
}
/* The slot that holds the answer, or a free one (ans unset, use NULL); NULL when
 * nothing can be kept. */
static BindAns *bind_slot(const Ctx *cx, const Node *root, const Node *use,
                          const char *name, int nlen, int what) {
    struct BindMemo *m = cx->bmemo;
    if (!m || !use || cx->interp_host) return NULL;
    if (m->n * 2 >= m->cap) {
        int cap = m->cap ? m->cap * 2 : 256;
        if (cap > (1 << 24)) return NULL;
        BindAns *a = (BindAns *)arena_alloc(cx->env->arena, cap * (int)sizeof *a);
        if (!a) return NULL;
        memset(a, 0, (size_t)cap * sizeof *a);
        for (int i = 0; i < m->cap; i++) {
            const BindAns *o = &m->a[i];
            if (!o->use) continue;
            size_t j = bind_hash(o->root, o->use, o->name, o->nlen, o->what) % (size_t)cap;
            while (a[j].use) j = (j + 1) % (size_t)cap;
            a[j] = *o;
        }
        m->a = a; m->cap = cap;
    }
    size_t i = bind_hash(root, use, name, nlen, what) % (size_t)m->cap;
    for (; m->a[i].use; i = (i + 1) % (size_t)m->cap) {
        const BindAns *o = &m->a[i];
        if (o->use == use && o->root == root && o->what == what && o->nlen == nlen
            && memcmp(o->name, name, (size_t)nlen) == 0) break;
    }
    return &m->a[i];
}
static const Node *bind_keep(const Ctx *cx, BindAns *x, const Node *root, const Node *use,
                             const char *name, int nlen, int what, const Node *ans) {
    char *nm = x ? (char *)arena_alloc(cx->env->arena, nlen + 1) : NULL;
    if (nm) {
        memcpy(nm, name, (size_t)nlen); nm[nlen] = 0;
        x->root = root; x->use = use; x->ans = ans; x->name = nm; x->nlen = nlen; x->what = what;
        cx->bmemo->n++;
    }
    return ans;
}
static const Node *binding_before(const Ctx *cx, const char *name, int nlen, const Node *use) {
    BindAns *x = bind_slot(cx, cx->fn_node, use, name, nlen, BM_BEFORE);
    if (x && x->use) return x->ans;
    return bind_keep(cx, x, cx->fn_node, use, name, nlen, BM_BEFORE,
                     find_binding_before(cx->fn_node, cx->src, name, nlen, use));
}

static const Node *local_in_force_walk(const Ctx *cx, const char *name, int nlen,
                                       const Node *use);
static const Node *local_in_force(const Ctx *cx, const char *name, int nlen,
                                  const Node *use) {
    if (!cx->fn_node || !use) return NULL;
    BindAns *x = bind_slot(cx, cx->fn_node, use, name, nlen, BM_LOCAL);
    if (x && x->use) return x->ans;
    return bind_keep(cx, x, cx->fn_node, use, name, nlen, BM_LOCAL,
                     local_in_force_walk(cx, name, nlen, use));
}
static const Node *local_in_force_walk(const Ctx *cx, const char *name, int nlen,
                                       const Node *use) {
    use = in_tree_use(cx, use);
    const Node *b = tk_binder_at(cx->fn_node, cx->src, use, name, nlen, NULL);
    if (b && (b->kind == NODE_BIND_STMT || b->kind == NODE_MUT_BIND_STMT
              || b->kind == NODE_LOOP_INIT)) return b;
    return NULL;
}

/*
 * cast_src_nonneg (127.189 / 127.204) — 1 when the i64 operand of an
 * `as u64` cast is provably non-negative, so W1001 "lossy cast" is false:
 *
 *   * an integer literal.  The grammar has no negative literal — `-1` is a
 *     unary minus over `1` — so every NODE_INT_LIT is >= 0 (`args.get(1 as
 *     u64)`, 127.204);
 *   * a loop counter `lp(let v=<literal>;..;v=v+<literal>)` that nothing else
 *     in the function assigns: it starts >= 0 and only ever grows (127.189).
 *     Reaching a negative value would take 2^63 / step iterations of the
 *     loop, and the step is the only write.  A parameter or `mt` arm binding
 *     of the same name answers first in infer(), so either one disqualifies.
 *
 * Anything else — a computed value, a `let`, a counter with a non-literal
 * start or step, or one the body also assigns — keeps the warning.
 */
static const Node *parent_of(const Node *r, const Node *n) {
    if (!r) return NULL;
    for (int i = 0; i < r->child_count; i++) {
        if (r->children[i] == n) return r;
        const Node *p = parent_of(r->children[i], n);
        if (p) return p;
    }
    return NULL;
}
static int assigns_name(const Node *r, const char *src, const Node *id,
                        const Node *except) {
    if (!r) return 0;
    if (r != except && (r->kind == NODE_ASSIGN_STMT
                        || (r->kind == NODE_LOOP_INIT && r->op != TK_KW_LET))
        && r->child_count > 0 && r->children[0]
        && r->children[0]->tok_len == id->tok_len
        && memcmp(src + r->children[0]->tok_start, src + id->tok_start,
                  (size_t)id->tok_len) == 0) return 1;
    for (int i = 0; i < r->child_count; i++)
        if (assigns_name(r->children[i], src, id, except)) return 1;
    return 0;
}
static int same_ident(const char *src, const Node *a, const Node *b) {
    return a && b && a->kind == NODE_IDENT && a->tok_len == b->tok_len
        && memcmp(src + a->tok_start, src + b->tok_start, (size_t)a->tok_len) == 0;
}
static int cast_src_nonneg(Ctx *cx, const Node *e) {
    if (!e) return 0;
    if (e->kind == NODE_INT_LIT) return 1;
    if (e->kind != NODE_IDENT || !cx->fn_node) return 0;
    const char *nm = cx->src + e->tok_start;
    int nl = e->tok_len;
    if (is_param_at(cx, nm, nl, e)) return 0;
    if (cx->armb_count > 0 && arm_bind_lookup(cx, nm, nl, e)) return 0;
    const Node *bn = find_binding_before(cx->fn_node, cx->src, nm, nl, e);
    /* 127.230 item 2: an immutable `let left=0` is now typed i64, so
     * `left as u64` reached the lossy-cast test; its value is the literal
     * (corpus P3-MIG-P2-A-A-ARR-0011v7). */
    if (bn && bn->kind == NODE_BIND_STMT && bn->child_count == 2
        && bn->children[1] && bn->children[1]->kind == NODE_INT_LIT) return 1;
    if (!bn || bn->kind != NODE_LOOP_INIT || bn->op != TK_KW_LET
        || bn->child_count < 2 || !bn->children[1]
        || bn->children[1]->kind != NODE_INT_LIT) return 0;
    const Node *lp = parent_of(cx->fn_node, bn);
    if (!lp || lp->kind != NODE_LOOP_STMT || lp->child_count < 3) return 0;
    const Node *step = lp->children[2];
    if (!step || step->kind != NODE_ASSIGN_STMT || step->child_count < 2
        || !same_ident(cx->src, step->children[0], e)) return 0;
    const Node *rhs = step->children[1];
    if (!rhs || rhs->kind != NODE_BINARY_EXPR || rhs->op != TK_PLUS
        || rhs->child_count < 2) return 0;
    const Node *x = rhs->children[0], *y = rhs->children[1];
    if (!((same_ident(cx->src, x, e) && y && y->kind == NODE_INT_LIT)
          || (same_ident(cx->src, y, e) && x && x->kind == NODE_INT_LIT)))
        return 0;
    return !assigns_name(cx->fn_node, cx->src, e, step);
}

/*
 * contains_ptr — return 1 if the type tree contains TY_PTR at any depth.
 *
 * Used to enforce the E2010 rule: pointer types (*T) are only valid in
 * extern (bodyless) function declarations.  If a function has a body
 * (i.e. is not extern), any parameter or return type containing *T is
 * rejected.  This function recurses through ->elem to catch nested
 * pointers like [*T] or **T.
 */
static int contains_ptr(const Type *t) {
    if (!t) return 0;
    if (t->kind == TY_PTR) return 1;
    if (t->elem && contains_ptr(t->elem)) return 1;
    return 0;
}

/*
 * resolve_type — convert a type-annotation AST node into a Type*.
 *
 * This function handles all forms of type syntax in Profile 1:
 *
 *   Primitive names:  "void", "bool", "i64", "u64", "f64", "str"
 *     Looked up by string comparison and mapped to the corresponding
 *     TY_* kind.
 *
 *   NODE_PTR_TYPE:  *T
 *     Creates TY_PTR with ->elem = resolve_type(child[0]).
 *
 *   NODE_ARRAY_TYPE:  [T]
 *     Creates TY_ARRAY with ->elem = resolve_type(child[0]).
 *
 *   NODE_MAP_TYPE:  [K:V]
 *     Creates TY_MAP with ->elem = key type and ->field_types[0] = value
 *     type.
 *
 *   User-defined type names (structs):
 *     Looked up in the module scope via tc_lookup.  If found and the
 *     definition is a NODE_TYPE_DECL (T= keyword), builds a TY_STRUCT
 *     with field names and types extracted from the declaration's
 *     NODE_FIELD children.
 *
 * Returns TY_UNKNOWN if the node is NULL or the type name is not
 * recognised — this prevents cascading errors.
 */
/* ── Imported .tki struct layouts (story 127.66) ───────────────────────
 *
 * `seed_predefined()` in names.c registered an imported type's *name* so
 * `$ookecfg` parsed, but nothing carried its fields across the boundary, so
 * resolve_type() returned TY_UNKNOWN and NODE_FIELD_EXPR's E4025 check —
 * which requires TY_STRUCT — never ran.  `cfg.logaccess` on a .tki-imported
 * type therefore type-checked clean and codegen lowered the unknown field to
 * struct slot 0 (struct_field_index returns 0 for not-found), reading a
 * neighbouring field's bytes: a type-safety hole, not a missing diagnostic.
 *
 * names.c now records the `"kind":"type"` records; these two helpers turn one
 * into the same TY_STRUCT a local `t=` declaration would produce.
 * ──────────────────────────────────────────────────────────────────────── */

/* tki_scalar_type — a .tki type spelling that names a built-in scalar. */
static Type *tki_scalar_type(Arena *A, const char *s) {
    if (!s || !*s) return NULL;
    if (!strcmp(s,"void")) return mk_type(A,TY_VOID);
    if (!strcmp(s,"bool")) return mk_type(A,TY_BOOL);
    if (!strcmp(s,"str") ) return mk_type(A,TY_STR);
    if (!strcmp(s,"i64") ) return mk_type(A,TY_I64);
    if (!strcmp(s,"u64") ) return mk_type(A,TY_U64);
    if (!strcmp(s,"f64") ) return mk_type(A,TY_F64);
    if (!strcmp(s,"f32") ) return mk_type(A,TY_F32);
    if (!strcmp(s,"i8")  ) return mk_type(A,TY_I8);
    if (!strcmp(s,"i16") ) return mk_type(A,TY_I16);
    if (!strcmp(s,"i32") ) return mk_type(A,TY_I32);
    if (!strcmp(s,"u8")  ) return mk_type(A,TY_U8);
    if (!strcmp(s,"u16") ) return mk_type(A,TY_U16);
    if (!strcmp(s,"u32") ) return mk_type(A,TY_U32);
    if (!strcmp(s,"byte")||!strcmp(s,"Byte")) return mk_type(A,TY_U8);
    return NULL;
}

/*
 * imported_struct_type — the TY_STRUCT for a type declared in an imported
 * .tki, or NULL when `tname` is not such a type.
 *
 * Sum types are deliberately excluded: their .tki "fields" are variant tags,
 * not struct members, and handing them to the checker as a TY_STRUCT would
 * route them into the E4010 variant-exhaustiveness path from the far side of
 * an import.  They stay TY_UNKNOWN, exactly as before this story.
 *
 * A field whose .tki spelling is a collection (`[T]`, `@(...)`) or another
 * module's qualified type keeps TY_UNKNOWN — the field *name* is what E4025
 * needs, and leaving those types unknown keeps the change to the hole.
 * Exceptions: a generated user interface's `[T]` / `[K:V]` (127.226), a
 * std array of str/bool/f64 to any depth (127.333, repr_payload_type), a std
 * array of std records (127.335) and a std map of scalars (127.336).
 * `depth` caps the recursion for a type whose field names its own type.
 */
static Type *imported_struct_type(Ctx *cx, const char *tname, int depth);
/* 127.226: a generated .tki type spelling (ir.c) of `len` bytes — a scalar,
 * `[T]`, `[K:V]` (nested to any depth the spelling carries, bounded by
 * `depth`), or an imported struct name.  NULL for anything else, so an
 * unrecognised spelling stays TY_UNKNOWN as before. */
static Type *tki_compound_type(Ctx *cx, const char *s, size_t len, int depth);
static Type *mk_func_sig(Ctx *cx, int np, Type **pts, Type *ret);   /* 124.0c */
static Type *nominal_leaf(Ctx *cx, const char *nm);   /* 127.714 */
static const Type *judged(Ctx *cx, const Node *n, const Type *t);   /* 127.714 */
static Type *nominal_spell(Ctx *cx, const char *sp);
static int shape_unknown(const Type *t, int depth);
static int names_a_type(const Type *t, int depth);
static const Node *if_branch_tail_expr(const Node *br);
/* 127.377: a function type as --emit-interface spells it since 127.376,
 * `(P1;P2):R` (`():R` for none) -- the same TY_FUNC signature func_type_sig
 * builds for a function type written in this module, so a function-typed
 * field, parameter or return of another module is checked and called as one
 * declared here.  Left unknown, `let g=l.getf(); g(4)` lowered the call as
 * its argument and `l.ap(1;20)` passed an integer where a function is called.
 * A part this reader cannot type (another module's qualified type, a sum)
 * is TY_UNKNOWN, matching anything, as in a local signature.  Anything that
 * is not the whole shape -- the bare "(" a pre-127.376 interface wrote --
 * is NULL, so it stays untyped as before. */
static Type *tki_func_type(Ctx *cx, const char *b, size_t len, int depth) {
    Arena *A = cx->env->arena;
    size_t close = 0; int pd = 0, bd = 0;
    for (size_t i = 0; i < len; i++) {
        if (b[i] == '[') bd++;
        else if (b[i] == ']') bd--;
        else if (b[i] == '(') pd++;
        else if (b[i] == ')' && --pd == 0) { close = i; break; }
        if (bd < 0 || pd < 0) return NULL;
    }
    if (!close || bd != 0 || close + 2 >= len || b[close + 1] != ':') return NULL;
    int np = 0;
    if (close > 1) {
        np = 1; pd = bd = 0;
        for (size_t i = 1; i < close; i++) {
            if (b[i] == '[') bd++; else if (b[i] == ']') bd--;
            else if (b[i] == '(') pd++; else if (b[i] == ')') pd--;
            else if (b[i] == ';' && !pd && !bd) np++;
        }
    }
    Type **pts = np > 0 ? (Type **)arena_alloc(A, (size_t)np * sizeof(Type *)) : NULL;
    if (np > 0 && !pts) return NULL;
    size_t st = 1; int k = 0; pd = bd = 0;
    for (size_t i = 1; i <= close && np > 0; i++) {
        if (i < close) {
            if (b[i] == '[') bd++; else if (b[i] == ']') bd--;
            else if (b[i] == '(') pd++; else if (b[i] == ')') pd--;
        }
        if (i == close || (b[i] == ';' && !pd && !bd)) {
            Type *pt = i > st ? tki_compound_type(cx, b + st, i - st, depth + 1) : NULL;
            pts[k++] = pt ? pt : mk_type(A, TY_UNKNOWN);
            st = i + 1;
        }
    }
    size_t rs = close + 2, re = len;
    if (cx->nominal)                          /* 127.714: `(T):R!E` */
        for (size_t i = rs; i < len && re == len; i++) if (b[i] == '!') re = i;
    Type *rt = tki_compound_type(cx, b + rs, re - rs, depth + 1);
    if (re < len && re + 1 < len) {
        Type *u = mk_type(A, TY_ERROR_TYPE);
        if (!u) return NULL;
        u->elem = rt ? rt : mk_type(A, TY_UNKNOWN);
        u->name = ty_intern(A, b + re + 1);
        rt = u;
    }
    return mk_func_sig(cx, np, pts, rt ? rt : mk_type(A, TY_UNKNOWN));
}
static Type *tki_compound_type(Ctx *cx, const char *s, size_t len, int depth) {
    Arena *A = cx->env->arena;
    char b[128];
    if (!s || len == 0 || len >= sizeof b || depth > 6) return NULL;
    memcpy(b, s, len); b[len] = '\0';
    Type *t = tki_scalar_type(A, b);
    if (t) return t;
    if (b[0] == '(') return tki_func_type(cx, b, len, depth);   /* 127.377 */
    if (b[0] != '[') {
        if (strchr(b, '!') || strchr(b, '.') || strchr(b, ':') ||
            strchr(b, ']')) return NULL;
        Type *ist = imported_struct_type(cx, b, depth);
        return ist || !cx->nominal ? ist : nominal_leaf(cx, b);
    }
    if (len < 3 || b[len - 1] != ']') return NULL;
    /* the ':' of a map is the one at bracket depth 1 */
    size_t colon = 0; int d = 0, pd = 0;
    for (size_t i = 0; i < len; i++) {
        if (b[i] == '[') d++;
        else if (b[i] == ']') d--;
        /* 127.377: a function type's own ':' -- inside its parentheses, or
         * the one after them -- is no map's: `[(i64):i64]` is an array. */
        else if (b[i] == '(') pd++;
        else if (b[i] == ')') pd--;
        else if (b[i] == ':' && d == 1 && !pd && b[i - 1] != ')' && !colon) colon = i;
    }
    if (d != 0) return NULL;
    if (!colon) {
        Type *el = tki_compound_type(cx, s + 1, len - 2, depth + 1);
        Type *at = el ? mk_type(A, TY_ARRAY) : NULL;
        if (!at) return NULL;
        at->elem = el;
        return at;
    }
    Type *kt = tki_compound_type(cx, s + 1, colon - 1, depth + 1);
    Type *vt = tki_compound_type(cx, s + colon + 1, len - colon - 2, depth + 1);
    Type *mt = (kt && vt) ? mk_type(A, TY_MAP) : NULL;
    Type **fts = mt ? (Type **)arena_alloc(A, (int)sizeof(Type *)) : NULL;
    if (!mt || !fts) return NULL;
    mt->elem = kt;
    mt->field_count = 1;
    mt->field_types = fts;
    fts[0] = vt;
    return mt;
}

static Type *repr_payload_type(Ctx *cx, const char *sp);   /* 127.297 */
/* 127.333: `sp` is `[`^n T `]`^n (n >= 1) with T one of str, bool, f64 --
 * an array spelling repr_payload_type adopts that names no struct, so the
 * check below cannot recurse through a std record's own type. */
static int repr_array_spelling(const char *sp) {
    size_t n = 0, len = sp ? strlen(sp) : 0;
    while (n < len && sp[n] == '[') n++;
    if (n == 0 || n > 6 || len < 2 * n) return 0;
    for (size_t i = len - n; i < len; i++) if (sp[i] != ']') return 0;
    size_t il = len - 2 * n;
    const char *in = sp + n;
    return (il == 3 && (!strncmp(in, "str", 3) || !strncmp(in, "f64", 3))) ||
           (il == 4 && !strncmp(in, "bool", 4));
}

/* 127.335: `sp` is `[`^n NAME `]`^n (1 <= n <= 6) with NAME a bare
 * identifier -- the spelling of a std array field whose elements are records
 * (`kmeansmodel.centroids` "[centroid]").  NAME is copied to `out`; returns n,
 * or 0 for any other spelling. */
static int struct_array_spelling(const char *sp, char *out, size_t osz) {
    size_t n = 0, len = sp ? strlen(sp) : 0;
    while (n < len && sp[n] == '[') n++;
    if (n == 0 || n > 6 || len <= 2 * n) return 0;
    for (size_t i = len - n; i < len; i++) if (sp[i] != ']') return 0;
    size_t il = len - 2 * n;
    if (il >= osz) return 0;
    for (size_t i = 0; i < il; i++) {
        char ch = sp[n + i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '_' || ch == TID_SEP)) return 0;
    }
    memcpy(out, sp + n, il); out[il] = '\0';
    return (int)n;
}

/* 127.336: `sp` is `[K:V]` with K and V scalar spellings (`tmplvars.entries`
 * "[str:str]") -- a std map field tki_compound_type can type without naming
 * a record. */
static int scalar_map_spelling(Arena *A, const char *sp) {
    size_t len = sp ? strlen(sp) : 0;
    char b[64];
    if (len < 5 || len >= sizeof b || sp[0] != '[' || sp[len - 1] != ']')
        return 0;
    memcpy(b, sp + 1, len - 2); b[len - 2] = '\0';
    char *colon = strchr(b, ':');
    if (!colon || strchr(colon + 1, ':') || strpbrk(b, "[]")) return 0;
    *colon = '\0';
    return tki_scalar_type(A, b) && tki_scalar_type(A, colon + 1);
}

/* 127.335 / 127.424: `sp` spells a std array of std records (`[centroid]`,
 * `[dbrow]`, nested to the depth struct_array_spelling allows): each glue
 * hands toke an array of record pointers laid out as the element's .tki.
 * The element must itself be a std non-sum record; `depth` bounds a record
 * whose field names its own type.  NULL for any other spelling. */
static Type *std_record_array_type(Ctx *cx, const char *sp, int depth) {
    char en[64];
    int an = struct_array_spelling(sp, en, sizeof en);
    if (!an) return NULL;
    const ImportedType *et = imported_type_lookup(cx->env->names, en);
    Type *el = (et && et->is_std && !et->is_sum)
             ? imported_struct_type(cx, en, depth + 1) : NULL;
    for (; el && an > 0; an--) {
        Type *at = mk_type(cx->env->arena, TY_ARRAY);
        if (!at) return NULL;
        at->elem = el;
        el = at;
    }
    return el;
}

static Type *imported_struct_from(Ctx *cx, const ImportedType *it, int depth);
static Type *imported_struct_type(Ctx *cx, const char *tname, int depth) {
    if (!tname || !*tname || !cx->env->names) return NULL;
    return imported_struct_from(cx, imported_type_lookup(cx->env->names, tname),
                                depth);
}
static Type *imported_struct_from(Ctx *cx, const ImportedType *it, int depth) {
    Arena *A = cx->env->arena;
    if (!it || it->is_sum) return NULL;
    Type *st = mk_type(A, TY_STRUCT);
    if (!st) return NULL;
    /* it->name and it->field_names are already interned in the NameEnv arena,
     * which outlives the checker; reuse them rather than re-interning `tname`
     * (a caller stack buffer, which ty_intern hands straight back when the
     * arena is exhausted — a dangling pointer the analyser flags). */
    st->name = it->name;
    if (it->field_count > 0 && it->field_names) {
        st->field_names = (const char **)arena_alloc(
            A, (size_t)it->field_count * sizeof(char *));
        st->field_types = (Type **)arena_alloc(
            A, (size_t)it->field_count * sizeof(Type *));
        if (st->field_names && st->field_types) {
            st->field_count = it->field_count;
            for (int i = 0; i < it->field_count; i++) {
                st->field_names[i] = it->field_names[i]
                                   ? it->field_names[i] : "";
                const char *sp = it->field_types ? it->field_types[i] : NULL;
                Type *ft = tki_scalar_type(A, sp);
                /* 127.226: `[T]` / `[K:V]` from a generated user interface.
                 * Left TY_UNKNOWN, a map field of an imported struct lowered
                 * `.set` / `.len` / `.contains` as the array glue. */
                if (!ft && sp && sp[0] == '[' && !it->is_std)
                    ft = tki_compound_type(cx, sp, strlen(sp), depth + 1);
                /* 127.377: a function-typed field, `(i64):i64`.  Left
                 * unknown, `let c=r.cb; c(4)` lowered as its argument. */
                if (!ft && sp && sp[0] == '(' && !it->is_std)
                    ft = tki_compound_type(cx, sp, strlen(sp), depth + 1);
                /* 127.333: a std record's array field whose innermost
                 * element is str/bool/f64 (`httpresp.headers` "[[str]]",
                 * `row.vals` "[f64]") takes the repr_payload_type rule the
                 * other interface edges use (127.297 / 127.308).  Left
                 * unknown, `let a=r.headers.get(1); \(a.get(0))` printed
                 * the string's address.  [byte] and maps of non-scalars
                 * stay unknown, as for 127.226. */
                if (!ft && sp && sp[0] == '[' && it->is_std &&
                    repr_array_spelling(sp))
                    ft = repr_payload_type(cx, sp);
                /* 127.335: a std array of std records (`[centroid]`,
                 * `[dataset]`, `[toolparam]`, `[svgelem]`, `[canvasop]`):
                 * each glue hands toke an array of record pointers laid out
                 * as the element's .tki.  Left unknown, a nested read
                 * `km.centroids.get(0).center.get(1)` printed the f64's
                 * bits.  The element must itself be a std record, and
                 * `depth` bounds a record whose field names its own type. */
                if (!ft && sp && sp[0] == '[' && it->is_std && depth < 4)
                    ft = std_record_array_type(cx, sp, depth);
                /* 127.336: a std map of scalars (`tmplvars.entries`
                 * "[str:str]", a toke map handle in TkTmplVarsRec). */
                if (!ft && sp && sp[0] == '[' && it->is_std &&
                    scalar_map_spelling(A, sp))
                    ft = tki_compound_type(cx, sp, strlen(sp), depth + 1);
                if (!ft && sp && *sp && depth < 4 && sp[0] != '[' &&
                    sp[0] != '@' && !strchr(sp, '!') && !strchr(sp, '.'))
                    ft = imported_struct_type(cx, sp, depth + 1);
                st->field_types[i] = ft ? ft : mk_type(A, TY_UNKNOWN);
            }
        }
    }
    return st;
}

/* 127.697: this module's declaration of type `nm`, or NULL.  A variant of a
 * sum is in the same scope under its own name (names.c), ahead of a type that
 * shares it: `t=$b{..}; t=$tr{$a:i64;$b:i64}` hid $b, and nothing of type $b
 * was judged.  Where a type stands, only a type answers. */
static const Decl *type_decl_named(Ctx *cx, const char *nm) {
    const Scope *ms = cx->env->names ? cx->env->names->module_scope : NULL;
    size_t len = strlen(nm);
    for (const Scope *s = ms; s; s = s->parent)
        for (const Decl *d = s->head; d; d = d->next)
            if (d->kind == DECL_TYPE && d->def_node && d->def_node->kind == NODE_TYPE_DECL
                && (size_t)d->name_len == len && !memcmp(d->name, nm, len)) return d;
    return NULL;
}
static Type *func_type_sig(Ctx *cx, const Node *n);   /* 124.0c item 2 */
static Type *imported_sum_param_type(Ctx *cx, const char *ps);   /* 127.382 */
static Type *resolve_return_spec(Ctx *cx, const Node *rspec);   /* 127.570 */
static Type *resolve_type(Ctx *cx, const Node *n) {
    if (!n) return mk_type(cx->env->arena, TY_UNKNOWN);
    char nb[128]; TOKSTR(nb, cx->src, n);
    if (n->kind == NODE_PTR_TYPE) {
        Type *t = mk_type(cx->env->arena, TY_PTR);
        if (t && n->child_count > 0) t->elem = resolve_type(cx, n->children[0]);
        return t ? t : mk_type(cx->env->arena, TY_UNKNOWN);
    }
    if (n->kind == NODE_ARRAY_TYPE) {
        Type *at = mk_type(cx->env->arena, TY_ARRAY);
        if (at && n->child_count > 0) at->elem = resolve_type(cx, n->children[0]);
        return at ? at : mk_type(cx->env->arena, TY_UNKNOWN);
    }
    if (n->kind == NODE_MAP_TYPE) {
        Type *mt = mk_type(cx->env->arena, TY_MAP);
        if (!mt) return mk_type(cx->env->arena, TY_UNKNOWN);
        if (n->child_count > 0) mt->elem = resolve_type(cx, n->children[0]);
        if (n->child_count > 1) {
            mt->field_count = 1;
            mt->field_types = (Type **)arena_alloc(cx->env->arena, (int)sizeof(Type *));
            if (mt->field_types) mt->field_types[0] = resolve_type(cx, n->children[1]);
        }
        return mt;
    }
    if (n->kind == NODE_FUNC_TYPE) return func_type_sig(cx, n);   /* 124.0c item 2 */
    /* 127.570 (ADR-0017 D4.1): `sc():T` / `sc():T!E`.  The node's children
     * are laid out as a return spec's (T, then E for a fallible task), so the
     * result type is read exactly as a function's is.  Where the type may be
     * written is sc_rules' (E4083), not this function's. */
    if (n->kind == NODE_SC_TYPE) {
        Type *ht = mk_type(cx->env->arena, TY_TASK);
        if (!ht) return mk_type(cx->env->arena, TY_UNKNOWN);
        ht->elem = n->child_count > 0 ? resolve_return_spec(cx, n)
                                      : mk_type(cx->env->arena, TY_UNKNOWN);
        return ht;
    }
    if (strcmp(nb,"void")==0) return mk_type(cx->env->arena, TY_VOID);
    if (strcmp(nb,"bool")==0) return mk_type(cx->env->arena, TY_BOOL);
    if (strcmp(nb,"i64") ==0) return mk_type(cx->env->arena, TY_I64);
    if (strcmp(nb,"u64") ==0) return mk_type(cx->env->arena, TY_U64);
    if (strcmp(nb,"f64") ==0) return mk_type(cx->env->arena, TY_F64);
    if (strcmp(nb,"str") ==0) return mk_type(cx->env->arena, TY_STR);
    if (strcmp(nb,"i8")  ==0) return mk_type(cx->env->arena, TY_I8);
    if (strcmp(nb,"i16") ==0) return mk_type(cx->env->arena, TY_I16);
    if (strcmp(nb,"i32") ==0) return mk_type(cx->env->arena, TY_I32);
    if (strcmp(nb,"u8")  ==0) return mk_type(cx->env->arena, TY_U8);
    if (strcmp(nb,"u16") ==0) return mk_type(cx->env->arena, TY_U16);
    if (strcmp(nb,"u32") ==0) return mk_type(cx->env->arena, TY_U32);
    if (strcmp(nb,"f32") ==0) return mk_type(cx->env->arena, TY_F32);
    /* 127.220 item 4 / 127.230 item 4: lower-case `byte` (the spelling the
     * spec and the .tki use) is u8, so a `[byte]` passed as str reads
     * "got '@(u8)'" rather than "@(?)".  9581802 had to revert this because
     * an integer literal did not narrow to u8 and every `let a:@byte=@(1;2)`
     * became E4031 (C183 case 3); lit_narrows() now accepts those. */
    if (strcmp(nb,"byte")==0||strcmp(nb,"Byte")==0) return mk_type(cx->env->arena, TY_U8);
    /* Built-in $none type: zero-field struct used as the error variant in
     * option types (T!$none).  Reuses existing error-union infrastructure
     * so that match arms work unchanged: expr|{$ok:v v;$none:_ default}.
     * Story 76.1.8 */
    if (strcmp(nb,"none")==0) {
        Type *st = mk_type(cx->env->arena, TY_STRUCT);
        if (st) { st->name = ty_intern(cx->env->arena, "none"); st->field_count = 0; }
        return st ? st : mk_type(cx->env->arena, TY_UNKNOWN);
    }
    const Decl *d = type_decl_named(cx, nb);
    if (d) {
        const Node *decl = d->def_node;
        Type *st = mk_type(cx->env->arena, TY_STRUCT);
        if (!st) return mk_type(cx->env->arena, TY_UNKNOWN);
        const Node *nn = decl->child_count>0?decl->children[0]:NULL;
        if (nn) { char snb[128]; TOKSTR(snb,cx->src,nn); st->name=ty_intern(cx->env->arena,snb); }
        /* 138.13 (T-52): `t=$n{v:i32;c:@$n}` -- resolving field c resolved
         * $n, whose field c resolved $n, ... until the stack overflowed
         * (tkc exit 139 at --check).  A cycle through an array or pointer
         * field is a legal recursive type (a tree node), so the inner
         * reference is answered with the struct's NAME and no field list:
         * types_equal compares structs by name, so the cycle types the same
         * as the outer declaration, and field access on an element resolves
         * the declaration afresh from its own use. */
        {
            for (int ri = 0; ri < cx->resolving_n; ri++)
                if (cx->resolving[ri] == decl) return cx->resolving_ty[ri];
            if (cx->resolving_n >= (int)(sizeof cx->resolving / sizeof cx->resolving[0]))
                return st;
            cx->resolving[cx->resolving_n] = decl;
            cx->resolving_ty[cx->resolving_n++] = st;
        }
        /* Collect NODE_FIELD children — they may be direct children of the
         * TYPE_DECL or wrapped in a NODE_STMT_LIST (from parse_field_list). */
        /* 127.205: no field cap.  A fixed 64-slot array dropped field 65
         * onward, so `--check` reported E4025 "struct 'big' has no field
         * 'f64'" for a field that exists, while codegen (127.190) handles
         * any width.  Count, then size the array to the struct. */
        int fcap=0;
        for (int i=1;i<decl->child_count;i++) {
            const Node *ci=decl->children[i]; if(!ci) continue;
            if (ci->kind==NODE_FIELD) fcap++;
            else if (ci->kind==NODE_STMT_LIST)
                for (int j=0;j<ci->child_count;j++)
                    if (ci->children[j]&&ci->children[j]->kind==NODE_FIELD) fcap++;
        }
        const Node **fields=fcap>0
            ?(const Node**)arena_alloc(cx->env->arena,(size_t)fcap * sizeof(Node*)):NULL;
        int fc=0;
        for (int i=1;fields&&i<decl->child_count;i++) {
            const Node *ci=decl->children[i]; if(!ci) continue;
            if (ci->kind==NODE_FIELD) { if(fc<fcap)fields[fc++]=ci; }
            else if (ci->kind==NODE_STMT_LIST) {
                for (int j=0;j<ci->child_count;j++) {
                    const Node *fj=ci->children[j];
                    if (fj&&fj->kind==NODE_FIELD&&fc<fcap) fields[fc++]=fj;
                }
            }
        }
        if (fc>0) {
            st->field_names=(const char**)arena_alloc(cx->env->arena,(size_t)fc * sizeof(char*));
            st->field_types=(Type**)arena_alloc(cx->env->arena,(size_t)fc * sizeof(Type*));
            if (st->field_names&&st->field_types) {
                st->field_count=fc;
                for (int fi=0;fi<fc;fi++) {
                    const Node *f=fields[fi];
                    char fnb[128]={0};
                    /* NODE_FIELD: tok_start/tok_len = field name, child[0] = type expr */
                    TOKSTR(fnb,cx->src,f);
                    st->field_names[fi]=ty_intern(cx->env->arena,fnb);
                    st->field_types[fi]=f->child_count>0
                        ?resolve_type(cx,f->children[0])
                        :mk_type(cx->env->arena,TY_UNKNOWN);
                }
            }
        }
        cx->resolving_n--;                                   /* 138.13 */
        return st;
    }
    /* 127.66: the name was not declared locally — it may name a type an
     * imported .tki exports.  Without this the checker had no structure for
     * it and every field access on it went unchecked. */
    {
        Type *ist = imported_struct_type(cx, nb, 0);
        if (ist) return ist;
        /* 127.385: the name of a SUM another USER module exports, written
         * as a type in this module (`s:$sh`, `let x:$sh`, `:$sh` return):
         * the type its variant literals and its returned values get
         * (imported_sum_param_type), so a parameter or binding of it is
         * judged as a same-module `$sh` one is -- E4031 in a str slot,
         * E4010 for a match missing a variant.  127.585: a std sum
         * (`e:$fileerr`) is typed the same way, so a value of it is judged
         * for coverage wherever it flows (a `mut.` copy, a user function
         * that returns one), not only where cov_scr_sum follows it. */
        const ImportedType *sit = cx->env->names
            ? imported_type_lookup(cx->env->names, nb) : NULL;
        if (sit && sit->is_sum) {
            Type *sst = imported_sum_param_type(cx, nb);
            if (sst) return sst;
        }
    }
    return mk_type(cx->env->arena, TY_UNKNOWN);
}

/*
 * resolve_return_spec — resolve a NODE_RETURN_SPEC into a Type.
 *
 * A return spec has one or two children:
 *   child[0] = success/result type (always present)
 *   child[1] = error type (optional, present for error-union returns)
 *
 * When only child[0] is present, returns the success type directly.
 * When child[1] is also present, constructs a TY_ERROR_TYPE whose:
 *   ->elem         = the success type T
 *   ->name         = the error struct name (e.g. "MyError")
 *   ->field_count/names/types = copied from the resolved error type
 *
 * This enables error-union return types like "i64!ParseError" where the
 * function may return either an i64 value or a ParseError struct.
 *
 * Returns TY_VOID if rspec is NULL or has no children.
 */
static Type *resolve_return_spec(Ctx *cx, const Node *rspec) {
    Arena *A = cx->env->arena;
    if (!rspec || rspec->child_count < 1) return mk_type(A, TY_VOID);
    Type *success = resolve_type(cx, rspec->children[0]);
    if (rspec->child_count < 2) return success;
    /* Error union: T!Err */
    Type *et = mk_type(A, TY_ERROR_TYPE);
    if (!et) return success;
    et->elem = success;
    Type *err = resolve_type(cx, rspec->children[1]);
    et->name = err ? err->name : NULL;
    /* 127.276: a scalar error type (`T!str`, `T!i64`) keeps its name too:
     * it is part of a function value's signature, and codegen keys the
     * payload a call through the value carries on it. */
    if (err && !err->name && err->kind != TY_UNKNOWN && err->kind != TY_VOID
        && err->kind != TY_ARRAY && err->kind != TY_MAP && err->kind != TY_FUNC
        && err->kind != TY_PTR && err->kind != TY_ERROR_TYPE)
        et->name = type_name(err);
    et->field_count = err ? err->field_count : 0;
    et->field_names = err ? err->field_names : NULL;
    et->field_types = err ? err->field_types : NULL;
    return et;
}

/*
 * ── 124.0c item 2: function values carry their signature ───────────────
 *
 * TY_FUNC used to carry only a return type, and only for a module function
 * named bare.  A call through a function VALUE — a closure-bound local, a
 * `(i64):i64` parameter, a copy, a returned closure — was never checked:
 * `let g=fn(a:i64;b:i64):i64{..}; g(1;2;3;4)` compiled clean, and so did
 * `g("x";2)`.  A TY_FUNC built here also records its parameter types in
 * field_types/field_count and is marked by TY_FUNC_SIG in ->name, so a
 * signature-less TY_FUNC (a module function, whose checks live elsewhere)
 * is told apart from a zero-parameter one.
 */
static const char TY_FUNC_SIG[] = "(fn)";
static int func_has_sig(const Type *t) {
    return t && t->kind == TY_FUNC && t->name == TY_FUNC_SIG;
}
int tk_type_is_fnval(const Type *t) { return func_has_sig(t); }

/*
 * tk_type_identical (131.59) -- STRICT structural identity of two checker
 * types, for `tkc --lint --fix`'s single-use-let inliner.  Unlike
 * types_equal() it never treats TY_UNKNOWN (at any depth) as a wildcard and
 * never equates an opaque handle with an integer: the question is not "may
 * one stand where the other is expected" but "is the inlined expression the
 * same typed value the binding was", and only an answer the checker actually
 * knows may say yes (AGENTS.md section 6).
 */
int tk_type_identical(const Type *a, const Type *b) {
    if (!a || !b) return 0;
    if (a->kind == TY_UNKNOWN || b->kind == TY_UNKNOWN) return 0;
    if (a == b) return 1;
    if (a->kind != b->kind) return 0;
    if ((a->name == NULL) != (b->name == NULL)) return 0;
    if (a->name && a->name != b->name && strcmp(a->name, b->name) != 0) return 0;
    if ((a->elem == NULL) != (b->elem == NULL)) return 0;
    if (a->elem && !tk_type_identical(a->elem, b->elem)) return 0;
    if (a->field_count != b->field_count) return 0;
    for (int i = 0; i < a->field_count; i++) {
        const Type *x = a->field_types ? a->field_types[i] : NULL;
        const Type *y = b->field_types ? b->field_types[i] : NULL;
        if ((x == NULL) != (y == NULL)) return 0;
        if (x && !tk_type_identical(x, y)) return 0;
        const char *xn = a->field_names ? a->field_names[i] : NULL;
        const char *yn = b->field_names ? b->field_names[i] : NULL;
        if ((xn == NULL) != (yn == NULL)) return 0;
        if (xn && xn != yn && strcmp(xn, yn) != 0) return 0;
    }
    return 1;
}
/*
 * 127.374: std_array_mut_ret's "no TY_UNKNOWN anywhere" guard (127.315)
 * asks this, not tk_type_identical(t,t).  Same name and body as Z159's copy
 * (127.373, dd55c69d, beside std_elem_ret); keep exactly one at merge.
 */
/* TY_UNKNOWN anywhere in `t` (tk_type_identical(t,t) cannot say: it
 * answers 1 for the same pointer before looking inside). */
static int tk_type_has_unknown(const Type *t) {
    if (!t || t->kind == TY_UNKNOWN) return 1;
    if (t->elem && tk_type_has_unknown(t->elem)) return 1;
    for (int i = 0; i < t->field_count; i++)
        if (t->field_types && t->field_types[i] && tk_type_has_unknown(t->field_types[i]))
            return 1;
    return 0;
}
static Type *mk_func_sig(Ctx *cx, int np, Type **pts, Type *ret) {
    Type *t = mk_type(cx->env->arena, TY_FUNC);
    if (!t) return NULL;
    t->name = TY_FUNC_SIG; t->elem = ret;
    t->field_count = np; t->field_types = pts;
    return t;
}
/* `(T1;T2):R` */
static Type *func_type_sig(Ctx *cx, const Node *n) {
    Arena *A = cx->env->arena;
    int np = n->child_count > 0 ? n->child_count - 1 : 0;
    Type **pts = np > 0 ? (Type **)arena_alloc(A, (size_t)np * sizeof(Type *)) : NULL;
    if (np > 0 && !pts) return mk_type(A, TY_UNKNOWN);
    for (int i = 0; i < np; i++) pts[i] = resolve_type(cx, n->children[i]);
    Type *ret = n->child_count > 0 ? resolve_type(cx, n->children[n->child_count - 1])
                                   : mk_type(A, TY_UNKNOWN);
    return mk_func_sig(cx, np, pts, ret);
}
/* The signature of a closure literal or a declared function: its NODE_PARAM
 * children and its return spec (none: TY_VOID for a function, TY_UNKNOWN for
 * a closure, whose body type is not declared). */
static Type *params_sig(Ctx *cx, const Node *fn, int is_closure) {
    Arena *A = cx->env->arena;
    int np = 0;
    for (int i = 0; i < fn->child_count; i++)
        if (fn->children[i] && fn->children[i]->kind == NODE_PARAM) np++;
    Type **pts = np > 0 ? (Type **)arena_alloc(A, (size_t)np * sizeof(Type *)) : NULL;
    if (np > 0 && !pts) return mk_type(A, TY_UNKNOWN);
    Type *ret = is_closure ? mk_type(A, TY_UNKNOWN) : mk_type(A, TY_VOID);
    int k = 0;
    for (int i = 0; i < fn->child_count; i++) {
        const Node *ch = fn->children[i];
        if (!ch) continue;
        if (ch->kind == NODE_PARAM)
            pts[k++] = ch->child_count > 1 && ch->children[1]
                     ? resolve_type(cx, ch->children[1]) : mk_type(A, TY_UNKNOWN);
        else if (ch->kind == NODE_RETURN_SPEC && ch->child_count > 0)
            ret = resolve_return_spec(cx, ch);
    }
    return mk_func_sig(cx, np, pts, ret);
}
/* `&alias.f` (127.729): f's record in the interface of the user module `alias`
 * names; NULL for a std module's, whose interface may state less than the
 * runtime takes.  `*mp` is the module's path when it has an interface. */
static const char *import_module_path(Ctx *cx, const char *alias, char *buf, size_t bufsz);
static const ImportedFunc *func_ref_import(Ctx *cx, const Node *n, char *mp, size_t mpsz) {
    mp[0] = '\0';
    if (!n || n->child_count < 1 || !n->children[0] || !cx->env->names) return NULL;
    char ab[128], fb[128], buf[256];
    TOKSTR(ab, cx->src, n); TOKSTR(fb, cx->src, n->children[0]);
    const char *p = import_module_path(cx, ab, buf, sizeof buf);
    if (!p || !strncmp(p, "std.", 4)) return NULL;
    snprintf(mp, mpsz, "%s", p);
    return imported_func_lookup(cx->env->names, ab, fb);
}
/* `&name` of a function of this module, or `&alias.f` of another's. */
static Type *func_ref_sig(Ctx *cx, const Node *n) {
    if (n && n->child_count > 0) {
        char mp[256], sp[1024];
        const ImportedFunc *f = func_ref_import(cx, n, mp, sizeof mp);
        if (!f || f->abi_ret || (f->param_count > 0 && !f->param_types)) return NULL;
        size_t k = (size_t)snprintf(sp, sizeof sp, "(");
        for (int i = 0; i < f->param_count && k < sizeof sp; i++)
            k += (size_t)snprintf(sp + k, sizeof sp - k, "%s%s", i ? ";" : "", f->param_types[i]);
        int fal = f->okret && f->okret[0];
        if (k < sizeof sp)
            k += (size_t)snprintf(sp + k, sizeof sp - k, "):%s%s%s", fal ? f->okret : f->ret ? f->ret : "",
                                  fal ? "!" : "", fal ? (f->errty ? f->errty : "?") : "");
        Type *t = k < sizeof sp ? nominal_spell(cx, sp) : NULL;
        return t && t->kind == TY_FUNC && !shape_unknown(t, 0) ? t : NULL;
    }
    if (!n) return NULL;
    char nb[128]; TOKSTR(nb, cx->src, n);
    Decl *d = tc_lookup(cx->env->names->module_scope, nb, (int)strlen(nb));
    if (!d || !d->def_node || d->def_node->kind != NODE_FUNC_DECL) return NULL;
    return params_sig(cx, d->def_node, 0);
}

/* The innermost binding of `nm` in force at `use`, searched LEXICALLY from
 * `a`: a parameter of an enclosing function or closure, or the latest
 * `let`/`mut` before `use` in an enclosing block.  *kind_out says which
 * (NODE_PARAM / NODE_BIND_STMT / NODE_MUT_BIND_STMT); a loop variable or an
 * `mt` arm binding answers the node with *kind_out = 0 (not a function
 * value).  The walk is lex_binder_rec. */
static const Node *fnval_bind_rec(const Node *a, const char *src, const Node *use,
                                  const char *nm, int nl, int *found) {
    return lex_binder_rec(a, src, use, nm, nl, found);
}
static const Node *in_tree_use(const Ctx *cx, const Node *use);
static const Node *fnval_binding_walk(Ctx *cx, const Node *ident);
static const Node *fnval_binding(Ctx *cx, const Node *ident) {       /* 127.786: kept */
    if (!ident || ident->kind != NODE_IDENT) return NULL;
    const Node *root = cx->fn_node ? cx->fn_node : cx->root;
    BindAns *x = bind_slot(cx, root, ident, "", 0, BM_BINDING);
    if (x && x->use) return x->ans;
    return bind_keep(cx, x, root, ident, "", 0, BM_BINDING, fnval_binding_walk(cx, ident));
}
static const Node *fnval_binding_walk(Ctx *cx, const Node *ident) {
    char nb[128]; TOKSTR(nb, cx->src, ident);
    int found = 0;
    const Node *use = in_tree_use(cx, ident);
    /* 127.469: outside any function (a module-level initialiser, or the
     * body of a module-level closure `let k=fn(p:(i64):i64):i64{<p(4)};`)
     * the lexical search runs from the module root, so the closure's own
     * parameters and locals shadow a module-level `let` of the same name,
     * exactly as they do inside a function.  A flat scan of the module's
     * lets alone judged `p(4)` / a shadowing `ad(..)` against the global
     * (false E4026/E4031) or left it unrecorded (lowered as its argument). */
    const Node *lroot = cx->fn_node ? cx->fn_node : cx->root;
    const Node *b = !lroot ? NULL : fnval_bind_rec(lroot, cx->src, use, nb, (int)strlen(nb), &found);
    if (b || !cx->root) return b;
    /* 127.469: no parameter or local is in force, so the name may be a
     * module-level `let h=fn..;` (declared anywhere: a function body runs
     * after every global is set).  Unrecorded, a call `h(1)` was never
     * judged against h's signature and codegen lowered it as its argument
     * (h(1) returned 1; a zero-argument h failed the build with E9003). */
    for (int i = 0; i < cx->root->child_count; i++) {
        const Node *d = cx->root->children[i];
        const Node *list = (d && d->kind == NODE_MODULE) ? d : NULL;
        int n = list ? list->child_count : 1;
        for (int j = 0; j < n; j++) {
            const Node *st = list ? list->children[j] : d;
            if (st && (st->kind == NODE_BIND_STMT || st->kind == NODE_MUT_BIND_STMT)
                && st->child_count > 0
                && ident_same(st->children[0], cx->src, nb, (int)strlen(nb)))
                return st;
        }
    }
    return NULL;
}
static Type *arm_bind_type(Ctx *cx, const Node *m, const Node *arm);
static Type *sum_variant_payload_type(Ctx *cx, const Type *scr, const Node *arm);
/* The signature a function-value binding holds, or NULL. */
static Type *fnval_bind_sig(Ctx *cx, const Node *b, int depth) {
    if (!b || depth > 8) return NULL;
    if (b->kind == NODE_PARAM) {
        const Node *tn = b->child_count > 1 ? b->children[1] : NULL;
        Type *t = tn && tn->kind == NODE_FUNC_TYPE ? resolve_type(cx, tn) : NULL;
        return func_has_sig(t) ? t : NULL;
    }
    /* 127.726: `$ok:g g(n)`, or a sum variant's payload.  Unrecorded, the call
     * was lowered as its argument. */
    if (b->kind == NODE_MATCH_ARM) {
        const Node *m = parent_of(cx->fn_node ? cx->fn_node : cx->root, b);
        if (!m || m->kind != NODE_MATCH_STMT || m->child_count < 1) return NULL;
        Type *t = arm_bind_type(cx, m, b);
        if (t->kind == TY_UNKNOWN) {
            Type *vt = sum_variant_payload_type(cx, m->children[0]->rtype, b);
            if (vt) t = vt;
        }
        return func_has_sig(t) ? t : NULL;
    }
    if (b->kind != NODE_BIND_STMT && b->kind != NODE_MUT_BIND_STMT) return NULL;
    if (b->child_count > 2 && b->children[1]) {
        Type *t = b->children[1]->kind == NODE_FUNC_TYPE ? resolve_type(cx, b->children[1]) : NULL;
        return func_has_sig(t) ? t : NULL;
    }
    const Node *init = b->child_count > 2 ? b->children[2]
                     : b->child_count > 1 ? b->children[1] : NULL;
    if (!init) return NULL;
    if (init->kind == NODE_CLOSURE) return params_sig(cx, init, 1);
    if (init->kind == NODE_FUNC_REF) return func_ref_sig(cx, init);
    if (init->kind == NODE_IDENT) {
        /* 127.469: fnval_binding, not the enclosing function alone, so a
         * copy `let q=ad;` of a module-level function value inherits ad's
         * signature (unrecorded, `q(2)` was lowered as its argument). */
        const Node *ib = fnval_binding(cx, init);
        /* 127.276: `let g=inner` -- the bare name of a module function, as
         * `&inner` is.  Its signature (error type included) is what a call
         * `g(..)` is judged against and what codegen keys the error channel
         * on; without it `g(n)!$e` read the value sentinel. */
        if (!ib) return func_ref_sig(cx, init);
        return fnval_bind_sig(cx, ib, depth + 1);
    }
    return func_has_sig(init->rtype) ? init->rtype : NULL;
}

static void emit_mm(Ctx *cx, const Node *n, const Type *exp,
                    const Type *got, const char *fix);
/* 127.276: a fallible function stored where an infallible function type is
 * declared.  A struct literal's field values are not judged against the
 * field types, so `t=$h{f:(i64):i64}` accepted `$h{f:inner}` with `inner`
 * declaring `i64!$e`, and a call through the field read the error-exit
 * filler as an ok value (a silent wrong result).  Parameters, annotated
 * lets, assignments and returns already reject this (types_equal compares
 * the signatures); this judges only the error channel, so nothing else a
 * struct literal accepted changes.  E4031, no `fix`. */
static void check_fnval_err_slot(Ctx *cx, const Node *v, Type *vt, const Type *slot) {
    if (!v || !func_has_sig(slot)) return;
    if (slot->elem && slot->elem->kind == TY_ERROR_TYPE) return;
    Type *sig = func_has_sig(vt) ? vt : NULL;
    if (!sig && v->kind == NODE_FUNC_REF) sig = func_ref_sig(cx, v);
    if (!sig && v->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, v);
        sig = b ? fnval_bind_sig(cx, b, 0) : func_ref_sig(cx, v);
    }
    if (!sig || !sig->elem || sig->elem->kind != TY_ERROR_TYPE) return;
    if (!tc_first_report(cx, v)) return;
    emit_mm(cx, v, slot, sig, NULL);
}

/* 127.356: a struct literal's field value is judged against the declared
 * field type by the rule an annotated `let x:T=v` uses: types_compat, or an
 * integer literal that fits (lit_narrows).  `t=$r{a:i64;b:f64}` accepted
 * `$r{a:"x";b:3}` and printed a pointer and a denormal.  An unknown type on
 * either side is not judged (poison propagation, as at `let`).  E4031 on the
 * field value, no `fix`: a cast, a different value or a different field type
 * are all plausible repairs.
 *
 * A `void` slot is a payload-less sum variant (`$nopattern:void`, the
 * jsontoken `$end:void`).  No value has type void, so the literal's
 * placeholder (`$greperr{$nopattern:0}`) is the only spelling there is and
 * is not judged.
 *
 * A value whose own subtree was already reported is not judged again: the
 * type it infers to is a consequence of that error (`items:@(st.items;e)`,
 * an array and an element mixed, is one E4031 at the element, C248), and a
 * second E4031 for the same root cause would only point the repair loop at
 * the wrong place. */
static int subtree_reported(const Ctx *cx, const Node *n) {
    if (!n) return 0;
    for (int i = 0; i < cx->reported_count; i++)
        if (cx->reported[i] == n) return 1;
    for (int i = 0; i < n->child_count; i++)
        if (subtree_reported(cx, n->children[i])) return 1;
    return 0;
}
/* 127.714: the declared type of the field or variant `fi` gives a value to,
 * where the literal's type is another module's and `st` leaves that field
 * unknown though it names a type; else NULL. */
static const Type *imported_field_type(Ctx *cx, const Type *st, const Node *fi) {
    const ImportedType *it = st->name && cx->env->names && !type_decl_named(cx, st->name)
                           ? imported_type_lookup(cx->env->names, st->name) : NULL;
    if (!it || it->is_std || !it->field_types || fi->tok_len <= 0) return NULL;
    char fnb[128]; TOKSTR(fnb, cx->src, fi);
    for (int i = 0; i < it->field_count; i++) {
        if (!it->field_names[i] || strcmp(it->field_names[i], fnb)) continue;
        if (i < st->field_count && st->field_types && !shape_unknown(st->field_types[i], 0))
            return NULL;
        const Type *t = nominal_spell(cx, it->field_types[i]);
        return t && names_a_type(t, 0) ? t : NULL;
    }
    return NULL;
}
static void check_field_value(Ctx *cx, const Node *v, const Type *vt,
                              const Type *slot) {
    if (!v || !vt || !slot) return;
    vt = judged(cx, v, vt);                                           /* 127.714 */
    if (vt->kind == TY_UNKNOWN || slot->kind == TY_UNKNOWN) return;
    if (slot->kind == TY_VOID) return;
    if (types_compat(vt, slot) || lit_narrows(cx->src, v, slot)) return;
    if (subtree_reported(cx, v)) return;
    if (!tc_first_report(cx, v)) return;
    emit_mm(cx, v, slot, vt, NULL);
}

/* 127.365 / 127.366: every declared field of a record literal is given,
 * exactly once.  `t=$r{a:i64;b:i64}`: `$r{a:5}` compiled and `r.b` read
 * whatever the slot held (it printed 1), against the memory model's "no
 * uninitialised reads" (v0.3 §14.5) -- the spec gives fields no default
 * value; and `$r{a:1;b:2;a:3}` compiled with the last write winning.
 *
 * E4078 at a repeated field init, naming it; E4077 at the literal, naming
 * every field it leaves out, in declaration order.  Neither has a `fix`:
 * an omitted field's value is not knowable, and which of two writes to the
 * same field was meant (or which other field the second was meant for) is
 * not decidable.  Field ORDER is free.  A literal that already names a
 * field the record does not have (E4025, usually a misspelling of the
 * omitted one) is not also judged for omissions: one root cause, one
 * diagnostic.  Sum-variant literals never reach here. */
static int reraise_err_shape(Ctx *cx, const char *nm);
static void check_record_lit_fields(Ctx *cx, const Node *node, const Type *st,
                                    int had_unknown) {
    int nf = st->field_count;
    unsigned char seen_small[64];
    unsigned char *seen = nf <= 64 ? seen_small
        : (unsigned char *)arena_alloc(cx->env->arena, (size_t)nf);
    if (!seen) return;
    memset(seen, 0, (size_t)nf);
    for (int i = 0; i < node->child_count; i++) {
        const Node *fi = node->children[i];
        if (!fi || fi->kind != NODE_FIELD_INIT || fi->tok_len <= 0) continue;
        char fnb[128]; TOKSTR(fnb, cx->src, fi);
        if (!fnb[0]) continue;
        int f = 0;
        while (f < nf && !(st->field_names[f] && strcmp(st->field_names[f], fnb) == 0))
            f++;
        if (f >= nf) continue;                    /* E4025, reported above */
        if (!seen[f]) { seen[f] = 1; continue; }
        if (tc_first_report(cx, fi) && tc_can_emit(cx)) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "struct literal '$%s' gives field '%s' more than once",
                     st->name ? st->name : "?", fnb);
            diag_emit(DIAG_ERROR, E4078, fi->start, fi->line, fi->col, msg,
                      "expected", "each field given once", "got", fnb,
                      (const char *)NULL);          /* no fix: see above */
        }
    }
    if (had_unknown) return;
    char miss[256]; size_t ml = 0; int nmiss = 0;
    miss[0] = '\0';
    for (int f = 0; f < nf; f++) {
        if (seen[f]) continue;
        const char *fnm = st->field_names[f] ? st->field_names[f] : "?";
        nmiss++;
        if (ml < sizeof(miss) - 1) {
            int w = snprintf(miss + ml, sizeof(miss) - ml, "%s'%s'",
                             nmiss > 1 ? ", " : "", fnm);
            if (w > 0) ml += (size_t)w;
            if (ml >= sizeof(miss)) ml = sizeof(miss) - 1;
        }
    }
    if (nmiss == 0) return;
    if (!tc_first_report(cx, node) || !tc_can_emit(cx)) return;
    /* A field spelled `$x` names a sum VARIANT: the author meant a sum and
     * declared a record (`t=$e{notfound:str;empty:bool}` built as
     * `$e{$empty:true}`, two banked corpus records).  Say so, or the repair
     * loop is pointed at adding fields. */
    int dollar = 0;
    for (int i = 0; i < node->child_count && !dollar; i++) {
        const Node *fi = node->children[i];
        if (fi && fi->kind == NODE_FIELD_INIT && fi->start > 0
            && cx->src[fi->start - 1] == '$')
            dollar = 1;
    }
    char msg[768];
    snprintf(msg, sizeof(msg), "struct literal '$%s' leaves out field%s %s%s",
             st->name ? st->name : "?", nmiss > 1 ? "s" : "", miss,
             dollar ? "; a field written '$name' is a sum variant, but this"
                      " type is declared as a record (a sum declares its"
                      " variants with '$')" : "");
    diag_emit(DIAG_ERROR, E4077, node->start, node->line, node->col, msg,
              "expected", "every declared field", "got", miss,
              (const char *)NULL);                  /* no fix: see above */
}

/*
 * emit_mm — emit a type-mismatch diagnostic (E4031).
 *
 * Formats a "type mismatch: expected 'X', got 'Y'" message and emits it
 * via diag_emit().  If `fix` is non-NULL, it is included as the "fix"
 * hint in the diagnostic (e.g. "cast RHS to i64 using 'as'").
 *
 * Sets cx->had_error = 1 so the final type_check() return value reflects
 * the failure.  This is the most commonly emitted diagnostic — it covers
 * assignment mismatches, argument mismatches, return type mismatches, and
 * binary operator mismatches.
 */
/*
 * tc_can_emit — return 1 if the per-function error limit has not been
 * reached, incrementing the counter.  Always sets cx->had_error.
 * Story 84.1.9.
 */
static int tc_can_emit(Ctx *cx) {
    cx->had_error = 1;
    cx->fn_error_count++;
    return cx->fn_error_count <= MAX_TYPE_ERRORS;
}

static void emit_mm(Ctx *cx, const Node *n, const Type *exp,
                    const Type *got, const char *fix) {
    if (!tc_can_emit(cx)) return;
    char msg[256];
    snprintf(msg,sizeof(msg),"type mismatch: expected '%s', got '%s'",
             type_name(exp),type_name(got));
    if (fix)
        diag_emit(DIAG_ERROR,E4031,n->start,n->line,n->col,msg,
                  "expected",type_name(exp),"got",type_name(got),
                  "fix",fix,(const char*)NULL);
    else
        diag_emit(DIAG_ERROR,E4031,n->start,n->line,n->col,msg,
                  "expected",type_name(exp),"got",type_name(got),
                  "fix",(const char*)NULL);
}

/*
 * operand_kind_mm (127.224 item 5, 127.671) -- E4031 for an operand of an
 * arithmetic or bitwise operator that is of no numeric type: what the
 * operator requires (`need`: "numeric" or "integer") and which side is not
 * that.  emit_mm would format the two OPERAND types instead -- "expected
 * '@(i64)', got 'i64'" for `a+1`, which blames the integer.  No `fix`.
 *
 * 127.474: "both sides are" only when they are the same type.
 * `str.slice(t;0;1)+"z"` said both were 'str!$sliceerr' (and the mirror, both
 * 'str'), so a repair of one side met an E4031 it was never told of.  Each
 * side is named.
 */
static void operand_kind_mm(Ctx *cx, const Node *n, const Type *l,
                            const Type *r, const char *need) {
    if (!tc_first_report(cx, n) || !tc_can_emit(cx)) return;   /* 127.725: n may be inferred again */
    char op[8]; int ol = n->tok_len < 7 ? n->tok_len : 7;
    memcpy(op, cx->src + n->tok_start, (size_t)ol); op[ol] = '\0';
    int ints = need[0] == 'i';
    int lbad = ints ? !is_integer(l) : !is_numeric(l);
    int rbad = ints ? !is_integer(r) : !is_numeric(r);
    char ln[128], rn[128], msg[512], want[32];
    snprintf(ln, sizeof ln, "%s", type_name(l));
    snprintf(rn, sizeof rn, "%s", type_name(r));
    if (lbad && rbad && types_equal(l, r))
        snprintf(msg, sizeof msg, "'%s' requires %s operands: both sides are '%s'",
                 op, need, ln);
    else if (lbad && rbad)
        snprintf(msg, sizeof msg,
                 "'%s' requires %s operands: the left side is '%s' and the "
                 "right side is '%s'", op, need, ln, rn);
    else
        snprintf(msg, sizeof msg, "'%s' requires %s operands: the %s side is '%s'%s",
                 op, need, lbad ? "left" : "right", lbad ? ln : rn,
                 n->op == TK_PLUS && (lbad ? l : r)->kind == TY_ARRAY
                     ? " ('+' joins an array only to another array)" : "");
    snprintf(want, sizeof want, "%s %s type", ints ? "an" : "a", need);
    diag_emit(DIAG_ERROR, E4031, n->start, n->line, n->col, msg,
              "expected", want, "got", lbad ? ln : rn, (const char *)NULL);
}

/* ── E4071: a function body's tail must return, not evaluate-and-discard ──
 *
 * Story 127.113.  `f=arith():i64{ 1+2+3 }` compiled clean and returned 0:
 * codegen evaluated the tail, dropped it, and emitted `ret i64 0`.  `<` is
 * toke's return operator and a function body must use it, so a value
 * expression in tail position is now a hard error rather than a silent 0.
 * (56.10.2 diagnosed the same defect for pointers four months ago and worked
 * around it at the call site; this is the compiler diagnostic that should
 * have been written then.)
 *
 * Scope is deliberately narrow — only what is provably a discarded *value*:
 *   - the enclosing function's return type is neither void nor unknown, and
 *   - the tail statement is an expression / if / match statement, and
 *   - the type it evaluates to is neither void nor unknown.
 * A void tail call (`io.println(..)`) is not a discarded value and is left
 * alone; a non-void function that simply has no return at all is a different
 * defect and is not this code's business.
 */

/* is_fn_body — 1 when `sl` is the enclosing function's own body statement
 * list, rather than an if/loop/arena/match block nested inside it. */
static int is_fn_body(Ctx *cx, const Node *sl) {
    if (!cx->fn_node || !sl) return 0;
    for (int i=0;i<cx->fn_node->child_count;i++)
        if (cx->fn_node->children[i]==sl) return 1;
    return 0;
}

/* tail_fix_is_certain — 1 only when prefixing `<` is the one repair the
 * source can mean.  AGENTS.md 3.1: an incorrect `fix` breaks the automated
 * repair loop, so anything with a second plausible reading gets none.
 *   - a call may be there for its side effect, with the result discarded
 *     on purpose — `<` would change behaviour, not restore it;
 *   - `!` propagation reads as an error-handling statement;
 *   - an if/match wants `<` inside each arm, not in front of the construct,
 *     and the two are not interchangeable.
 * What is left — arithmetic, a literal, a binding, a field or index read,
 * a cast, a composite literal — computes a value and does nothing with it,
 * which has exactly one meaning. */
/* 127.248 (2): 1 when a `<` comparison sits anywhere in this operator
 * tree.  `<` is also toke's return operator, so `io.println("x")` then
 * `<0` on the next line with the `;` forgotten parses as the comparison
 * `io.println("x") < 0` — 137.14's tail trap.  The repair there is the
 * `;`, and prefixing a `<` would return the comparison instead.  Two
 * readings, so no `fix`. */
static int expr_has_lt(const Node *e) {
    if (!e) return 0;
    if (e->kind != NODE_BINARY_EXPR && e->kind != NODE_UNARY_EXPR) return 0;
    if (e->kind == NODE_BINARY_EXPR && e->op == TK_LT) return 1;
    for (int i = 0; i < e->child_count; i++)
        if (expr_has_lt(e->children[i])) return 1;
    return 0;
}

static int tail_fix_is_certain(const Node *expr) {
    if (!expr) return 0;
    switch (expr->kind) {
    case NODE_BINARY_EXPR: case NODE_UNARY_EXPR:
    case NODE_INT_LIT: case NODE_FLOAT_LIT:
    case NODE_STR_LIT: case NODE_BOOL_LIT:
    case NODE_IDENT: case NODE_FIELD_EXPR: case NODE_INDEX_EXPR:
    case NODE_CAST_EXPR:
    case NODE_ARRAY_LIT: case NODE_MAP_LIT: case NODE_STRUCT_LIT:
        return 1;
    default:
        return 0;
    }
}

/* match_arms_all_pure — 1 when every arm of `m` has a pure value expression
 * for its body.  Such a match cannot be there for its side effects, so in
 * tail position it is computing a value and dropping it.  An arm written
 * `<expr` is a NODE_RETURN_STMT and fails this test, as it should: that arm
 * does return. */
static int match_arms_all_pure(const Node *m) {
    int arms=0;
    if (!m) return 0;
    for (int i=0;i<m->child_count;i++) {
        const Node *a=m->children[i];
        if (!a||a->kind!=NODE_MATCH_ARM||a->child_count<1) continue;
        arms++;
        if (!tail_fix_is_certain(a->children[a->child_count-1])) return 0;
    }
    return arms>0;
}

/*
 * 127.59 — `$variant(payload)` returned from a function whose declared types
 * do not own the variant.
 *
 * The emitter resolves the constructor-call form (variant_ctor_sum, llvm.c):
 * the enclosing function's error type if it declares the variant, else the
 * UNIQUE sum type that does, else the legacy untagged pass-through.  Measured
 * at 39b6cfd, all with --check 0 and build 0:
 *
 *   t=$other{$neg:i64}; t=$myerr{$bad:i64};
 *   f=g(x:i64):i64!$myerr{ <$neg(x) }      -> caller's $ok arm, v = the
 *                                             $other box's heap address
 *   (two sum types declaring $neg)         -> $ok arm, v = the raw payload
 *
 * The literal form `<$other{$neg:x}` already draws E4031 ("expected 'i64',
 * got 'other'"); the call form was untyped.  This mirrors the emitter's
 * resolution exactly, over the same set of sum types (the TYPE_DECLs of the
 * program — prepass_structs registers nothing else), and judges only a
 * `$v(x)` that is the direct operand of `<`:
 *
 *   resolves to the error type          -> an error return: correct;
 *   resolves to the one owner, and that
 *     owner is the declared ok type     -> an ok return of that sum: correct;
 *   resolves to any other single owner  -> E4031, the literal form's code;
 *   several owners, none the error type -> E4072: the emitter cannot tell
 *                                          which, and returns the payload.
 *
 * A name no sum type declares is not judged (stdlib `$ok(..)`/`$err(..)`,
 * E3011's undeclared names); nor is a return inside a closure, whose
 * function the checker does not track.  No `fix` in either case: whether the
 * variant, the return type or the error type is wrong is not decidable.
 */
static int tc_node_in_closure(const Node *root, const Node *n, int in) {
    if (!root) return 0;
    if (root == n) return in;
    int nin = in || root->kind == NODE_CLOSURE;
    for (int i = 0; i < root->child_count; i++) {
        int r = tc_node_in_closure(root->children[i], n, nin);
        if (r) return r;
    }
    return 0;
}
/* sum_decl_has_variant — 1 when TYPE_DECL `td` is a sum type (a field marked
 * TK_DOLLAR, as register_struct reads it) declaring variant `v`. */
static int sum_decl_has_variant(const char *src, const Node *td, const char *v) {
    int is_sum = 0, has = 0;
    for (int i = 1; i < td->child_count; i++) {
        const Node *ch = td->children[i];
        if (!ch) continue;
        int nf = ch->kind == NODE_FIELD ? 1
               : ch->kind == NODE_STMT_LIST ? ch->child_count : 0;
        for (int j = 0; j < nf; j++) {
            const Node *f = ch->kind == NODE_FIELD ? ch : ch->children[j];
            if (!f || f->kind != NODE_FIELD) continue;
            if (f->op == TK_DOLLAR) is_sum = 1;
            char fb[128]; TOKSTR(fb, src, f);
            if (strcmp(fb, v) == 0) has = 1;
        }
    }
    return is_sum && has;
}
/* 127.426: 1 when `nm` names a local TYPE_DECL that is certainly a product
 * record: declared in the default syntax (`t=$nm{..}`, the name follows a
 * `$`), with fields, none of them a `$variant` (TK_DOLLAR, as
 * sum_decl_has_variant reads it) and none spelt with an uppercase initial
 * (127.380's legacy-variant marker; the default alphabet has none).  Any
 * other declaration -- a sum, `T=Nm{..}` / `t=Nm{..}` without the `$`,
 * where --legacy record and sum share a spelling (G012, G045) -- is 0, and
 * a match over it keeps the sum exhaustiveness check. */
static int local_record_decl(Ctx *cx, const char *nm) {
    if (!nm || !*nm || !cx->env->names || !cx->src) return 0;
    const Decl *d = type_decl_named(cx, nm);
    if (!d) return 0;
    const Node *td = d->def_node;
    const Node *nn = td->child_count > 0 ? td->children[0] : NULL;
    if (!nn || nn->tok_start <= 0 || cx->src[nn->tok_start - 1] != '$') return 0;
    int any = 0;
    for (int i = 1; i < td->child_count; i++) {
        const Node *ch = td->children[i];
        if (!ch) continue;
        int nf = ch->kind == NODE_FIELD ? 1
               : ch->kind == NODE_STMT_LIST ? ch->child_count : 0;
        for (int j = 0; j < nf; j++) {
            const Node *f = ch->kind == NODE_FIELD ? ch : ch->children[j];
            if (!f || f->kind != NODE_FIELD) continue;
            if (f->op == TK_DOLLAR) return 0;
            if (f->tok_len > 0 && cx->src[f->tok_start] >= 'A'
                && cx->src[f->tok_start] <= 'Z') return 0;
            any = 1;
        }
    }
    return any;
}
static void sum_owners_rec(const char *src, const Node *n, const char *v,
                           char (*names)[128], const char **own, int *nown) {
    if (!n) return;
    if (n->kind == NODE_PROGRAM || n->kind == NODE_MODULE) {
        for (int i = 0; i < n->child_count; i++)
            sum_owners_rec(src, n->children[i], v, names, own, nown);
        return;
    }
    if (n->kind != NODE_TYPE_DECL || n->child_count < 1 || !n->children[0]) return;
    if (!sum_decl_has_variant(src, n, v)) return;
    if (*nown < 8) {
        TOKSTR(names[*nown], src, n->children[0]);
        own[*nown] = names[*nown];
    }
    (*nown)++;
}
static void check_variant_ctor_return(Ctx *cx, const Node *ret) {
    if (!ret || ret->child_count < 1 || !cx->fn_node || !cx->root) return;
    const Node *call = ret->children[0];
    if (!call || call->kind != NODE_CALL_EXPR || call->child_count != 2) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_TYPE_IDENT) return;
    char v[128]; TOKSTR(v, cx->src, callee);
    if (!v[0]) return;
    /* a real function of that name wins, as in the emitter */
    Decl *d = tc_lookup(cx->env->names->module_scope, v, (int)strlen(v));
    if (d && d->def_node && d->def_node->kind == NODE_FUNC_DECL) return;
    if (tc_node_in_closure(cx->fn_node, ret, 0)) return;

    char names[8][128]; const char *own[8]; int nown = 0;
    sum_owners_rec(cx->src, cx->root, v, names, own, &nown);
    if (nown == 0) return;

    /* the declared ok and error type spellings, as the emitter reads them */
    char okn[128] = "", errn[128] = "";
    for (int i = 0; i < cx->fn_node->child_count; i++) {
        const Node *rs = cx->fn_node->children[i];
        if (!rs || rs->kind != NODE_RETURN_SPEC) continue;
        if (rs->child_count > 0 && rs->children[0]
            && rs->children[0]->kind == NODE_TYPE_IDENT)
            TOKSTR(okn, cx->src, rs->children[0]);
        if (rs->child_count > 1 && rs->children[1])
            TOKSTR(errn, cx->src, rs->children[1]);
    }
    int lim = nown < 8 ? nown : 8;
    for (int i = 0; errn[0] && i < lim; i++)
        if (strcmp(own[i], errn) == 0) return;          /* an error return */
    if (nown == 1 && okn[0] && strcmp(own[0], okn) == 0) return;  /* ok sum */

    if (!tc_first_report(cx, ret) || !tc_can_emit(cx)) return;
    char msg[512], exp[160], got[160];
    if (errn[0]) snprintf(exp, sizeof exp, "%s or %s",
                          okn[0] ? okn : type_name(cx->fn_ret ? cx->fn_ret->elem : NULL), errn);
    else snprintf(exp, sizeof exp, "%s", type_name(cx->fn_ret));
    if (nown == 1) {
        snprintf(msg, sizeof msg,
                 "type mismatch: '$%s(..)' constructs a '$%s', which is %s; it "
                 "would be returned as the ok value", v, own[0],
                 errn[0] ? "neither this function's return type nor its error type"
                         : "not this function's return type");
        snprintf(got, sizeof got, "%s", own[0]);
        diag_emit(DIAG_ERROR, E4031, ret->start, ret->line, ret->col, msg,
                  "expected", exp, "got", got, "fix", (const char *)NULL);
    } else {
        char list[256] = "";
        for (int i = 0; i < lim; i++) {
            size_t l = strlen(list);
            snprintf(list + l, sizeof list - l, "%s$%s", i ? ", " : "", own[i]);
        }
        snprintf(msg, sizeof msg,
                 "ambiguous variant constructor: '$%s' is declared by %d sum "
                 "types (%s) and none is this function's error type; write the "
                 "qualified form '$T{$%s:..}'", v, nown, list, v);
        snprintf(got, sizeof got, "$%s(..)", v);
        diag_emit(DIAG_ERROR, E4072, ret->start, ret->line, ret->col, msg,
                  "expected", exp, "got", got, "fix", (const char *)NULL);
    }
}

static int falls_through(Ctx *cx, const Node *n);
/* E4086 (127.762): a function that declares a result returns one on every path.
 * The end of the body returned 0 -- a null for a str -- with nothing said.
 * No `fix`: what to return is the author's to say. */
static void check_body_returns(Ctx *cx, const Node *fn, const Type *ret) {
    if (!ret || ret->kind==TY_VOID || ret->kind==TY_UNKNOWN) return;
    if (ret->kind==TY_ERROR_TYPE && ret->elem && ret->elem->kind==TY_VOID) return;
    const Node *name=fn->child_count>0?fn->children[0]:NULL;
    if (!name) return;
    for (int i=0;i<fn->child_count;i++)
        if (fn->children[i]&&fn->children[i]->kind==NODE_STMT_LIST&&!falls_through(cx,fn->children[i])) return;
    char nb[128]; TOKSTR(nb,cx->src,name);
    if (!tc_can_emit(cx)) return;
    char msg[320];
    snprintf(msg,sizeof msg,"function '%s' declares a result of type '%s' and can reach its end without returning one; "
             "end every path with '<'",nb,type_name(ret));
    diag_emit(DIAG_ERROR,E4086,name->start,name->line,name->col,msg,
              "expected",type_name(ret),"got","nothing","fix",(const char*)NULL);
}

/* 127.759: `let r=mut.0` leaves r's type open, since a 0 stands for a record,
 * array or map to come.  A str is not one of those (its empty value is ""), nor
 * is an f64: r stays a number for what reads it later, and
 * `"\(r)"` printed a str's address and an f64's bits.  The type of the literal
 * r began with when `jr` cannot follow it, else `dflt`. */
static const Type *begun_scalar(Ctx *cx, const Node *id, const Type *jr, const Type *dflt) {
    const Node *b = id && id->kind==NODE_IDENT ? fnval_binding(cx,id) : NULL;
    const Node *v = b && b->kind==NODE_MUT_BIND_STMT && b->child_count==2 ? b->children[1] : NULL;
    if (v && v->kind==NODE_UNARY_EXPR && v->op==TK_MINUS && v->child_count==1) v=v->children[0];
    if (!v || !jr) return dflt;
    TypeKind k = v->kind==NODE_INT_LIT ? TY_I64 : v->kind==NODE_FLOAT_LIT ? TY_F64
               : v->kind==NODE_BOOL_LIT ? TY_BOOL : TY_UNKNOWN;
    int num = jr->kind==TY_F64 || jr->kind==TY_F32;
    if (k==TY_UNKNOWN) return dflt;
    if (jr->kind==TY_STR || (num && k!=TY_F64)
        || (k!=TY_I64 && is_integer(jr)))
        return mk_type(cx->env->arena,k);
    return dflt;
}

static int holds_unions_of(Ctx *cx, const Node *id, const Type *el);
static void check_tail_expr(Ctx *cx, const Node *tail, Type *tail_ty) {
    if (!cx->fn_ret || cx->fn_ret->kind==TY_VOID || cx->fn_ret->kind==TY_UNKNOWN)
        return;
    /* 127.188: a `void!$e` function has no success value to return either;
     * ending it on a propagation (`g(x)!$e`) is complete. */
    if (cx->fn_ret->kind==TY_ERROR_TYPE && cx->fn_ret->elem
        && cx->fn_ret->elem->kind==TY_VOID)
        return;
    if (!falls_through(cx,tail)) return;   /* 127.779: `..;os.exit(5)` */

    const Node *expr=NULL;
    int known = tail_ty && tail_ty->kind!=TY_VOID && tail_ty->kind!=TY_UNKNOWN;
    /* 127.319: a `void!E` std call (`sse.emit(..)`, `router.serve(..)`) has
     * no value to discard -- judged as the plain void tail call it was. */
    if (known && tail_ty->kind==TY_ERROR_TYPE && tail_ty->elem
        && tail_ty->elem->kind==TY_VOID) known = 0;
    int prop = 0;                          /* 127.127: unresolved tail `!` */

    switch (tail->kind) {
    case NODE_EXPR_STMT:
        if (tail->child_count<1) return;
        expr=tail->children[0];
        /* A tail `mt` parses as an expression statement wrapping the match —
         * this is 56.10.2's shape.  Its type is often unresolved (arm-body
         * inference is narrow), so fall back on the arms: if every arm body
         * is a pure value expression the match's only effect is to compute a
         * value, and that value is being thrown away. */
        if (expr->kind==NODE_MATCH_STMT) {
            if (!known && !match_arms_all_pure(expr)) return;
            expr=NULL;                     /* never a certain `<` repair */
            break;
        }
        /* A pure value expression is a discarded value whether or not its
         * type resolves: evaluating it is its only effect.  infer() answers
         * TY_UNKNOWN for an un-annotated local (113.B.12 / 127.40 kept that
         * narrow on purpose), so requiring a known type here would let
         * `let y=x*2; y` through — the very shape 127.113 is about. */
        /* 127.127: a tail `!` propagation whose type does not resolve —
         * ooke's `(file.listall("")!$storeerr)` — ends the body on its ok
         * path with nothing returned, so the caller receives the null filler
         * as a value (rc 139 on its first use).  Whatever the callee's ok
         * type, there is no reading under which that path returns: fire,
         * with no `fix` (the author may have meant the error, not the value).
         * 127.188: a propagation PROVEN void (`g()!$e` with g a `void!$e`
         * function) is the same shape — the success path falls off the end
         * of a non-void body — and was the one propagation left silent.  It
         * takes the same diagnostic: E4071's propagation message already
         * says exactly this ("on the success path nothing is returned").  A
         * plain void tail CALL (no `!`) is still not judged here. */
        if (!known && expr->kind==NODE_PROPAGATE_EXPR) {
            expr=NULL;                     /* never a certain `<` repair */
            prop=1;
            break;
        }
        if (!known && !tail_fix_is_certain(expr)) return;
        break;
    case NODE_IF_STMT:
        /* Only a complete if/else yields a value on every path.  An `if`
         * with no `el` falls through, which is a missing return, not a
         * discarded value. */
        if (tail->child_count<3 || !known) return;
        break;
    case NODE_MATCH_STMT:
        if (!known && !match_arms_all_pure(tail)) return;
        break;
    default:
        return;
    }
    if (!tc_first_report(cx,tail)) return;
    if (!tc_can_emit(cx)) return;

    char msg[256];
    if (known)
        snprintf(msg,sizeof(msg),
            "function body ends in a value expression of type '%s' with no '<': "
            "the value is computed and discarded, and the function returns 0",
            type_name(tail_ty));
    else if (prop)
        snprintf(msg,sizeof(msg),
            "function body ends in an error propagation with no '<': on the "
            "success path nothing is returned, and the function returns 0");
    else
        snprintf(msg,sizeof(msg),
            "function body ends in a value expression with no '<': the value is "
            "computed and discarded, and the function returns 0");

    const char *got = known ? type_name(tail_ty)
                    : (prop && tail_ty && tail_ty->kind==TY_VOID) ? "void"   /* 127.188 */
                    : "unknown";
    /* 127.319: a fallible tail (`m.get(k)`, a std `T!E`) returned from a
     * function that is not fallible is E4031 once `<` is added, so `<` is
     * not a certain repair there. */
    int union_tail = known && tail_ty->kind==TY_ERROR_TYPE
                     && cx->fn_ret->kind!=TY_ERROR_TYPE;
    if (expr && !union_tail && tail_fix_is_certain(expr) && !expr_has_lt(expr))   /* 127.248 (2) */
        diag_emit(DIAG_ERROR,E4071,tail->start,tail->line,tail->col,msg,
                  "expected",type_name(cx->fn_ret),"got",got,
                  "fix","prefix the expression with '<' to return it",
                  (const char*)NULL);
    else
        diag_emit(DIAG_ERROR,E4071,tail->start,tail->line,tail->col,msg,
                  "expected",type_name(cx->fn_ret),"got",got,
                  "fix",(const char*)NULL);
}

/*
 * infer — recursively infer the type of an AST node.
 *
 * This is the core of the type checker.  It pattern-matches on node->kind
 * and returns the inferred Type* for the expression or statement.
 *
 * For expressions, the returned type represents the value's type:
 *   - Literals: fixed types (INT_LIT->i64, FLOAT_LIT->f64, etc.)
 *   - Identifiers: resolved from the declaration's type annotation or
 *     initialiser.
 *   - Binary/unary: validated and combined according to operator rules.
 *   - Calls: matched against the callee's parameter types; returns the
 *     callee's declared return type.
 *   - Casts: returns the target type (the cast itself is always trusted).
 *
 * For statements, the returned type is typically TY_VOID (statements
 * produce no value), but the function still recurses into sub-expressions
 * to validate them.
 *
 * TY_UNKNOWN is used as a "poison" type — if a sub-expression has already
 * emitted an error, comparisons against TY_UNKNOWN are silently accepted
 * to prevent cascading diagnostics (Section 13.6 rule: one error per
 * root cause).
 */
/* Stage 0 (type-flow redesign): memoize each expression's resolved Type onto
 * node->rtype so codegen can consume it directly instead of re-deriving types
 * via string heuristics (the cause of 113.B.10/114.1/114.16/113.B.21/114.4).
 * infer() recurses through this wrapper, so every expression node visited by
 * the type checker gets its rtype set. The cast drops const only to write the
 * memoization cache field. */
/*
 * call_decl_ret_type (127.40) — resolve a call expression's *declared* return
 * type, without re-walking the call (which would re-run the argument checks and
 * duplicate their diagnostics at every reference to the binding).
 *
 * Returns the resolved NODE_RETURN_SPEC type for a callee that resolves to a
 * user NODE_FUNC_DECL — covering `@T`, `@(k:v)`, `T!Err` and user struct types,
 * because resolve_return_spec is the same routine NODE_CALL_EXPR uses.
 *
 * Returns NULL when the callee is not a visible user function (stdlib calls
 * such as `io.println(...)` resolve to no module-scope Decl) or declares no
 * return spec (a void call carries no value).
 */
static const char *import_module_path(Ctx *cx, const char *alias,
                                      char *buf, size_t bufsz);
static Type *std_scalar_ret(Ctx *cx, const Node *call);   /* 138.3 */
static Type *user_narrow_type(Ctx *cx, const Node *call, const char *sp);   /* 127.632 */
static Type *repr_payload_type(Ctx *cx, const char *sp);   /* 127.297 */
static Type *slot_union_base(Type *t);                     /* 127.320 */
static Type *std_slot_union(Ctx *cx, const Node *call);   /* 127.319 */
static Type *std_get_union(Ctx *cx, const char *alias);   /* 127.319 */
static const char *std_nonscalar_ret(Ctx *cx, const Node *call, char *buf, size_t bsz);   /* 127.304 */
static int user_module_call(Ctx *cx, const Node *call);          /* 127.384 */
static Type *call_decl_ret_type(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 1 || !call->children[0]) return NULL;
    /* 127.66: `alias.fn(...)` crosses a .tki boundary, so there is no local
     * NODE_FUNC_DECL to read a return spec from.  The interface states the
     * return type; adopt it when it names an imported struct, so the result
     * of `let cfg = cli.cfgdefault();` carries a field list and E4025 applies.
     * Scalars, collections and error unions are deliberately left unknown —
     * typing those would change inference far beyond this hole. */
    {
        const Node *callee = call->children[0];
        if (callee && callee->kind == NODE_FIELD_EXPR && callee->child_count >= 2
            && callee->children[0] && callee->children[0]->kind == NODE_IDENT
            && callee->children[1]) {
            char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
            char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
            if (alias_shadowed(cx, callee->children[0])) return NULL;   /* 127.214 */
            const char *ret = imported_func_ret(cx->env->names, ab, mb);
            if (ret && !strchr(ret, '!')) {
                Type *ist = imported_struct_type(cx, ret, 0);
                if (ist) return ist;
                /* 127.385: a SUM returned from another USER module
                 * (`l.mks()`, "return": "sh") is the type a variant literal
                 * of it gets (imported_sum_param_type) -- bound or in place.
                 * Left unknown, `let a:str=l.mks()` and `l.pr(l.mks())`
                 * passed --check, and `mt l.mks() {$ci:v v}` drew no E4010,
                 * where one module judges all three. */
                if (user_module_call(cx, call)) {
                    Type *sst = imported_sum_param_type(cx, ret);
                    if (sst) return sst;
                }
                /* 138.3 (c) / 138.11: a SCALAR return a hand-written record
                 * declares (never a "gen":"abi" placeholder, never T!E) --
                 * `let a=str.nowunix(); a/86400` (T-47b), `let c=str.charat(
                 * s;1); str.isdigit(c)` (T-28), `let g=json.getval(o;k);
                 * json.i64(g;..)` (T-32) were all untyped and unjudged.  The
                 * emitter already lowers these returns from the same record
                 * (tki_declared_tag, 127.80), so the checker now agrees. */
                {
                    Type *sst = std_scalar_ret(cx, call);
                    if (sst) return sst;
                    sst = user_narrow_type(cx, call, ret);   /* 127.632 */
                    if (sst) return sst;
                }
                /* 127.224 item 7: a MAP returned from another user module.
                 * Left unknown, `let m=lib.mk()` bound an untyped value; the
                 * emitter decides map vs array from the rtype since 127.52
                 * retired its __map__ tag, so `m.get("b")` lowered as an
                 * array index and trapped RT003.  The interface spells it
                 * `[K:V]` (ir.c), and is adopted only across a user-module
                 * boundary — std interfaces are a hand-written, drifted
                 * surface (check_tki_call) and stay as they were.
                 * 127.227 item 2: K and V are read by tki_compound_type, so a
                 * compound value (`[str:[tok]]`, `[str:[i64]]`) is typed
                 * too; the scalar-only reading left it unknown, and
                 * `g.get("a")` on it lowered as an array index (RT003).
                 * Only a map is adopted here; an array return stays unknown
                 * as before. */
                char pb[256];
                const char *mp = import_module_path(cx, ab, pb, sizeof pb);
                size_t rl = strlen(ret);
                /* 127.377: a function returned from another user module,
                 * `(i64):i64`.  Left unknown, `let g=l.getf(); g(4)` was
                 * no function value and lowered the call as its argument. */
                if (mp && strncmp(mp, "std.", 4) != 0 && ret[0] == '(') {
                    Type *ft = tki_compound_type(cx, ret, rl, 0);
                    if (func_has_sig(ft)) return ft;
                }
                if (mp && strncmp(mp, "std.", 4) != 0 && rl > 4
                    && ret[0] == '[' && ret[rl - 1] == ']') {
                    Type *mt = tki_compound_type(cx, ret, rl, 0);
                    if (mt && mt->kind == TY_MAP) return mt;
                    /* 127.308: an array of str/bool/f64 from another user
                     * module (`f=mk():@$str` spelled `[str]`).  Left
                     * unknown, `let a=sl.mk(); \(a.get(0))` printed the
                     * string's address; a same-module call was typed. */
                    if (mt && mt->kind == TY_ARRAY) {
                        Type *at = repr_payload_type(cx, ret);
                        if (at) return at;
                        /* 127.377: an array of function values
                         * (`[(i64):i64]`), whose elements are called as a
                         * same-module `@((i64):i64)`'s are. */
                        if (func_has_sig(mt->elem)) return mt;
                    }
                }
            }
            return NULL;
        }
    }
    char nb[128]; TOKSTR(nb, cx->src, call->children[0]);
    Decl *d = tc_lookup(cx->env->names->module_scope, nb, (int)strlen(nb));
    if (!d || !d->def_node || d->def_node->kind != NODE_FUNC_DECL) return NULL;
    /* 127.169: a local closure of that name is what codegen calls. */
    if (call->children[0]->kind == NODE_IDENT
        && (local_in_force(cx, nb, (int)strlen(nb), call)
            || arm_bind_lookup(cx, nb, (int)strlen(nb), call))) return NULL;
    const Node *fn = d->def_node;
    for (int i = 0; i < fn->child_count; i++) {
        const Node *ch = fn->children[i];
        if (ch && ch->kind == NODE_RETURN_SPEC && ch->child_count > 0)
            return resolve_return_spec(cx, ch);
    }
    return NULL;
}

/*
 * 138.40 (T-39) — the record name a user-module call returns, when no module
 * this file imports (and nothing this file declares) provides that record.
 *
 * `i=srv:server;` where server.tki says `handle` returns `res`, a type of
 * `proto` that this file does not import: the checker cannot adopt the
 * record (imported_struct_type finds nothing), so `r.text` used to be read on
 * an untyped value and pass --check, while codegen -- which registers only
 * the records of imported modules -- refused the same read with E4034.  The
 * spec puts types in module scope only through an import (semantics.md 4.1,
 * 6.1), so the conservative answer is that both refuse.
 *
 * `base` is the field read's receiver: the call itself (`srv.handle(x).text`)
 * or an un-annotated `let`/`mut` bound to it.  Answers only a bare record
 * name; a scalar, a compound spelling (`[..]`, `(..):..`), a `T!E`, a std
 * module and a name this file declares are all left alone (NULL).  The answer
 * is copied into `out`.
 */
static const char *unimported_user_ret(Ctx *cx, const Node *base,
                                       char *out, size_t outsz,
                                       char *callee, size_t calleesz) {
    static const char *const scal[] = {
        "i64","u64","f64","str","bool","void","i8","i16","i32","u8","u16",
        "u32","f32","byte","any",NULL };
    if (!base) return NULL;
    if (base->kind == NODE_IDENT) {
        char nb[128]; TOKSTR(nb, cx->src, base);
        const Node *b = local_in_force(cx, nb, (int)strlen(nb), base);
        if (!b || b->kind == NODE_LOOP_INIT || b->child_count != 2) return NULL;
        base = b->children[1];
        if (!base) return NULL;
    }
    if (base->kind != NODE_CALL_EXPR || !user_module_call(cx, base)) return NULL;
    const Node *cal = base->children[0];
    char ab[128]; TOKSTR(ab, cx->src, cal->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, cal->children[1]);
    const char *ret = imported_func_ret(cx->env->names, ab, mb);
    if (!ret || !*ret) return NULL;
    for (const char *q = ret; *q; q++)
        if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z')
              || (*q >= '0' && *q <= '9') || *q == '_' || *q == TID_SEP)) return NULL;
    for (int i = 0; scal[i]; i++) if (!strcmp(ret, scal[i])) return NULL;
    if (imported_type_lookup(cx->env->names, ret)) return NULL;
    if (tc_lookup(cx->env->names->module_scope, ret, (int)strlen(ret)))
        return NULL;
    snprintf(out, outsz, "%s", ret);
    snprintf(callee, calleesz, "%s.%s", ab, mb);
    return out;
}

/*
 * 138.58 — the same refusal (138.40) for a record of an unimported module
 * that is reached THROUGH another value rather than returned bare: an
 * element of an array or map a user-module call returns (`rs.get(0).text`,
 * `srv.many(x).get(0).text`, `m.get(k).text`), the `$ok` payload of its
 * `T!E` or the `$err` one, a sum type's variant payload bound by an `mt`
 * arm, and a field of an imported record whose own type is such a record
 * (`wr.r.text`).  Codegen registers only the records of imported modules
 * and answers each of these with E4034; --check passed them.
 *
 * decl_spell follows the value back to the declared .tki spelling of its
 * type -- through un-annotated `let`/`mut` bindings, `.get(..)` on an array
 * (`[T]` -> T) or a map (`[K:V]` -> V), an imported record's field, and an
 * `mt` arm binding -- and answers it in `out` ("res", "[res]", "res!perr"),
 * or NULL when the value does not come from a user-module call.  `callee`
 * receives the call it came from.
 */
static const char *decl_elem_spell(Ctx *cx, const Node *coll, char *out,
                                   size_t outsz, char *callee,
                                   size_t calleesz, int depth);
static const char *decl_spell(Ctx *cx, const Node *e, char *out, size_t outsz,
                              char *callee, size_t calleesz, int depth) {
    if (!e || depth > 8) return NULL;
    if (e->kind == NODE_IDENT) {
        char nb[128]; TOKSTR(nb, cx->src, e);
        if (!cx->fn_node) return NULL;
        const Node *use = in_tree_use(cx, e);
        const Node *b = tk_binder_at(cx->fn_node, cx->src, use, nb,
                                     (int)strlen(nb), NULL);
        if (!b) return NULL;
        if (b->kind == NODE_BIND_STMT || b->kind == NODE_MUT_BIND_STMT) {
            if (b->child_count != 2) return NULL;   /* annotated: not judged */
            return decl_spell(cx, b->children[1], out, outsz, callee,
                              calleesz, depth + 1);
        }
        if (b->kind != NODE_MATCH_ARM || b->child_count < 3) return NULL;
        const Node *root = cx->fn_node;
        const Node *mt = parent_of(root, b);
        if (!mt || mt->kind != NODE_MATCH_STMT || mt->child_count < 2)
            return NULL;
        char sc[256];
        if (!decl_spell(cx, mt->children[0], sc, sizeof sc, callee, calleesz,
                        depth + 1)) return NULL;
        char lb[128]; TOKSTR(lb, cx->src, b->children[0]);
        const char *lab = lb[0] == '$' ? lb + 1 : lb;
        char *bang = strchr(sc, '!');
        if (bang) {                               /* a T!E */
            *bang = '\0';
            if (!strcmp(lab, "ok")) { snprintf(out, outsz, "%s", sc); return out; }
            if (!strcmp(lab, "err")) { snprintf(out, outsz, "%s", bang + 1); return out; }
            return NULL;
        }
        const ImportedType *st = imported_type_lookup(cx->env->names, sc);
        if (st && st->is_sum) {
            for (int i = 0; i < st->field_count; i++)
                if (st->field_names[i] && !strcmp(st->field_names[i], lab)
                    && st->field_types && st->field_types[i]) {
                    snprintf(out, outsz, "%s", st->field_types[i]);
                    return out;
                }
            return NULL;
        }
        if (!strcmp(lab, "ok")) { snprintf(out, outsz, "%s", sc); return out; }
        return NULL;
    }
    if (e->kind == NODE_FIELD_EXPR && e->child_count >= 2) {
        Type *bt = e->children[0] ? e->children[0]->rtype : NULL;
        char fb[128]; TOKSTR(fb, cx->src, e->children[1]);
        if (!bt || bt->kind != TY_STRUCT || !bt->name) return NULL;
        const ImportedType *it = imported_type_lookup(cx->env->names, bt->name);
        if (!it || it->is_sum || it->is_std) return NULL;
        for (int i = 0; i < it->field_count; i++)
            if (it->field_names[i] && !strcmp(it->field_names[i], fb)
                && it->field_types && it->field_types[i]) {
                snprintf(out, outsz, "%s", it->field_types[i]);
                snprintf(callee, calleesz, "the field '%s' of '$%s'", fb, bt->name);
                return out;
            }
        return NULL;
    }
    if (e->kind == NODE_INDEX_EXPR && e->child_count == 2)  /* `.get(i)` */
        return decl_elem_spell(cx, e->children[0], out, outsz, callee,
                               calleesz, depth);
    if (e->kind != NODE_CALL_EXPR || e->child_count < 1) return NULL;
    const Node *cal = e->children[0];
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2) return NULL;
    if (user_module_call(cx, e)) {
        char ab[128]; TOKSTR(ab, cx->src, cal->children[0]);
        char mb[128]; TOKSTR(mb, cx->src, cal->children[1]);
        const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
        if (!f || f->abi_ret) return NULL;
        /* a `T!E` export records T as okret and an empty ret (127.180) */
        const char *rt = (f->ret && f->ret[0]) ? f->ret : f->okret;
        if (!rt || !rt[0]) return NULL;
        if (f->errty && f->errty[0] && !strchr(rt, '!'))
            snprintf(out, outsz, "%s!%s", rt, f->errty);
        else
            snprintf(out, outsz, "%s", rt);
        snprintf(callee, calleesz, "'%s.%s'", ab, mb);
        return out;
    }
    /* `.get(..)` on an array or a map a user-module call returns */
    char mb[64]; TOKSTR(mb, cx->src, cal->children[1]);
    if (strcmp(mb, "get") != 0 || e->child_count != 2) return NULL;
    return decl_elem_spell(cx, cal->children[0], out, outsz, callee,
                           calleesz, depth);
}
/* decl_elem_spell -- the element spelling of the `[T]` (T) or `[K:V]` (V)
 * that decl_spell answers for `coll`. */
static const char *decl_elem_spell(Ctx *cx, const Node *coll, char *out,
                                   size_t outsz, char *callee,
                                   size_t calleesz, int depth) {
    char rs[256];
    if (!decl_spell(cx, coll, rs, sizeof rs, callee, calleesz,
                    depth + 1)) return NULL;
    size_t n = strlen(rs);
    if (n < 3 || rs[0] != '[' || rs[n - 1] != ']') return NULL;
    rs[n - 1] = '\0';
    const char *in = rs + 1, *el = in;
    int lvl = 0;
    for (const char *q = in; *q; q++) {           /* a top-level ':' => map */
        if (*q == '[' || *q == '(') lvl++;
        else if (*q == ']' || *q == ')') lvl--;
        else if (*q == ':' && lvl == 0) { el = q + 1; break; }
    }
    snprintf(out, outsz, "%s", el);
    return out;
}
/*
 * 127.714 -- the type of a value for a COMPARISON, where infer() left it
 * unknown.
 *
 * infer() does not type every value that crosses a module boundary: an array
 * or map of records (127.227, 127.308), and anything of a type whose module
 * this file does not import (138.40), have no layout it can hand on, and the
 * emitter lowers them by that.  Unknown matches everything, so one module's
 * records went where another's are read, by the wrong layout.  Which type
 * they are IS known: the interface spells it.  judged() reads that spelling,
 * and the value-flow checks compare with it; it is never stored as an rtype,
 * so what an accepted program lowers to does not change.
 *
 * Only a type that names a record or sum is answered.  A scalar infer() left
 * unknown was left so by other rules (138.3), and stays.
 */
#define NOMINAL_NO_LAYOUT (-1)   /* field_count: a name, compared by name only */
static Type *nominal_leaf(Ctx *cx, const char *nm) {
    Type *t = imported_sum_param_type(cx, nm);
    if (t) return t;
    if (imported_type_lookup(cx->env->names, nm) || type_decl_named(cx, nm)) return NULL;
    const char *own = tid_owner(nm, NULL);
    if (!own) return NULL;
    /* An opaque std handle is the i64 it is at the ABI (opaque_handle_type),
     * from whichever module it comes. */
    const ImportedType *it = interface_type_lookup(cx->env->names, nm);
    int is_std = !strncmp(own, "std.", 4);
    if (is_std && !it) return NULL;
    t = mk_type(cx->env->arena, TY_STRUCT);
    if (!t) return NULL;
    t->name = ty_intern(cx->env->arena, nm);
    t->field_count = is_std && !it->is_sum && it->field_count == 0 ? 0 : NOMINAL_NO_LAYOUT;
    return t;
}
static Type *nominal_spell(Ctx *cx, const char *sp) {
    int was = cx->nominal;
    cx->nominal = 1;
    Type *t = sp ? tki_compound_type(cx, sp, strlen(sp), 0) : NULL;
    cx->nominal = was;
    return t;
}
/* TY_UNKNOWN at any depth of `t`'s shape; a record's own fields are not. */
static int shape_unknown(const Type *t, int depth) {
    if (!t || t->kind == TY_UNKNOWN) return 1;
    if (depth > 6 || t->kind == TY_STRUCT) return 0;
    if (t->elem && shape_unknown(t->elem, depth + 1)) return 1;
    if (t->kind == TY_MAP || t->kind == TY_FUNC)
        for (int i = 0; i < t->field_count; i++)
            if (shape_unknown(t->field_types ? t->field_types[i] : NULL, depth + 1)) return 1;
    return 0;
}
static int names_a_type(const Type *t, int depth) {
    if (!t || depth > 6) return 0;
    if (t->kind == TY_STRUCT) return t->name != NULL;
    if (names_a_type(t->elem, depth + 1)) return 1;
    if (t->kind == TY_MAP || t->kind == TY_FUNC)
        for (int i = 0; t->field_types && i < t->field_count; i++)
            if (names_a_type(t->field_types[i], depth + 1)) return 1;
    return 0;
}
static const Type *nominal_of(Ctx *cx, const Node *e, const Type *t, int depth);
static const Type *union_held(Ctx *cx, const Node *n, const Type *t, int depth);
static Type *recv_map_fn_sig(Ctx *cx, const Node *a);   /* 127.550 */
static const Type *mk_nominal_array(Ctx *cx, const Type *el) {
    Type *a = el ? mk_type(cx->env->arena, TY_ARRAY) : NULL;
    if (a) a->elem = (Type *)el;
    return a;
}
/* The type of field or variant `f` of the record or sum `st`, or NULL. */
static const Type *nominal_member(Ctx *cx, const Type *st, const char *f) {
    if (!st || st->kind != TY_STRUCT || !st->name || st->field_count <= 0) return NULL;
    if (*f == '$') f++;
    for (int i = 0; i < st->field_count; i++) {
        const char *fn = st->field_names ? st->field_names[i] : NULL;
        if (!fn || strcmp(fn[0] == '$' ? fn + 1 : fn, f)) continue;
        const Type *ft = st->field_types ? st->field_types[i] : NULL;
        if (ft && !shape_unknown(ft, 0)) return ft;
        const ImportedType *it = type_decl_named(cx, st->name) ? NULL
                               : imported_type_lookup(cx->env->names, st->name);
        return it && i < it->field_count && it->field_types
             ? nominal_spell(cx, it->field_types[i]) : ft;
    }
    return NULL;
}
/* Is `n` a lookup `c.get(k)`, through the names and `if` branches between? */
static int yields_lookup(Ctx *cx, const Node *n, int depth) {
    if (!n || depth > 8) return 0;
    if (n->kind == NODE_INDEX_EXPR) return 1;
    if (n->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, n);
        return b && (b->kind == NODE_BIND_STMT || b->kind == NODE_MUT_BIND_STMT)
            && b->child_count == 2 && yields_lookup(cx, b->children[1], depth + 1);
    }
    if (n->kind == NODE_IF_STMT)
        for (int i = 1; i < n->child_count && i < 3; i++) {
            const Node *br = n->children[i];
            if (yields_lookup(cx, br && br->kind == NODE_IF_STMT ? br : if_branch_tail_expr(br),
                              depth + 1)) return 1;
        }
    return 0;
}
/* What the `mt` arm `arm` binds: the value of a union or a lookup, an error,
 * or a variant's payload. */
static const Type *nominal_arm(Ctx *cx, const Node *arm, int depth) {
    const Node *m = parent_of(cx->fn_node ? cx->fn_node : cx->root, arm);
    const Node *scr = m && m->kind == NODE_MATCH_STMT && m->child_count > 0 ? m->children[0] : NULL;
    if (!scr || !arm->children[0]) return NULL;
    char tag[128]; TOKSTR(tag, cx->src, arm->children[0]);
    const char *lb = tag[0] == '$' ? tag + 1 : tag;
    const Type *u = union_held(cx, scr, scr->rtype, depth + 1);
    if (!strcmp(lb, "err") || !strcmp(lb, "Err")) {
        const char *en = u ? u->name : NULL;
        return en && en != MAP_LOOKUP_ERR
             ? nominal_spell(cx, en[0] == '$' ? en + 1 : en) : NULL;
    }
    int ok = !strcmp(lb, "ok") || !strcmp(lb, "Ok");
    if (ok && u) return u->elem;
    const Type *v = nominal_of(cx, scr, scr->rtype, depth + 1);
    /* an element of an array, a map's value: a lookup is `V!$err`.  Any other
     * record or sum is matched by its own fields, `$ok` among them. */
    return ok && yields_lookup(cx, scr, 0) ? v : nominal_member(cx, v, lb);
}
/* The type of the values an untyped `mut` binding `b` is assigned: the first
 * `x=E;` or `x=x.push(E);` in the function that says.  Searched once for a
 * binding (nominal_store); an assignment inferred later adds its answer. */
/* `x=1` and `x=x+1` store no record: known without finding x's binding, which
 * a function of many such steps would do for each of them. */
static int scalar_step(Ctx *cx, const Node *asg) {
    const Node *x = asg->children[0], *v = asg->children[1];
    for (int i = 0; i < 64 && v; i++) {
        if (v->kind == NODE_INT_LIT || v->kind == NODE_FLOAT_LIT || v->kind == NODE_STR_LIT
            || v->kind == NODE_BOOL_LIT || v->kind == NODE_UNARY_EXPR) return 1;
        if (v->kind != NODE_BINARY_EXPR) return 0;
        if (v->op != TK_PLUS || v->child_count < 2 || !v->children[0]) return 1;
        const Node *l = v->children[0];
        int self = l->kind == NODE_IDENT && l->tok_len == x->tok_len
                && !memcmp(cx->src + l->tok_start, cx->src + x->tok_start, (size_t)x->tok_len);
        v = v->children[self ? 1 : 0];
    }
    return 0;
}
static struct NomStore *nom_store_of(Ctx *cx, const Node *b) {
    for (int i = cx->nom_store_n; i-- > 0; )
        if (cx->nom_store[i].b == b) return &cx->nom_store[i];
    return NULL;
}
static void nom_store_add(Ctx *cx, const Node *b, const Type *t) {
    struct NomStore *e = nom_store_of(cx, b);
    if (e) { if (!e->t) e->t = t; return; }
    if (cx->nom_store_n == cx->nom_store_cap) {
        int nc = cx->nom_store_cap ? cx->nom_store_cap * 2 : 32;
        struct NomStore *v = (struct NomStore *)arena_alloc(cx->env->arena, (size_t)nc * sizeof *v);
        if (!v) return;
        if (cx->nom_store_n) memcpy(v, cx->nom_store, (size_t)cx->nom_store_n * sizeof *v);
        cx->nom_store = v;
        cx->nom_store_cap = nc;
    }
    cx->nom_store[cx->nom_store_n].b = b;
    cx->nom_store[cx->nom_store_n++].t = t;
}
static const Type *nominal_stored(Ctx *cx, const Node *n, const Node *b, int depth) {
    if (!n) return NULL;
    if (n->kind == NODE_ASSIGN_STMT && n->child_count == 2 && n->children[1]
        && n->children[0] && n->children[0]->kind == NODE_IDENT
        && n->children[0]->tok_len == b->children[0]->tok_len
        && !memcmp(cx->src + n->children[0]->tok_start, cx->src + b->children[0]->tok_start,
                   (size_t)n->children[0]->tok_len)
        && !scalar_step(cx, n) && fnval_binding(cx, n->children[0]) == b) {
        const Type *t = nominal_of(cx, n->children[1], n->children[1]->rtype, depth + 1);
        if (t && (names_a_type(t, 0) || (cx->settling && !shape_unknown(t, 0)))) return t;
    }
    for (int i = 0; i < n->child_count; i++) {
        const Type *t = nominal_stored(cx, n->children[i], b, depth);
        if (t) return t;
    }
    return NULL;
}
/* The result of a receiver method on an array or map whose element or value
 * type nominal_of knows, or of a call through a function value. */
static const Type *nominal_call(Ctx *cx, const Node *e, int depth) {
    const Node *cal = e->child_count > 0 ? e->children[0] : NULL;
    if (!cal) return NULL;
    if (cal->kind != NODE_FIELD_EXPR) {
        const Type *ft = nominal_of(cx, cal, cal->rtype, depth + 1);
        return func_has_sig(ft) && ft->elem && ft->elem->kind != TY_ERROR_TYPE ? ft->elem : NULL;
    }
    if (cal->child_count < 2 || !cal->children[0] || !cal->children[1]) return NULL;
    char mb[16]; TOKSTR(mb, cx->src, cal->children[1]);
    const Type *rt = nominal_of(cx, cal->children[0], cal->children[0]->rtype, depth + 1);
    int push = (!strcmp(mb, "push") || !strcmp(mb, "append")) && e->child_count == 2;
    if (push && !(rt && names_a_type(rt, 0))) {
        const Node *v = e->children[1];
        return mk_nominal_array(cx, nominal_of(cx, v, v->rtype, depth + 1));
    }
    if (!rt) return NULL;
    if (rt->kind == TY_MAP) {
        if (!strcmp(mb, "set")) return rt;
        if (cx->settling && !strcmp(mb, "keys") && rt->elem && rt->elem->kind != TY_UNKNOWN)
            return mk_nominal_array(cx, rt->elem);
        return !strcmp(mb, "getor") && rt->field_count > 0 && rt->field_types
             ? rt->field_types[0] : NULL;
    }
    if (rt->kind != TY_ARRAY) return NULL;
    if (push || !strcmp(mb, "set") || !strcmp(mb, "pop") || !strcmp(mb, "slice")
        || !strcmp(mb, "sort") || !strcmp(mb, "filter")) return rt;
    int is_map = !strcmp(mb, "map") && e->child_count == 2;
    if (!is_map && !((!strcmp(mb, "reduce") || !strcmp(mb, "fold")) && e->child_count == 3))
        return NULL;
    const Node *fa = e->children[e->child_count - 1];
    const Type *sig = recv_map_fn_sig(cx, fa);
    if (sig) sig = nominal_of(cx, fa, sig, depth + 1);
    if (!func_has_sig(sig) || !sig->elem || sig->elem->kind == TY_ERROR_TYPE) return NULL;
    return is_map ? mk_nominal_array(cx, sig->elem) : sig->elem;
}
/* The value a branch of an `if` yields, or NULL. */
static const Type *nominal_branch(Ctx *cx, const Node *br, int depth) {
    const Node *v = br && br->kind == NODE_IF_STMT ? br : if_branch_tail_expr(br);
    return v ? nominal_of(cx, v, v->rtype, depth) : NULL;
}
/* `arm` matches a value that is no union: its `$ok` and `$err` are variants
 * of a sum this file does not import (139.15), not the value itself. */
static int arm_of_sum(Ctx *cx, const Node *arm) {
    const Node *m = parent_of(cx->fn_node ? cx->fn_node : cx->root, arm);
    const Node *scr = m && m->kind == NODE_MATCH_STMT && m->child_count > 0 ? m->children[0] : NULL;
    for (int i = 0; i < 4 && scr && scr->kind == NODE_IDENT; i++) {
        const Node *b = fnval_binding(cx, scr);
        scr = b && (b->kind == NODE_BIND_STMT || b->kind == NODE_MUT_BIND_STMT)
           && b->child_count == 2 ? b->children[1] : NULL;
    }
    char sp[256], cn[260];
    return scr && (scr->kind == NODE_FIELD_EXPR || user_module_call(cx, scr))
        && decl_spell(cx, scr, sp, sizeof sp, cn, sizeof cn, 0) && !strchr(sp, '!');
}
/* `let r=mut.0;if(c){r=xs.get(1)}`: r may still hold the plain value it began
 * with, so what is stored later is not said to be its type.  An array or map
 * is: `mut.0` only stands in for one, and nothing reads the 0 as a number. */
static int begun_plain(Ctx *cx, const Type *it, const Type *st) {
    return cx->settling && it && !shape_unknown(it, 0) && st && !names_a_type(st, 0)
        && st->kind != TY_ARRAY && st->kind != TY_MAP;
}
static Type *std_array_ret(Ctx *cx, const Node *n, int depth);
static const Type *nominal_of(Ctx *cx, const Node *e, const Type *t, int depth) {
    if (!e || depth > 64 || !cx->env->names) return NULL;
    if (t && !shape_unknown(t, 0)) return t;
    /* A chain of copies may be long; branches that both say nothing, nested,
     * double the work at each level, so the whole search is bounded. */
    if (depth == 0) cx->nominal_steps = 4096;
    if (cx->nominal_steps-- <= 0) return NULL;
    char sp[256], cn[260];
    switch (e->kind) {
    case NODE_IDENT: {
        const Node *b = fnval_binding(cx, e);
        if (!b) return NULL;
        if (b->kind == NODE_PARAM)
            return b->child_count > 1 ? resolve_type(cx, b->children[1]) : NULL;
        if (b->kind == NODE_MATCH_ARM) {
            if (arm_of_sum(cx, b)) return NULL;
            if (decl_spell(cx, e, sp, sizeof sp, cn, sizeof cn, 0) && !strchr(sp, '!'))
                return nominal_spell(cx, sp);
            return nominal_arm(cx, b, depth);
        }
        if (b->kind != NODE_BIND_STMT && b->kind != NODE_MUT_BIND_STMT
            && b->kind != NODE_LOOP_INIT) break;
        if (b->child_count > 2) return resolve_type(cx, b->children[1]);
        const Node *in = b->child_count == 2 ? b->children[1] : NULL;
        const Type *it = in ? nominal_of(cx, in, in->rtype, depth + 1) : NULL;
        if (it && names_a_type(it, 0)) return it;
        if (b->kind != NODE_MUT_BIND_STMT || !cx->fn_node || cx->nominal_scan) return it;
        const struct NomStore *se = nom_store_of(cx, b);
        if (se) return begun_plain(cx, it, se->t) ? NULL : se->t ? se->t : it;
        cx->nominal_scan = 1;
        const Type *st = nominal_stored(cx, cx->fn_node, b, depth);
        cx->nominal_scan = 0;
        nom_store_add(cx, b, st);
        return begun_plain(cx, it, st) ? NULL : st ? st : it;
    }
    case NODE_PROPAGATE_EXPR: {
        const Node *o = e->child_count > 0 ? e->children[0] : NULL;
        if (!o) return NULL;
        if (decl_spell(cx, o, sp, sizeof sp, cn, sizeof cn, 0)) {
            char *bang = strrchr(sp, '!');
            if (bang) *bang = '\0';
            return nominal_spell(cx, sp);
        }
        const Type *u = union_held(cx, o, o->rtype, depth + 1);
        return u ? u->elem : nominal_of(cx, o, o->rtype, depth + 1);
    }
    case NODE_ARRAY_LIT: {
        const Node *c0 = e->child_count > 0 ? e->children[0] : NULL;
        return mk_nominal_array(cx, c0 ? nominal_of(cx, c0, c0->rtype, depth + 1) : NULL);
    }
    case NODE_MAP_LIT: {
        const Node *en = e->child_count > 0 ? e->children[0] : NULL;
        const Node *v = en && en->kind == NODE_MAP_ENTRY && en->child_count > 1
                      ? en->children[1] : NULL;
        const Type *vt = v ? nominal_of(cx, v, v->rtype, depth + 1) : NULL;
        Type *mt = vt ? mk_type(cx->env->arena, TY_MAP) : NULL;
        Type **fts = mt ? (Type **)arena_alloc(cx->env->arena, sizeof(Type *)) : NULL;
        if (!fts) return NULL;
        mt->elem = en->children[0] && en->children[0]->rtype
                 ? en->children[0]->rtype : mk_type(cx->env->arena, TY_UNKNOWN);
        mt->field_count = 1;
        mt->field_types = fts;
        fts[0] = (Type *)vt;
        return mt;
    }
    case NODE_IF_STMT: {
        const Type *a = e->child_count > 1 ? nominal_branch(cx, e->children[1], depth + 1) : NULL;
        return a || e->child_count < 3 ? a : nominal_branch(cx, e->children[2], depth + 1);
    }
    case NODE_MATCH_STMT:
        for (int i = 1; i < e->child_count; i++) {
            const Node *arm = e->children[i];
            const Node *body = arm && arm->kind == NODE_MATCH_ARM && arm->child_count > 2
                             ? arm->children[2] : NULL;
            if (!body || body->kind == NODE_RETURN_STMT) continue;
            const Type *a = nominal_of(cx, body, body->rtype, depth + 1);
            if (a && (names_a_type(a, 0) || (cx->settling && !shape_unknown(a, 0)))) return a;
        }
        return NULL;
    case NODE_BINARY_EXPR: {      /* a concatenation */
        const Node *l = e->op == TK_PLUS && e->child_count > 0 ? e->children[0] : NULL;
        const Type *a = l ? nominal_of(cx, l, l->rtype, depth + 1) : NULL;
        if (l && !(a && names_a_type(a, 0)) && e->child_count > 1 && e->children[1])
            a = nominal_of(cx, e->children[1], e->children[1]->rtype, depth + 1);
        return a && a->kind == TY_ARRAY ? a : NULL;
    }
    case NODE_INDEX_EXPR: {       /* `.get(i)` */
        const Node *c = e->child_count > 0 ? e->children[0] : NULL;
        const Type *a = c ? nominal_of(cx, c, c->rtype, depth + 1) : NULL;
        if (a && a->kind == TY_MAP)
            return a->field_count > 0 && a->field_types ? a->field_types[0] : NULL;
        if (a) return a->kind == TY_ARRAY ? a->elem : NULL;
        break;
    }
    case NODE_CALL_EXPR: {
        const Type *r = user_module_call(cx, e) ? NULL : nominal_call(cx, e, depth);
        if (r) return r;
        break;
    }
    case NODE_FIELD_EXPR: {
        if (decl_spell(cx, e, sp, sizeof sp, cn, sizeof cn, 0) || e->child_count < 2) break;
        const Node *bn = e->children[0];
        char fb[128]; TOKSTR(fb, cx->src, e->children[1]);
        return nominal_member(cx, nominal_of(cx, bn, bn->rtype, depth + 1), fb);
    }
    default: break;
    }
    /* `s.split` is declared `[str]`: infer() leaves it unknown, and the emitter
     * reads that record for the call but not for what is made of it. */
    if (cx->settling && e->kind == NODE_CALL_EXPR) {
        const Type *sa = std_array_ret(cx, e, 0);
        if (sa) return sa;
    }
    if (!decl_spell(cx, e, sp, sizeof sp, cn, sizeof cn, 0)) return NULL;
    /* `(T):R!E` is a function whose call is fallible when infer() says so */
    if (strchr(sp, '!') && !(sp[0] == '(' && func_has_sig(t))) return NULL;
    return nominal_spell(cx, sp);
}
/* The union `T!E` a call into another user module is declared to return, or
 * a binding holds, or NULL. */
static const Type *declared_union(Ctx *cx, const Node *n) {
    char sp[256], cn[260];
    if (!decl_spell(cx, n, sp, sizeof sp, cn, sizeof cn, 0)) return NULL;
    char *bang = strchr(sp, '!');
    if (!bang || !bang[1]) return NULL;
    *bang = '\0';
    Type *u = mk_type(cx->env->arena, TY_ERROR_TYPE);
    if (!u) return NULL;
    u->elem = nominal_spell(cx, sp);
    if (!u->elem) u->elem = mk_type(cx->env->arena, TY_UNKNOWN);
    u->name = ty_intern(cx->env->arena, bang + 1);
    return u;
}
/* The union `n` holds, `t` being infer()'s answer for it, or NULL. */
static const Type *union_held(Ctx *cx, const Node *n, const Type *t, int depth) {
    if (!n || depth > 64) return NULL;
    /* 127.755: an `if` has two branches to follow, so a chain of n of them
     * took 2^n steps; one search has one budget, as nominal_of's. */
    if (depth == 0) cx->nominal_steps = 4096;
    if (cx->nominal_steps-- <= 0) return NULL;
    if (t && t->kind == TY_ERROR_TYPE) return t;
    if (t && (t->kind == TY_STR || t->kind == TY_BOOL || is_numeric(t))) return NULL;
    if (n->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, n);
        if (!b || (b->kind != NODE_BIND_STMT && b->kind != NODE_MUT_BIND_STMT)
            || b->child_count != 2 || !b->children[1]) return NULL;
        const Type *it = std_slot_union(cx, b->children[1]);
        return union_held(cx, b->children[1], it ? it : b->children[1]->rtype, depth + 1);
    }
    if (n->kind == NODE_IF_STMT) {
        for (int i = 1; i < n->child_count && i < 3; i++) {
            const Node *br = n->children[i];
            const Node *v = br && br->kind == NODE_IF_STMT ? br : if_branch_tail_expr(br);
            const Type *u = v ? union_held(cx, v, v->rtype, depth + 1) : NULL;
            if (u) return u;
        }
        return NULL;
    }
    if (n->kind != NODE_CALL_EXPR) return NULL;
    const Type *du = declared_union(cx, n);
    const Node *cal = n->child_count > 0 ? n->children[0] : NULL;
    if (du || !cal || cal->kind == NODE_FIELD_EXPR) return du;
    const Type *ft = nominal_of(cx, cal, cal->rtype, depth + 1);
    return func_has_sig(ft) && ft->elem && ft->elem->kind == TY_ERROR_TYPE ? ft->elem : NULL;
}
/* `t`, the type infer() gave `n`; where that is unknown, or holds an unknown,
 * the declared one when it names a type. */
static const Type *judged(Ctx *cx, const Node *n, const Type *t) {
    if (t && !shape_unknown(t, 0)) return t;
    const Type *d = nominal_of(cx, n, t, 0);
    return d && names_a_type(d, 0) ? d : t;
}

/* unimported_type_name — `sp` without its `$` when it is a bare type name that
 * no imported module and nothing this file declares provides (the 138.40
 * test), else NULL. */
static const char *unimported_type_name(Ctx *cx, const char *sp,
                                        char *out, size_t outsz) {
    static const char *const scal[] = {
        "i64","u64","f64","str","bool","void","i8","i16","i32","u8","u16",
        "u32","f32","byte","any",NULL };
    const char *r = sp[0] == '$' ? sp + 1 : sp;
    if (!*r) return NULL;
    for (const char *q = r; *q; q++)
        if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z')
              || (*q >= '0' && *q <= '9') || *q == '_' || *q == TID_SEP)) return NULL;
    for (int i = 0; scal[i]; i++) if (!strcmp(r, scal[i])) return NULL;
    if (imported_type_lookup(cx->env->names, r)) return NULL;
    if (tc_lookup(cx->env->names->module_scope, r, (int)strlen(r))) return NULL;
    snprintf(out, outsz, "%s", r);
    return out;
}
/* unimported_decl_rec — the same for the type decl_spell answers for `base`. */
static const char *unimported_decl_rec(Ctx *cx, const Node *base,
                                       char *out, size_t outsz,
                                       char *callee, size_t calleesz) {
    char sp[256];
    callee[0] = '\0';
    if (decl_spell(cx, base, sp, sizeof sp, callee, calleesz, 0))
        return unimported_type_name(cx, sp, out, outsz);
    /* 127.714: and of a value no one call returned: an `if`, a match, an
     * element of a literal. */
    const Type *t = nominal_of(cx, base, base->rtype, 0);
    if (!t || t->kind != TY_STRUCT || !t->name || t->field_count != NOMINAL_NO_LAYOUT)
        return NULL;
    const char *own = tid_owner(t->name, NULL);
    snprintf(callee, calleesz, "module '%s'", own ? own : "?");
    snprintf(out, outsz, "%s", t->name);
    return out;
}

/*
 * 139.15 — the rest of 138.40/138.58: an `mt` that needs the layout of a type
 * whose module this file does not import.  Three forms passed --check and
 * built a program that crashed or answered a wrong value:
 *   - the matched value IS such a type: only its declaration says which tag an
 *     arm label selects, so `mt a.rk(3) {$ok:v ..;$err:e ..}` over a sum with
 *     variants $ok and $err was lowered as a result match on the box address
 *     (labels codegen could not mistake stopped the build with E9005);
 *   - `$err:e` of a `T!E` whose E is such a type, with `e` used: codegen
 *     cannot size the payload box and bound `e` to 0;
 *   - an arm of such a `T!E` that names a variant of E.
 * E4034 as for a field read; an `e` the body never uses needs no layout.
 * This is also what lets lint's unused-import see that the import is needed
 * (it re-checks the file without it).  The receiver of a field read and the
 * scrutinee of a nested `mt` are left to their own report.
 */
static const Node *mt_payload_use(Ctx *cx, const Node *n, const Node *arm,
                                  const char *nm, int nl) {
    if (!n) return NULL;
    if (n->kind == NODE_IDENT)
        return n->tok_len == nl && !memcmp(cx->src + n->tok_start, nm, (size_t)nl)
               && tk_binder_at(cx->fn_node, cx->src, in_tree_use(cx, n), nm, nl,
                               NULL) == arm ? n : NULL;
    for (int i = 0; i < n->child_count; i++) {
        const Node *c = n->children[i];
        if (!c) continue;
        if (n->kind == NODE_FIELD_EXPR && (i == 1 || c->kind == NODE_IDENT)) continue;
        if (n->kind == NODE_MATCH_STMT && i == 0 && c->kind == NODE_IDENT) continue;
        /* a name being bound is not a use: a nested `$err:e e` */
        if (n->kind == NODE_MATCH_ARM && i == 1) continue;
        if ((n->kind == NODE_BIND_STMT || n->kind == NODE_MUT_BIND_STMT
             || n->kind == NODE_LOOP_INIT || n->kind == NODE_PARAM) && i == 0) continue;
        const Node *u = mt_payload_use(cx, c, arm, nm, nl);
        if (u) return u;
    }
    return NULL;
}
/* Is `n` a map's `.get(k)`, through `let`s and both branches of an `if`? */
static int is_map_lookup(Ctx *cx, const Node *n, int depth) {
    if (!n || depth > 8) return 0;
    if (n->kind == NODE_INDEX_EXPR && n->child_count > 0 && n->children[0]) {
        const Type *b = nominal_of(cx, n->children[0], n->children[0]->rtype, 0);
        return b && b->kind == TY_MAP;
    }
    if (n->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, n);
        return b && b->kind == NODE_BIND_STMT && b->child_count == 2
            && is_map_lookup(cx, b->children[1], depth + 1);
    }
    if (n->kind != NODE_IF_STMT || n->child_count < 3) return 0;
    for (int i = 1; i < 3; i++) {
        const Node *br = n->children[i];
        if (!is_map_lookup(cx, br && br->kind == NODE_IF_STMT ? br : if_branch_tail_expr(br),
                           depth + 1)) return 0;
    }
    return 1;
}
static void check_mt_layout(Ctx *cx, const Node *mt) {
    const Node *scr = mt->children[0];
    char rn[128], cn[260], got[160], msg[700], sp[256];
    if (!scr || !cx->fn_node || !cx->env->names) return;
    /* `d.get(k)` of a map with an `$ok` or `$err` arm matches the lookup, whose
     * arms need no layout (semantics.md 10.1).  An array's element may be a sum
     * with variants of those names, which they then match, and only its
     * declaration tells (C2689, 127.763). */
    int lookup = 0;
    for (int i = 1; i < mt->child_count; i++) {
        const Node *arm = mt->children[i];
        if (!arm || arm->kind != NODE_MATCH_ARM || arm->child_count < 1 || !arm->children[0]) continue;
        char lb[128]; TOKSTR(lb, cx->src, arm->children[0]);
        const char *l = lb[0] == '$' ? lb + 1 : lb;
        lookup |= !strcmp(l, "ok") || !strcmp(l, "err");
    }
    if (!(lookup && is_map_lookup(cx, scr, 0))
        && unimported_decl_rec(cx, scr, rn, sizeof rn, cn, sizeof cn)) {
        if (!tc_first_report(cx, mt) || !tc_can_emit(cx)) return;
        snprintf(msg, sizeof msg,
                 "the arms of this match cannot be selected: the matched value is "
                 "'$%s' (from %s), a type of a module this file does not import",
                 rn, cn);
        snprintf(got, sizeof got, "$%s", rn);
        diag_emit(DIAG_ERROR, E4034, scr->start, scr->line, scr->col, msg,
                  "expected", "a value of an established type", "got", got,
                  (const char *)NULL);
        return;
    }
    cn[0] = '\0';
    if (!decl_spell(cx, scr, sp, sizeof sp, cn, sizeof cn, 0)) return;
    const char *bang = strchr(sp, '!');
    if (!bang || !unimported_type_name(cx, bang + 1, rn, sizeof rn)) return;
    for (int i = 1; i < mt->child_count; i++) {
        const Node *arm = mt->children[i];
        if (!arm || arm->kind != NODE_MATCH_ARM || arm->child_count < 1
            || !arm->children[0]) continue;
        char lb[128]; TOKSTR(lb, cx->src, arm->children[0]);
        const char *lab = lb[0] == '$' ? lb + 1 : lb;
        const Node *at = NULL;
        if (!strcmp(lab, "ok") || !strcmp(lab, "Ok")) continue;
        if (!strcmp(lab, "err") || !strcmp(lab, "Err")) {
            if (arm->child_count > 2 && arm->children[1])
                at = mt_payload_use(cx, arm->children[2], arm,
                                    cx->src + arm->children[1]->tok_start,
                                    arm->children[1]->tok_len);
        } else at = arm->children[0];
        if (!at || !tc_first_report(cx, at) || !tc_can_emit(cx)) continue;
        if (at == arm->children[0])
            snprintf(msg, sizeof msg,
                     "the arm '$%s' cannot be selected: the error type of this match "
                     "is '$%s' (from %s), a type of a module this file does not import",
                     lab, rn, cn);
        else
            snprintf(msg, sizeof msg,
                     "the '$err' value of this match cannot be read: it is '$%s' (from "
                     "%s), a type of a module this file does not import", rn, cn);
        snprintf(got, sizeof got, "$%s", rn);
        diag_emit(DIAG_ERROR, E4034, at->start, at->line, at->col, msg,
                  "expected", "a value of an established type", "got", got,
                  (const char *)NULL);
    }
}

/*
 * bind_init_type — the type of an *un-annotated* binding `let x = init`,
 * recovered from its initialiser, or NULL when the checker must keep the
 * binding unknown.
 *
 *   NODE_STRUCT_LIT / NODE_FIELD_EXPR → adopted when map/struct (113.B.12).
 *   NODE_CALL_EXPR                    → the callee's declared return type
 *                                       (127.40); stdlib and void calls stay
 *                                       unknown.
 *   NODE_IDENT                        → the source binding's type, so a chain
 *                                       `let a=mk(); let b=a;` stays typed
 *                                       (127.40). Depth-capped: `let a=a;`
 *                                       would otherwise recurse forever.
 *
 * `bn` is the binding node; children are [name, init] (un-annotated form).
 */
static Type *infer(Ctx *cx, const Node *node);

/*
 * 127.180 — the value of `let x = mt scr {$ok:v v; $err:e <anything>}`.
 *
 * Codegen types an `mt` expression by its FIRST arm that is not an early
 * return, and when that arm's body is the bare binding of an `$ok` arm the
 * value is the scrutinee's ok payload (expr_llvm_type / emit_expr, llvm.c
 * NODE_MATCH_STMT).  The checker kept every `mt`-bound local TY_UNKNOWN, so
 * `cfg.nosuchfield` after `let cfg=mt result {$ok:v v;$err:e 0}` type-checked
 * and codegen lowered the unknown field to slot 0 — while the same field on a
 * directly bound `$ookecfg` was E4025.
 *
 * This answers that one shape, the one codegen answers the same way, and
 * nothing else: another first arm, a sum-type scrutinee, or a scrutinee whose
 * ok type is not known leaves the binding unknown exactly as before.  The
 * other arms are not consulted; codegen does not consult them either.
 *
 * mt_ok_payload_type is the `T` of a scrutinee that is a `T!E` call — a user
 * function's return spec, or an imported export's "return" beside its
 * "error" key or inline `T!E` spelling (imported struct records, the 127.66
 * rule; the inline form since 138.21/138.33) — or a local
 * `let` bound to such a call.
 */
/*
 * repr_payload_type -- 127.297 / 127.302 / 127.308.  The type an interface
 * spelling states when it says something about the value's
 * REPRESENTATION: a `str`, `bool` or `f64` scalar, or an array (to any
 * nesting) of `str`, `bool` or `f64` elements.  The emitter lowers each of those differently from the i64 it
 * assumes for an untyped value (an i8* element, an i1 rendered true/false,
 * a double read by bitcast), so leaving them unknown printed pointers, 1/0
 * and raw f64 bit patterns at exit 0.  Integers (`i64`, `u64`, `[i64]`) add
 * nothing the i64 default does not render and stay unknown -- adopting
 * `i64` drew new W1001s on `$ok:v (v as u64)` over str.toint -- as do
 * struct-element arrays and maps (their own rules: 136.28, 127.224 item 7)
 * and a scalar `f32`.  An array of `f32` IS adopted (127.313): its
 * elements are stored as double bits and the subscript reads them so.
 */
static int repr_elem(const Type *e) {
    for (int d = 0; e && d < 6; d++, e = e->elem) {
        if (e->kind == TY_STR || e->kind == TY_BOOL || e->kind == TY_F64) return 1;
        /* 127.313: an f32 ELEMENT is stored as double bits (fpext+bitcast)
         * and the subscript now reads it as a double, so it is adopted too.
         * A scalar f32 return is not (repr_payload_type below). */
        if (e->kind == TY_F32) return 1;
        if (e->kind != TY_ARRAY) return 0;
    }
    return 0;
}
static Type *repr_payload_type(Ctx *cx, const char *sp) {
    if (!sp || !*sp) return NULL;
    size_t sl = strlen(sp);
    Type *t = tki_compound_type(cx, sp, sl, 0);
    if (!t) return NULL;
    if (t->kind == TY_ARRAY) return repr_elem(t->elem) ? t : NULL;
    if (t->kind == TY_STR || t->kind == TY_BOOL || t->kind == TY_F64) return t;
    return NULL;
}

/*
 * repr_value_type -- 127.320 / 127.322.  A map's value type V, adopted for a
 * value read OUT of the map (`m.getor(k;d)`, the `$ok` binding of an `mt`
 * over `m.get(k)`) when V says something about the representation: a `str`,
 * `bool` or `f64` scalar, a map, or an array whose innermost element is one
 * of those (or `f32`, stored as double bits, 127.313).  Left unknown, the
 * emitter read the value as the i64 it assumes: `getor` on a map of arrays
 * printed the element string's address, an f64 its raw bits, a bool 1/0,
 * and a map-valued result lost its value type for the next lookup.
 * A narrow integer is adopted for its width: `m.getor(k;d)+100` on a map of
 * u8 wraps (127.632).  64-bit integers, `f32` scalars and struct values stay
 * unknown, as in repr_payload_type (the i64 default renders an integer;
 * structs and f32 scalars have their own rules).
 */
static Type *repr_value_type(Type *v) {
    if (!v) return NULL;
    if (v->kind == TY_STR || v->kind == TY_BOOL || v->kind == TY_F64
        || v->kind == TY_MAP || is_narrow_int(v)              /* 127.632: its width */
        || func_has_sig(v)) return v;                         /* 127.726: to call it */
    if (v->kind != TY_ARRAY) return NULL;
    const Type *e = v->elem;
    for (int d = 0; e && d < 6 && e->kind == TY_ARRAY; d++) e = e->elem;
    if (e && (repr_elem(e) || e->kind == TY_MAP)) return v;
    return NULL;
}

/* map_getor_type (127.320) -- `m.getor(k;d)` on a map value (not a module
 * alias such as `env.getor`): the map's value type, when repr_value_type
 * adopts it.  The receiver is inferred so a chained receiver
 * (`mm.getor(a;d).getor(b;0.0)`, `n.get("o").getor("i";0.0)`) carries its
 * own type too. */
static Type *map_getor_value(Ctx *cx, const Node *call);
static Type *map_getor_type(Ctx *cx, const Node *call) {
    Type *v = map_getor_value(cx, call);
    /* 127.379: a map of FUNCTION values (`@("i":inc;"d":dbl)`) yields the
     * signature too, so `let f=t.getor("d";inc); f(4)` is a function-value
     * call (fnval_bind_sig), as `t.get` through `mt` and a same-module
     * function value are.  Left unknown, the call lowered as its argument
     * and printed 4 for 8. */
    if (func_has_sig(v)) return v;
    /* 127.571: and a map of task handles, whose element is read as `h()`. */
    if (v && v->kind == TY_TASK) return v;
    return repr_value_type(v);
}
/* The map's value type itself, whatever it is. */
static Type *map_getor_value(Ctx *cx, const Node *call) {
    const Node *cal = call->children[0];
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2
        || !cal->children[0] || !cal->children[1]) return NULL;
    char mb[16]; TOKSTR(mb, cx->src, cal->children[1]);
    if (strcmp(mb, "getor") != 0 || call->child_count != 3) return NULL;
    const Node *rv = cal->children[0];
    if (rv->kind == NODE_TYPE_IDENT) return NULL;
    if (rv->kind == NODE_IDENT) {
        char ab[128]; TOKSTR(ab, cx->src, rv);
        char pb[256];
        if (!alias_shadowed(cx, rv) && import_module_path(cx, ab, pb, sizeof pb))
            return NULL;
    }
    Type *rt = slot_union_base(infer(cx, rv));
    if (!rt || rt->kind != TY_MAP || rt->field_count < 1 || !rt->field_types)
        return NULL;
    return rt->field_types[0];
}

/*
 * user_narrow_type (127.632, review) -- the narrow integer type an interface
 * spells as the result `sp` of `call`, a function of another USER module, or
 * NULL.  Left unknown, `mk.b()+100` with `f=b():u8` was computed at 64 bits
 * (300 for 44) where the same call within one module wraps.  A std interface's
 * narrow scalar stays untyped: its value is an i64 slot (138.3).
 */
static int user_module_call(Ctx *cx, const Node *call);
static Type *user_narrow_type(Ctx *cx, const Node *call, const char *sp) {
    if (!sp || !user_module_call(cx, call)) return NULL;
    char b[64]; size_t n = strcspn(sp, "!");
    if (n == 0 || n >= sizeof b) return NULL;
    memcpy(b, sp, n); b[n] = '\0';
    Type *t = tki_scalar_type(cx->env->arena, b);
    return is_narrow_int(t) ? t : NULL;
}

static Type *narrow_elem_type(Ctx *cx, const Node *base, int unwrapped, int depth);
static int known_value_type(Type *t);
static Type *mt_ok_payload_type(Ctx *cx, const Node *scr, int depth) {
    if (!scr || depth > 2) return NULL;
    if (scr->kind == NODE_IDENT) {
        if (!cx->fn_node) return NULL;
        char nb[128]; TOKSTR(nb, cx->src, scr);
        if (arm_bind_lookup(cx, nb, (int)strlen(nb), scr)) return NULL;
        const Node *bn = find_binding_before(cx->fn_node, cx->src, nb,
                                             (int)strlen(nb), scr);
        if (!bn || (bn->kind != NODE_BIND_STMT && bn->kind != NODE_MUT_BIND_STMT)
            || bn->child_count != 2 || !bn->children[1])
            return NULL;
        return mt_ok_payload_type(cx, bn->children[1], depth + 1);
    }
    /* 127.322: a map lookup `m.get(k)` is the union `V!$err` (127.244); its
     * ok payload is V.  Left unknown, `mt n.get("o"){$ok:x x.get("i")..}`
     * read the inner f64 through an untyped map and printed its bits. */
    if (scr->kind == NODE_INDEX_EXPR) {
        Type *ut = infer(cx, scr);
        if (ut && ut->kind == TY_ERROR_TYPE && ut->slot_lower)
            return repr_value_type(ut->slot_lower);
        /* 127.428: an array lookup `ps.get(i)` -- the checker answers it
         * with the element type itself (NODE_INDEX_EXPR above), and codegen
         * lowers the `$ok` payload as that element.  Left unknown,
         * `mt ps.get(0) {$ok:r r.nosuch;..}` checked clean where
         * `ps.get(0).nosuch` is E4025, and E4011 skipped a bare `$ok:r r`
         * arm against a `$err:e "no"` arm.  Adopted only when the receiver
         * is a typed array and the result is its element type. */
        if (ut && ut->kind != TY_UNKNOWN && ut->kind != TY_VOID
            && scr->child_count == 2 && scr->children[0]) {
            Type *bt = slot_union_base(infer(cx, scr->children[0]));
            if (bt && bt->kind == TY_ARRAY && bt->elem
                && types_equal(bt->elem, ut)) return ut;
            if (is_narrow_int(ut) && narrow_elem_type(cx, scr->children[0], 0, 0)) return ut;
        }
        return NULL;
    }
    if (scr->kind != NODE_CALL_EXPR || scr->child_count < 1 || !scr->children[0])
        return NULL;
    /* 127.571: a read `h()` of a handle sc():T!E answers T.  The callee was
     * typed when the scrutinee was inferred. */
    {
        const Type *ht = scr->children[0]->rtype;
        if (ht && ht->kind == TY_TASK) {
            Type *u = ht->elem;
            return u && u->kind == TY_ERROR_TYPE && known_value_type(u->elem) ? u->elem : NULL;
        }
    }
    const Node *callee = scr->children[0];
    if (callee->kind == NODE_FIELD_EXPR) {
        if (callee->child_count < 2 || !callee->children[0]
            || callee->children[0]->kind != NODE_IDENT || !callee->children[1])
            return NULL;
        char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
        char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
        if (alias_shadowed(cx, callee->children[0])) return NULL;   /* 127.214 */
        const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
        if (!f) return NULL;
        if (!f->okret) {
            /* 127.297 / 127.302: a hand-written std record spells the union
             * inline (`"return": "bool!jsonerr"`) rather than with an
             * "error" key, so its `T` is the spelling before the '!'.  Only
             * a representation-bearing T or an imported std record (138.21
             * opaque, 138.33 fielded, below) is adopted. */
            const char *bang = (f->ret && !f->abi_ret) ? strchr(f->ret, '!') : NULL;
            if (!bang || bang == f->ret || (size_t)(bang - f->ret) >= 128) return NULL;
            { Type *nt = user_narrow_type(cx, scr, f->ret); if (nt) return nt; }
            char okb[128];
            memcpy(okb, f->ret, (size_t)(bang - f->ret));
            okb[bang - f->ret] = '\0';
            /* 138.21: an OPAQUE std record (`"fields": []` -- process's
             * `handle`, vechandle, strbuf, ...) is adopted.  It carries no
             * field layout for codegen to read, and at the ABI it is the
             * i64 handle (opaque_handle_type: integer-compatible), so the
             * only thing typing it adds is the judgment: `$ok:h h; $err:e
             * "oops"` was clean and `process.wait(h)` read the string's
             * bytes as a ProcessHandle.
             * 138.33: a std record WITH fields (`httpresp!httperr`) is
             * adopted too.  Left unknown, `$ok:x x; $err:e "oops"` was clean
             * and `r.nosuch` on the bound value passed --check.  Codegen
             * already lowers the payload by the record's .tki layout, so
             * typing it adds the E4011 arm judgment and E4025 field checks;
             * `$err:e 0` stays clean (E4011's null filler). */
            {
                Type *ost = imported_struct_type(cx, okb, 0);
                if (ost) return ost;
            }
            /* 127.424: an array of std records (`db.many`'s
             * `[dbrow]!dberr`) is adopted as the 127.335 field rule types
             * it.  Left unknown, `$ok:v v` bound an untyped array, so
             * `rs.get(0).cols.get(0).get(1)` printed the string's address
             * where the annotated `let rs:@($dbrow)=..` printed the value. */
            {
                Type *ast = std_record_array_type(cx, okb, 0);
                if (ast) return ast;
            }
            return repr_payload_type(cx, okb);
        }
        Type *st = imported_struct_type(cx, f->okret, 0);
        if (st) return st;
        { Type *nt = user_narrow_type(cx, scr, f->okret); if (nt) return nt; }
        {
            Type *ast = std_record_array_type(cx, f->okret, 0);
            if (ast) return ast;
        }
        /* 127.297 / 127.302: a representation-bearing ok payload -- the
         * interface's `[f64]`, `[str]`, `[bool]` or `bool`, `str`, `f64`.
         * Left unknown, `let r=mt toml.f64arr(..){$ok:v v;..}` bound an
         * untyped array, so `r.get(0)` read the double's bits as an integer
         * (sitofp), and `let c=mt json.bool(..){..}` interpolated as 1. */
        if (f->okret[0] == '(') {   /* 127.761: a function, `$ok:g g(5)` */
            Type *ft = nominal_spell(cx, f->okret);
            if (ft && !shape_unknown(ft, 0)) return ft;
        }
        return repr_payload_type(cx, f->okret);
    }
    Type *rt = callee->kind == NODE_IDENT ? call_decl_ret_type(cx, scr) : NULL;
    /* A call of a closure or another function value: the type the call site
     * has.  Untyped, `mt c(1){$ok:v v}` read a u8 of 200 as -56 (127.632), and
     * `mt fs.get(0)(1){$ok:v v}` (127.713) still did. */
    if (!rt) rt = scr->rtype;
    if (!rt || rt->kind != TY_ERROR_TYPE || !rt->elem) return NULL;
    if (rt->elem->kind == TY_UNKNOWN || rt->elem->kind == TY_VOID) return NULL;
    return rt->elem;
}

/*
 * 127.327 — the value type of a branch tail or `mt` arm body, shared by
 * if_expr_bind_type (127.326) and mt_bind_type: a nested expression-`if` or
 * `mt` is answered by its own rule under the bind_infer_depth guard; any
 * other expression by the rtype memo infer() stored when the binding
 * statement was walked (never by re-walking it, which would repeat its
 * diagnostics).  NULL when unknown.
 */
static Type *if_expr_bind_type(Ctx *cx, const Node *ifn);
static Type *mt_bind_type(Ctx *cx, const Node *m);
static Type *tail_value_type(Ctx *cx, const Node *te) {
    if (!te) return NULL;
    if (te->kind != NODE_IF_STMT && te->kind != NODE_MATCH_STMT) return te->rtype;
    if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
    cx->bind_infer_depth++;
    Type *t = te->kind == NODE_IF_STMT ? if_expr_bind_type(cx, te)
                                       : mt_bind_type(cx, te);
    cx->bind_infer_depth--;
    return t;
}

/* 127.326 / 127.327: t is a value type the checker knows -- not void and
 * not TY_UNKNOWN itself.
 *
 * 127.374: this read "no TY_UNKNOWN anywhere" and asked
 * tk_type_identical(t,t), which answers 1 for the same pointer before
 * looking inside, so a type known only in part (`@(?)`, `@(str:?)`) was
 * always adopted.  That is now the stated rule, not an accident: refusing
 * it (tk_type_has_unknown) left `let d=mt r {$ok:v @("k":s.bytes(..));
 * $err:e <1}` untyped, so `d.get("k")` lowered as an ARRAY read and trapped
 * RT003, and `g(d)` into a str parameter lost its E4031.  A partial type
 * is what the arm's own expression is typed as, and what a direct
 * `let d=@("k":s.bytes(..))` binds (bind_init_type's MAP_LIT case).  Arms
 * must still agree by tk_type_identical, which answers 0 for two distinct
 * types holding an unknown, so only a single value arm (or one shared
 * type) is adopted in part. */
static int known_value_type(Type *t) {
    return t && t->kind != TY_VOID && t->kind != TY_UNKNOWN;
}

/*
 * 127.375 -- do two arm / branch-tail types AGREE?  tk_type_identical, except
 * that TY_UNKNOWN below the top level matches TY_UNKNOWN in the same
 * position.  tk_type_identical answers 0 whenever either side holds an
 * unknown, so two arms of the same partial type -- `@(str:?)` from
 * `@("k":s.bytes("ab"))` and `@("k":s.bytes("cd"))` -- disagreed and the
 * binding was left untyped (`d.get("k")` lowered as an array read and
 * trapped RT003), while a single such arm is adopted (127.374).
 *
 * Both sides must have the same shape (kind, name, element, fields) and be
 * unknown in exactly the same positions; a position unknown in one and
 * known in the other disagrees.  So the agreed type is no more than either
 * arm's own type -- it says nothing about the unknown positions -- and
 * this is not a join rule: `@(str:?)` beside `@(str:@(i64))` stays
 * untyped.  The top level is never unknown here (known_value_type).
 */
static int arm_types_agree(const Type *a, const Type *b) {
    if (!a || !b) return 0;
    if (a->kind == TY_UNKNOWN || b->kind == TY_UNKNOWN) return a->kind == b->kind;
    if (a == b) return 1;
    if (a->kind != b->kind) return 0;
    if ((a->name == NULL) != (b->name == NULL)) return 0;
    if (a->name && a->name != b->name && strcmp(a->name, b->name) != 0) return 0;
    if ((a->elem == NULL) != (b->elem == NULL)) return 0;
    if (a->elem && !arm_types_agree(a->elem, b->elem)) return 0;
    if (a->field_count != b->field_count) return 0;
    for (int i = 0; i < a->field_count; i++) {
        const Type *x = a->field_types ? a->field_types[i] : NULL;
        const Type *y = b->field_types ? b->field_types[i] : NULL;
        if ((x == NULL) != (y == NULL)) return 0;
        if (x && !arm_types_agree(x, y)) return 0;
        const char *xn = a->field_names ? a->field_names[i] : NULL;
        const char *yn = b->field_names ? b->field_names[i] : NULL;
        if ((xn == NULL) != (yn == NULL)) return 0;
        if (xn && xn != yn && strcmp(xn, yn) != 0) return 0;
    }
    return 1;
}

/*
 * 127.327 — the agreed type of an `mt`'s value-yielding arms, or NULL.
 *
 * semantics.md §8.1: "All arm body types must be equal ... The result type
 * of the match expression is the common arm type."  So when the checker
 * knows every non-diverging arm body's type and they are all
 * tk_type_identical, that is the match's type.  An arm that is a `<` return
 * leaves the function (114.47) and yields nothing, as codegen skips it.  An
 * unknown arm, or arms that differ -- including E4011's tolerated shapes
 * (the `0`/`false` null filler beside a pointer arm, an `$err` arm that is a
 * call, u64 beside i64) -- answer NULL.  No join rule.  Codegen types the
 * match by its ok-or-first value arm (llvm.c mt_arm_order); with every arm
 * identical, that arm has the agreed type too.
 *
 * 127.632: an integer literal arm has its siblings' NARROW type, as in the
 * agreement check (E4011) -- `let r=mt e{$x:n n;$y:m 200}` with n:u8 is a u8.
 * Left unknown, `r+100` was computed at 64 bits and gave 300.
 */
static int mt_lit_arms_narrow(const char *src, const Node *m, int end,
                              const Type *to);
static Type *mt_arms_agreed_type(Ctx *cx, const Node *m) {
    Type *agreed = NULL;
    for (int i = 1; i < m->child_count; i++) {
        const Node *arm = m->children[i];
        if (!arm || arm->kind != NODE_MATCH_ARM) continue;
        if (arm->child_count < 3 || !arm->children[2]) return NULL;
        const Node *body = arm->children[2];
        if (body->kind == NODE_RETURN_STMT) continue;
        Type *bt = tail_value_type(cx, body);
        if (!known_value_type(bt)) return NULL;
        if (!agreed) agreed = bt;
        else if (arm_types_agree(agreed, bt)) continue;
        else if (is_narrow_int(agreed) && lit_narrows(cx->src, body, agreed)) continue;
        else if (is_narrow_int(bt) && mt_lit_arms_narrow(cx->src, m, i, bt)) agreed = bt;
        else return NULL;
    }
    return agreed;
}

static Type *mt_bind_type(Ctx *cx, const Node *m) {
    if (!m || m->kind != NODE_MATCH_STMT || m->child_count < 2) return NULL;
    /* 138.2: codegen types the match from its `$ok` arm first, wherever it
     * is written (llvm.c mt_arm_order), so this looks there first too. */
    int oka = 0;
    for (int i = 1; i < m->child_count && !oka; i++) {
        const Node *a = m->children[i];
        if (!a || a->kind != NODE_MATCH_ARM || a->child_count < 1 || !a->children[0]) continue;
        char tg[16]; TOKSTR(tg, cx->src, a->children[0]);
        if (!strcmp(tg, "ok") || !strcmp(tg, "Ok")) oka = i;
    }
    for (int j = (oka ? 0 : 1); j < m->child_count; j++) {
        int i = j == 0 ? oka : j;
        if (oka && j == oka) continue;
        const Node *arm = m->children[i];
        if (!arm || arm->kind != NODE_MATCH_ARM || arm->child_count < 3
            || !arm->children[2])
            continue;
        const Node *body = arm->children[2];
        if (body->kind == NODE_RETURN_STMT) continue;   /* 114.47, as codegen */
        /* This is codegen's arm.  A bare `$ok:v v` is answered with the
         * scrutinee's ok payload type; any other shape by the arms'
         * agreed type (127.327). */
        if (body->kind != NODE_IDENT || !arm->children[0] || !arm->children[1])
            return mt_arms_agreed_type(cx, m);
        char tag[16]; TOKSTR(tag, cx->src, arm->children[0]);
        if (strcmp(tag, "ok") != 0 && strcmp(tag, "Ok") != 0)
            return mt_arms_agreed_type(cx, m);
        char bb[128], vb[128];
        TOKSTR(bb, cx->src, body); TOKSTR(vb, cx->src, arm->children[1]);
        if (strcmp(bb, vb) != 0) return mt_arms_agreed_type(cx, m);
        return mt_ok_payload_type(cx, m->children[0], 0);
    }
    return NULL;
}

/* 127.195: E4011's null-filler tolerance (see NODE_MATCH_STMT). */
static int ptr_kind(const Type *t) {
    return t && (t->kind==TY_STR || t->kind==TY_ARRAY || t->kind==TY_MAP
                 || t->kind==TY_STRUCT);
}
static int null_filler(Ctx *cx, const Node *b) {
    if (!b) return 0;
    char tb[8]; TOKSTR(tb, cx->src, b);
    if (b->kind == NODE_INT_LIT) return strcmp(tb, "0") == 0;
    if (b->kind == NODE_BOOL_LIT) return strcmp(tb, "false") == 0;
    return 0;
}

/*
 * mt_lit_arms_narrow (127.632) -- do all the value-yielding arms of match `m`
 * before child index `end` hold integer (or array) literals that fit `to`?
 * Then the match's type is `to`, the typed arm's: `mt e{$a:n 0;$b:m m}` with
 * m:i32 is an i32, whichever arm is written first.  A `<` arm yields no value
 * and an arm of unknown type is tolerated, as the agreement check does.
 */
static int mt_lit_arms_narrow(const char *src, const Node *m, int end,
                              const Type *to) {
    int seen = 0;
    for (int i = 1; i < end; i++) {
        const Node *arm = m->children[i];
        if (!arm || arm->kind != NODE_MATCH_ARM || arm->child_count < 3) continue;
        const Node *b = arm->children[2];
        if (!b || b->kind == NODE_RETURN_STMT) continue;
        if (!b->rtype || b->rtype->kind == TY_UNKNOWN) continue;
        if (!lit_narrows(src, b, to)) return 0;
        seen = 1;
    }
    return seen;
}

/*
 * 138.22 — the two tails of an expression-`if` must have the same type
 * (spec v0.4 §C: "the two tails must have the same type").  Until this,
 * NODE_IF_STMT returned the then-tail's type and never looked at the other,
 * so `let v=if(c){n}el{"s"}` checked clean and `v` held the string's address
 * as an i64 -- while the same disagreement between `mt` arms is E4011.  The
 * check uses E4011's rule, scoped as narrowly:
 *
 *   - only an `if` whose value is used (not if_discard: a statement `if`'s
 *     branches are free to end in anything);
 *   - only a branch whose value is an expression: a STMT_LIST whose last
 *     statement is an expression statement, or an `el if` (answered by its
 *     own check, its type being its then-tail's).  A tail that is a `<`
 *     return, `br`, a binding, or no statement yields nothing to compare;
 *   - only when both types are known values (TY_UNKNOWN or void tolerated,
 *     as mt tolerates an unresolved arm -- never a refusal on a guess);
 *   - types_equal, plus mt's two widenings: u64 beside i64, and the
 *     literal rule of 127.230 (lit_narrows): an integer literal tail that
 *     fits the other tail's integer type (`if(c){b}el{0}` with b:u8).
 *
 * mt's null filler (`0`/`false` beside a pointer arm) is NOT carried over:
 * it exists for `$ok:v v;$err:e 0` result matches whose failure side is
 * guarded elsewhere, and an `if` has no such side.  No `fix`: which branch
 * is wrong is not decidable (errors.md E4011).
 */
static Type *untyped_value(Ctx *cx, const Node *n, int depth);        /* 127.724 */
static const Node *if_branch_tail_expr(const Node *br) {
    if (!br || br->kind != NODE_STMT_LIST) return NULL;
    const Node *tail = NULL;
    for (int i = 0; i < br->child_count; i++) if (br->children[i]) tail = br->children[i];
    if (!tail || tail->kind != NODE_EXPR_STMT || tail->child_count < 1) return NULL;
    return tail->children[0];
}
static void if_tails_agree(Ctx *cx, const Node *ifn, const Type *a, const Type *b) {
    const Node *ba = ifn->children[1], *bb = ifn->children[2];
    if (!ba || !bb) return;
    const Node *ea = if_branch_tail_expr(ba), *eb = if_branch_tail_expr(bb);
    if (!ea && ba->kind != NODE_IF_STMT) return;
    if (!eb && bb->kind != NODE_IF_STMT) return;
    a = judged(cx, ea ? ea : ba, a);                                  /* 127.714 */
    b = judged(cx, eb ? eb : bb, b);
    int ua = !a || a->kind == TY_UNKNOWN, ub = !b || b->kind == TY_UNKNOWN;
    if (ua) a = untyped_value(cx, ea ? ea : ba, 0);                   /* 127.724 */
    if (ub) b = untyped_value(cx, eb ? eb : bb, 0);
    if ((ua || ub) && is_integer(a) && is_integer(b)) return;
    if (!a || !b || a->kind == TY_UNKNOWN || b->kind == TY_UNKNOWN
        || a->kind == TY_VOID || b->kind == TY_VOID) return;
    if (types_equal(a, b)) return;
    if ((a->kind == TY_U64 && b->kind == TY_I64) || (a->kind == TY_I64 && b->kind == TY_U64))
        return;
    if (ea && lit_narrows(cx->src, ea, b)) return;
    if (eb && lit_narrows(cx->src, eb, a)) return;
    const Node *at = eb ? eb : bb;
    if (!tc_first_report(cx, ifn) || !tc_can_emit(cx)) return;
    char msg[256];
    snprintf(msg, sizeof(msg),
             "if branches have inconsistent types: '%s' vs '%s'",
             type_name(a), type_name(b));
    diag_emit(DIAG_ERROR, E4011, at->start, at->line, at->col, msg,
              "expected", type_name(a), "got", type_name(b), (const char *)NULL);
}

/*
 * 127.195 — the type of an `mt` arm's binding while its body is inferred.
 *
 * Only the `$ok:v` arm of a `T!E` scrutinee is answered, with the ok payload
 * type `T` that 127.180 already reads for codegen's first-arm value
 * (mt_ok_payload_type).  Every other binding — `$err:e`, a sum-type
 * variant's payload, an ok payload whose type is not known — stays
 * TY_UNKNOWN, which checks nothing about it but still shadows whatever else
 * carries the name.
 */
/*
 * 127.337 -- the `$ok` payload of a std call whose interface declares an
 * `i64!E` return (`str.toint` is `"return": "i64!parseerr"`), or NULL.
 * mt_ok_payload_type leaves i64 unadopted (it is not representation-bearing:
 * an unknown already lowers as i64), so the `$ok` arm binding of
 * `let v=mt s.toint(x) {$ok:n n;$err:e "bad"}` was unknown, that arm was
 * skipped as unresolved, and E4011 never compared it with the str arm --
 * the binary stored the string's pointer in an i64 slot and crashed.  Used
 * ONLY for the arm binding while the match's arms are judged (arm_bind_type),
 * not for the bound `let`'s type.  Only `i64` exactly, from a typed record
 * (never `"gen":"abi"`, whose i64 is a placeholder); narrow and unsigned
 * widths stay unknown, as in std_scalar_ret (138.3).  An identifier
 * scrutinee is followed to its `let` initialiser, as in mt_ok_payload_type.
 */
static Type *std_i64_ok_payload(Ctx *cx, const Node *scr, int depth) {
    if (!scr || depth > 2 || !cx->env || !cx->env->names) return NULL;
    /* `let r=s.toint(x); mt r {..}`: the let's initialiser, as
     * mt_ok_payload_type resolves an identifier scrutinee. */
    if (scr->kind == NODE_IDENT) {
        if (!cx->fn_node) return NULL;
        char nb[128]; TOKSTR(nb, cx->src, scr);
        if (arm_bind_lookup(cx, nb, (int)strlen(nb), scr)) return NULL;
        const Node *bn = find_binding_before(cx->fn_node, cx->src, nb,
                                             (int)strlen(nb), scr);
        if (!bn || (bn->kind != NODE_BIND_STMT && bn->kind != NODE_MUT_BIND_STMT)
            || bn->child_count != 2 || !bn->children[1])
            return NULL;
        return std_i64_ok_payload(cx, bn->children[1], depth + 1);
    }
    if (scr->kind != NODE_CALL_EXPR || scr->child_count < 1) return NULL;
    const Node *callee = scr->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1]) return NULL;
    char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    char pbuf[256];
    if (alias_shadowed(cx, callee->children[0])) return NULL;
    if (!import_module_path(cx, ab, pbuf, sizeof pbuf)) return NULL;
    Decl *d = tc_lookup(cx->env->names->module_scope, ab, (int)strlen(ab));
    if (d && d->kind != DECL_IMPORT_ALIAS) return NULL;
    const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
    if (!f || f->abi_ret) return NULL;
    const char *ok = NULL; size_t okl = 0;
    if (f->okret && f->okret[0]) { ok = f->okret; okl = strlen(ok); }
    else if (f->ret) {
        const char *bang = strchr(f->ret, '!');
        if (bang && bang != f->ret) { ok = f->ret; okl = (size_t)(bang - f->ret); }
    }
    if (!ok || okl != 3 || memcmp(ok, "i64", 3) != 0) return NULL;
    return mk_type(cx->env->arena, TY_I64);
}

/*
 * 127.484 -- the payload type of the variant an arm names, when the
 * scrutinee is a value of a declared SUM type (`scr`, the scrutinee's
 * inferred type), or NULL.  `t=$shape{$circle:f64;..}; mt s {$circle:r r*r}`
 * bound `r` as unknown: nothing about it was checked, and codegen, asking
 * the checker for the arm's type, predicted an i64 product.  The variant's
 * declared payload is the binding's type, as the lowering binds it.  A
 * record (E4080's case), an unknown or unresolved payload, and a label that
 * is not one of the sum's variants are not answered.
 */
static int reraise_err_shape(Ctx *cx, const char *nm);
static Type *sum_variant_payload_type(Ctx *cx, const Type *scr, const Node *arm) {
    if (!scr || scr->kind != TY_STRUCT || !scr->name || !scr->field_names
        || !scr->field_types || !arm || arm->child_count < 1 || !arm->children[0]
        || arm->children[0]->kind != NODE_TYPE_IDENT) return NULL;
    const char *nm = scr->name[0] == '$' ? scr->name + 1 : scr->name;
    if (reraise_err_shape(cx, nm) != 2) return NULL;
    char tag[128]; TOKSTR(tag, cx->src, arm->children[0]);
    for (int i = 0; i < scr->field_count; i++) {
        if (!scr->field_names[i] || strcmp(scr->field_names[i], tag)) continue;
        Type *ft = scr->field_types[i];
        return (ft && ft->kind != TY_UNKNOWN) ? ft : NULL;
    }
    return NULL;
}

static Type *cov_err_sum(Ctx *cx, const Node *scr, int depth);   /* 127.585 */
/* 127.702: the error type of a fallible scrutinee when it is a record, a str
 * or a scalar -- cov_err_sum's counterpart, which answers a sum.  Untyped,
 * the `$err:e` binding passed every check: `$err:e e` beside an i64 arm of a
 * let-bound, nested or differently-typed match gave the caller the error's
 * address as an ok value.  NULL when the scrutinee's error type is not known
 * here.  127.725: `$none`, and a map lookup's miss, are `$none`: untyped,
 * `let q=mt m.get(k){$ok:v v;$err:e e}` gave ok 0 on a miss. */
static Type *err_type_by_name(Ctx *cx, const char *nm) {
    if (!nm || !cx->env->names) return NULL;
    if (nm == MAP_LOOKUP_ERR) nm = "none";       /* 127.725: a miss has no payload */
    if (nm[0] == '$') nm++;
    if (!*nm) return NULL;
    if (!strcmp(nm, "none")) {
        Type *n = mk_type(cx->env->arena, TY_STRUCT);
        if (n) { n->name = ty_intern(cx->env->arena, "none"); n->field_count = NOMINAL_NO_LAYOUT; }
        return n;
    }
    Type *t = tki_scalar_type(cx->env->arena, nm);
    if (t) return t->kind == TY_VOID || t->kind == TY_UNKNOWN ? NULL : t;
    if (reraise_err_shape(cx, nm) != 1) return NULL;
    const Decl *d = type_decl_named(cx, nm);
    if (d && d->def_node->child_count > 0) return resolve_type(cx, d->def_node->children[0]);
    t = imported_struct_from(cx, interface_type_lookup(cx->env->names, nm), 0);
    return t && t->field_count > 0 ? t : NULL;
}
static Type *map_get_union(Ctx *cx, Type *v);
static const Node *held_binder(Ctx *cx, const Node *id);
/* 127.725: the union a call, a lookup or a name yields where it stands, or
 * NULL.  infer() stores a slot union's VALUE type as the node's rtype. */
static const Type *union_of_node(Ctx *cx, const Node *n) {
    if (!n) return NULL;
    if (n->rtype && n->rtype->kind == TY_ERROR_TYPE) return n->rtype;
    if (n->kind == NODE_CALL_EXPR) {
        const Type *u = std_slot_union(cx, n);
        return u ? u : declared_union(cx, n);
    }
    if (n->kind != NODE_INDEX_EXPR && n->kind != NODE_IDENT) return NULL;
    if (n->kind == NODE_INDEX_EXPR && n->rtype && n->child_count > 0 && n->children[0]) {
        /* answered from the base's type where it is known: inferring the whole
         * lookup again at every enclosing `if` is exponential in the nesting */
        const Type *bt = n->children[0]->rtype;
        if (bt && bt->kind == TY_ARRAY) return NULL;
        if (bt && bt->kind == TY_MAP && bt->field_count > 0 && bt->field_types)
            return map_get_union(cx, bt->field_types[0]);
    }
    if (n->kind == NODE_IDENT) {                     /* an arm's binding is a value */
        const Node *b = held_binder(cx, n);
        if (!b || b->kind == NODE_MATCH_ARM) return NULL;
    }
    if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
    cx->bind_infer_depth++;
    const Type *t = infer(cx, n);
    cx->bind_infer_depth--;
    return t && t->kind == TY_ERROR_TYPE ? t : NULL;
}
/* The first branch of `n` -- `n` itself, or through `if` and `mt` -- that
 * yields a union with a named error, or NULL. */
static const Node *union_leaf(Ctx *cx, const Node *n, int depth) {
    if (!n || depth > 8) return NULL;
    if (n->kind == NODE_IF_STMT) {
        for (int i = 1; i < n->child_count && i < 3; i++) {
            const Node *b = n->children[i];
            const Node *l = union_leaf(cx, b && b->kind == NODE_IF_STMT ? b : if_branch_tail_expr(b),
                                       depth + 1);
            if (l) return l;
        }
        return NULL;
    }
    if (n->kind == NODE_MATCH_STMT) {
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            const Node *l = a && a->kind == NODE_MATCH_ARM && a->child_count > 2
                          ? union_leaf(cx, a->children[2], depth + 1) : NULL;
            if (l) return l;
        }
        return NULL;
    }
    const Type *u = union_of_node(cx, n);
    return u && u->name ? n : NULL;
}
/*
 * held_union (127.725, review) -- the union `n` may hold where it stands, or
 * NULL: union_of_node, through `if` and `mt`, and through a name to what the
 * binding holds.  A `mut` begun with a plain value (`let r=mut.0;r=bad(n)`) has
 * no type of its own to infer(), so its union was nobody's: `<r` and `r!$e`
 * into another error type were not judged and lost the payload.  It holds the
 * union of its first assignment that can reach the use; NODE_ASSIGN_STMT
 * refuses a later one with another error type.
 */
typedef enum { HELD_REACHING, HELD_ABOVE, HELD_HERE } HeldWhen;
typedef struct { const Node *b[32]; int n; HeldWhen when; } HeldSeen;
static const Type *held_union_rec(Ctx *cx, const Node *n, HeldSeen *seen);
/* One function's names and assignments, looked up once: a function of some
 * hundred `r=mt f(){$ok:v v;$err:e r}` asks about r at each of them. */
typedef struct {
    const Node *a, *b;  /* the assignment and its `mut` */
    int lo, hi;         /* its span */
    int plo, phi;       /* the span of the block it is a statement of; plo<0: of none */
    int rlo, rhi;       /* of the innermost block around it that always returns; rlo<0 */
    int bi;             /* b's place in HeldCache.ints */
} HeldAsg;
/* holds_integers, for one binding: yes; still taken for one while deciding. */
typedef struct { const Node *b; int yes, may; } HeldInt;
struct HeldCache {
    const Node *root;
    HeldAsg *asg; int n, cap;
    HeldInt *ints; int nints, deciding, decided;
    const Node **key, **val; int nk, kcap;                 /* name -> binder, open hash */
};
static void node_span(const Node *n, int *lo, int *hi) {
    if (!n) return;
    if (n->start < *lo) *lo = n->start;
    if (n->start > *hi) *hi = n->start;
    for (int i = 0; i < n->child_count; i++) node_span(n->children[i], lo, hi);
}
static int held_slot(const struct HeldCache *h, const Node *k) {
    size_t i = ((size_t)k >> 4) * 2654435761u % (size_t)h->kcap;
    while (h->key[i] && h->key[i] != k) i = (i + 1) % (size_t)h->kcap;
    return (int)i;
}
/* fnval_binding, remembered. */
static const Node *held_binder(Ctx *cx, const Node *id) {
    struct HeldCache *h = cx->held;
    if (!h || in_tree_use(cx, id) != id) return fnval_binding(cx, id);
    if (h->nk * 2 >= h->kcap) {
        struct HeldCache g = *h;
        g.kcap = h->kcap ? h->kcap * 2 : 64;
        size_t sz = (size_t)g.kcap * sizeof *g.key;
        g.key = (const Node **)arena_alloc(cx->env->arena, (int)sz);
        g.val = (const Node **)arena_alloc(cx->env->arena, (int)sz);
        if (!g.key || !g.val) return fnval_binding(cx, id);
        memset(g.key, 0, sz);
        for (int i = 0; i < h->kcap; i++)
            if (h->key[i]) { int j = held_slot(&g, h->key[i]); g.key[j] = h->key[i]; g.val[j] = h->val[i]; }
        *h = g;
    }
    int i = held_slot(h, id);
    if (!h->key[i]) { h->key[i] = id; h->val[i] = fnval_binding(cx, id); h->nk++; }
    return h->val[i];
}
static int may_yield_union(const Node *v) {
    return v->kind == NODE_CALL_EXPR || v->kind == NODE_INDEX_EXPR || v->kind == NODE_IDENT
        || v->kind == NODE_IF_STMT || v->kind == NODE_MATCH_STMT;
}
static int has_break(const Node *n) {
    if (!n) return 0;
    if (n->kind == NODE_BREAK_STMT) return 1;
    for (int i = 0; i < n->child_count; i++) if (has_break(n->children[i])) return 1;
    return 0;
}
/* Does running `n` always end in a `<`? */
static int always_returns(const Node *n) {
    if (!n) return 0;
    if (n->kind == NODE_RETURN_STMT) return 1;
    if (n->kind == NODE_EXPR_STMT) return n->child_count > 0 && always_returns(n->children[0]);
    if (n->kind == NODE_STMT_LIST) {
        for (int i = 0; i < n->child_count; i++) if (always_returns(n->children[i])) return 1;
        return 0;
    }
    if (n->kind == NODE_IF_STMT)
        return n->child_count > 2 && always_returns(n->children[1]) && always_returns(n->children[2]);
    if (n->kind == NODE_MATCH_STMT) {
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            if (!a || a->child_count < 3 || !always_returns(a->children[2])) return 0;
        }
        return n->child_count > 1;
    }
    return 0;
}
/* A `br` that leaves the loop whose body `n` is part of. */
static int breaks_out(const Node *n) {
    if (!n || n->kind == NODE_LOOP_STMT || n->kind == NODE_CLOSURE) return 0;
    if (n->kind == NODE_BREAK_STMT) return 1;
    for (int i = 0; i < n->child_count; i++) if (breaks_out(n->children[i])) return 1;
    return 0;
}
/* `true`, or a literal equal to itself (`1==1`): the ways a loop without an end
 * is written. */
static int holds_always(Ctx *cx, const Node *c) {
    char a[32], b[32];
    if (c->kind == NODE_BOOL_LIT) { TOKSTR(a, cx->src, c); return strcmp(a, "true") == 0; }
    if (c->kind != NODE_BINARY_EXPR || c->op != TK_EQ || c->child_count != 2) return 0;
    const Node *l = c->children[0], *r = c->children[1];
    if (!l || !r || l->kind != NODE_INT_LIT || r->kind != NODE_INT_LIT
        || l->tok_len > 30 || r->tok_len > 30) return 0;
    TOKSTR(a, cx->src, l); TOKSTR(b, cx->src, r);
    return strcmp(a, b) == 0;
}
/* 127.762: can control pass the end of `n`?  always_returns, plus the other
 * ways not to get there: a loop on `true` that nothing leaves, and a call of
 * os.exit or process.exit. */
static int falls_through(Ctx *cx, const Node *n) {
    if (!n) return 1;
    char b[128], path[128];
    switch (n->kind) {
    case NODE_RETURN_STMT: case NODE_BREAK_STMT:
        return 0;
    case NODE_EXPR_STMT:
        return n->child_count < 1 || falls_through(cx, n->children[0]);
    case NODE_STMT_LIST: case NODE_ARENA_STMT: case NODE_SCOPE_STMT:
        for (int i = 0; i < n->child_count; i++) if (!falls_through(cx, n->children[i])) return 0;
        return 1;
    case NODE_IF_STMT:
        if (n->child_count > 1 && n->children[0] && holds_always(cx, n->children[0]))
            return falls_through(cx, n->children[1]);
        return n->child_count < 3 || falls_through(cx, n->children[1]) || falls_through(cx, n->children[2]);
    case NODE_MATCH_STMT:
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            if (!a || a->child_count < 3 || falls_through(cx, a->children[2])) return 1;
        }
        return n->child_count < 2;
    case NODE_LOOP_STMT: {
        if (n->child_count < 2) return 1;
        const Node *c = n->children[n->child_count >= 4 ? 1 : 0];
        if (!c || !holds_always(cx, c)) return 1;
        return breaks_out(n->children[n->child_count - 1]);
    }
    case NODE_CALL_EXPR: {
        const Node *f = n->child_count > 0 ? n->children[0] : NULL;
        if (!f || f->kind != NODE_FIELD_EXPR || f->child_count < 2 || !f->children[0] || !f->children[1]
            || f->children[0]->kind != NODE_IDENT) return 1;
        TOKSTR(b, cx->src, f->children[1]);
        if (strcmp(b, "exit") != 0) return 1;
        TOKSTR(b, cx->src, f->children[0]);
        const char *mod = import_module_path(cx, b, path, sizeof path);
        return !mod || (strcmp(mod, "std.os") != 0 && strcmp(mod, "std.process") != 0);
    }
    default:
        return 1;
    }
}
/* `in` is the block `n` is a statement of, `ret` the innermost block around it
 * that always returns (no `br` in it, which could leave it another way). */
static void held_collect(Ctx *cx, struct HeldCache *h, const Node *n,
                         const Node *in, const Node *ret) {
    if (!n) return;
    if (n->kind == NODE_STMT_LIST && always_returns(n) && !has_break(n)) ret = n;
    if (node_assigns(n) && n->child_count > 1 && n->children[0] && n->children[1]
        && n->children[0]->kind == NODE_IDENT) {
        if (h->n == h->cap) {
            int cap = h->cap ? h->cap * 2 : 16;
            HeldAsg *g = (HeldAsg *)arena_alloc(cx->env->arena, cap * (int)sizeof *g);
            if (!g) return;
            if (h->n) memcpy(g, h->asg, (size_t)h->n * sizeof *g);
            h->asg = g; h->cap = cap;
        }
        HeldAsg *x = &h->asg[h->n++];
        x->a = n; x->b = held_binder(cx, n->children[0]);
        x->lo = x->hi = n->start;
        node_span(n, &x->lo, &x->hi);
        x->plo = x->phi = x->rlo = x->rhi = -1;
        x->bi = 0;
        if (in) { x->plo = x->phi = in->start; node_span(in, &x->plo, &x->phi); }
        if (ret) { x->rlo = x->rhi = ret->start; node_span(ret, &x->rlo, &x->rhi); }
    }
    for (int i = 0; i < n->child_count; i++)
        held_collect(cx, h, n->children[i], n->kind == NODE_STMT_LIST ? n : NULL, ret);
}
static struct HeldCache *held_cache(Ctx *cx) {
    const Node *root = cx->fn_node ? cx->fn_node : cx->root;
    if (!cx->held) {
        cx->held = (struct HeldCache *)arena_alloc(cx->env->arena, (int)sizeof *cx->held);
        if (!cx->held) return NULL;
        memset(cx->held, 0, sizeof *cx->held);
    }
    if (cx->held->root != root) {
        memset(cx->held, 0, sizeof *cx->held);
        cx->held->root = root;
        held_collect(cx, cx->held, root, NULL, NULL);
    }
    return cx->held;
}
/* The span of the outermost loop that holds `use` but not `b`, or 0. */
static int loop_around(const Node *n, const Node *use, const Node *b, int *lo, int *hi) {
    while (n && n != use) {
        const Node *in = NULL;
        for (int i = 0; i < n->child_count && !in; i++)
            if (n->children[i] && node_contains(n->children[i], use)) in = n->children[i];
        if (in && in->kind == NODE_LOOP_STMT && !node_contains(in, b)) {
            *lo = *hi = in->start;
            node_span(in, lo, hi);
            return 1;
        }
        n = in;
    }
    return 0;
}
/* Does running `n` to its end always assign `b`?  A `<` ends no path here. */
static int always_stores(Ctx *cx, const Node *n, const Node *b) {
    if (!n) return 0;
    if (node_assigns(n))
        return n->child_count > 1 && n->children[0] && n->children[0]->kind == NODE_IDENT
            && held_binder(cx, n->children[0]) == b;
    switch (n->kind) {
    case NODE_RETURN_STMT: return 1;
    case NODE_EXPR_STMT: return n->child_count > 0 && always_stores(cx, n->children[0], b);
    case NODE_STMT_LIST: case NODE_ARENA_STMT:
        for (int i = 0; i < n->child_count; i++) if (always_stores(cx, n->children[i], b)) return 1;
        return 0;
    case NODE_IF_STMT:
        return n->child_count > 2 && always_stores(cx, n->children[1], b)
            && always_stores(cx, n->children[2], b);
    case NODE_MATCH_STMT:
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            if (!a || a->child_count < 3 || !always_stores(cx, a->children[2], b)) return 0;
        }
        return n->child_count > 1;
    default: return 0;
    }
}
static int child_with(const Node *n, const Node *in) {
    for (int i = 0; i < n->child_count; i++)
        if (n->children[i] && node_contains(n->children[i], in)) return i;
    return -1;
}
/* Is what the assignment `x` gave `b` replaced on every path from it to `use`,
 * by an `if` whose branches both assign, say, or by the end of a loop's body?
 * With a `br` about, the paths are not worked out: no. */
static int overwritten(Ctx *cx, const Node *b, const Node *x, const Node *use) {
    const Node *n = cx->held->root;
    int ix, iu;
    for (;;) {
        ix = child_with(n, x); iu = child_with(n, use);
        if (ix < 0 || iu < 0) return 0;
        if (ix != iu) break;
        n = n->children[ix];
    }
    if (has_break(n->children[ix])) return 0;
    if (n->kind == NODE_STMT_LIST)
        for (int i = ix + 1; i < (ix < iu ? iu : n->child_count); i++) {
            if (has_break(n->children[i])) return 0;
            if (always_stores(cx, n->children[i], b)) return 1;
        }
    for (const Node *m = n->children[ix]; m != x; ) {
        int k = child_with(m, x);
        if (k < 0) return 0;
        if (m->kind == NODE_STMT_LIST)
            for (int i = k + 1; i < m->child_count; i++)
                if (always_stores(cx, m->children[i], b)) return 1;
        m = m->children[k];
    }
    return 0;
}
/* The union of the first assignment to the binding `b` that yields one and
 * counts at `use`: one that can run before it (one below it can, in a loop),
 * or one written above it (HeldWhen). */
static const Type *assigned_union(Ctx *cx, const Node *b, const Node *use, HeldSeen *seen) {
    if (seen->when == HELD_HERE) return NULL;    /* its own assignments answer */
    struct HeldCache *h = held_cache(cx);
    int looked = 0, looped = 0, lo = 0, hi = 0;
    /* 127.756: the last assignment that every path to the use runs, being an
     * earlier statement of a block around it.  What was assigned before that
     * does not reach the use. */
    const HeldAsg *last = NULL;
    for (int i = 0; h && i < h->n; i++) {
        const HeldAsg *y = &h->asg[i];
        if (y->b == b && y->plo >= 0 && y->plo <= use->start && use->start <= y->phi
            && y->hi < use->start && (!last || y->lo > last->lo)) last = y;
    }
    for (int i = 0; h && i < h->n; i++) {
        const HeldAsg *x = &h->asg[i];
        if (x->b != b || !may_yield_union(x->a->children[1])) continue;
        if (last && x->lo < last->lo) continue;
        if (x->rlo >= 0 && !(x->rlo <= use->start && use->start <= x->rhi)) continue;
        int inside = x->lo <= use->start && use->start <= x->hi;
        int counts = x->lo < use->start && !inside;
        if (!counts && seen->when == HELD_REACHING) {
            if (!looked) { looked = 1; looped = loop_around(h->root, use, b, &lo, &hi); }
            counts = looped && lo <= x->lo && x->lo <= hi && !(last && last->lo >= lo);
        }
        const Type *u = counts ? held_union_rec(cx, x->a->children[1], seen) : NULL;
        if (u && !overwritten(cx, b, x->a, use)) return u;
    }
    return NULL;
}
static const Type *held_union_rec(Ctx *cx, const Node *n, HeldSeen *seen) {
    if (!n) return NULL;
    if (n->kind == NODE_IF_STMT) {
        for (int i = 1; i < n->child_count && i < 3; i++) {
            const Node *b = n->children[i];
            const Type *u = held_union_rec(cx, b && b->kind == NODE_IF_STMT ? b
                                               : if_branch_tail_expr(b), seen);
            if (u) return u;
        }
        return NULL;
    }
    if (n->kind == NODE_MATCH_STMT) {
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            const Type *u = a && a->kind == NODE_MATCH_ARM && a->child_count > 2
                          ? held_union_rec(cx, a->children[2], seen) : NULL;
            if (u) return u;
        }
        return NULL;
    }
    const Type *u = NULL;
    if (n->kind == NODE_CALL_EXPR && !n->rtype && n->child_count > 0 && n->children[0]
        && n->children[0]->kind == NODE_IDENT) {       /* below the use: not inferred yet */
        u = call_decl_ret_type(cx, n);
        if (!u) {
            const Type *sg = fnval_bind_sig(cx, fnval_binding(cx, n->children[0]), 0);
            u = sg ? sg->elem : NULL;
        }
        return u && u->kind == TY_ERROR_TYPE && u->name ? u : NULL;
    }
    const Node *b = n->kind == NODE_IDENT && held_cache(cx) ? held_binder(cx, n) : NULL;
    for (int i = 0; b && i < seen->n; i++) if (seen->b[i] == b) return NULL;
    u = union_of_node(cx, n);
    if (u && u->name) return u;
    if (!b || (b->kind != NODE_BIND_STMT && b->kind != NODE_MUT_BIND_STMT
               && b->kind != NODE_LOOP_INIT) || b->child_count != 2) return NULL;
    if (seen->n == (int)(sizeof seen->b / sizeof seen->b[0])) return NULL;
    seen->b[seen->n++] = b;
    u = held_union_rec(cx, b->children[1], seen);
    if (u || b->kind == NODE_BIND_STMT) return u;
    return assigned_union(cx, b, in_tree_use(cx, n), seen);
}
static const Type *held_union(Ctx *cx, const Node *n) {
    HeldSeen seen; seen.n = 0; seen.when = HELD_REACHING;
    return held_union_rec(cx, n, &seen);
}
/* The first union a branch of `n` (or `n` itself) yields whose error type is
 * known and is not `want`'s, or NULL. */
static const Type *union_other_than(Ctx *cx, const Node *n, const Type *want) {
    if (!n) return NULL;
    if (n->kind == NODE_IF_STMT) {
        for (int i = 1; i < n->child_count && i < 3; i++) {
            const Node *b = n->children[i];
            const Type *u = union_other_than(cx, b && b->kind == NODE_IF_STMT ? b
                                                 : if_branch_tail_expr(b), want);
            if (u) return u;
        }
        return NULL;
    }
    if (n->kind == NODE_MATCH_STMT) {
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            const Type *u = a && a->kind == NODE_MATCH_ARM && a->child_count > 2
                          ? union_other_than(cx, a->children[2], want) : NULL;
            if (u) return u;
        }
        return NULL;
    }
    const Type *u = held_union(cx, n);
    return u && err_names_differ(u, want) ? u : NULL;
}
/* Is `b` a module-level `let`? */
static int is_module_binding(const Ctx *cx, const Node *b) {
    for (int i = 0; b && cx->root && i < cx->root->child_count; i++) {
        const Node *d = cx->root->children[i];
        if (d == b) return 1;
        for (int j = 0; d && d->kind == NODE_MODULE && j < d->child_count; j++)
            if (d->children[j] == b) return 1;
    }
    return 0;
}
/* A module-level binding is one global word: it keeps `v`'s value and no error,
 * so `let g=mut.0;.. g=bad(n);<mt g{..}` took the $ok arm on a failure. */
static void module_union_store(Ctx *cx, const Node *b, const Node *v, const Type *t) {
    const Type *u = t && t->kind == TY_ERROR_TYPE ? t : held_union(cx, v);
    if (u && b->kind == NODE_IDENT) b = fnval_binding(cx, b);
    if (u && is_module_binding(cx, b)) union_value_use(cx, v, u, NULL, "a module-level binding");
}
/* An `if` or `mt` is one value, so the unions its branches yield have one error
 * type: whoever reads the error cannot tell which branch it came from. */
static void branches_one_error(Ctx *cx, const Node *n, const char *what) {
    const Type *a = held_union(cx, n);
    const Type *b = a ? union_other_than(cx, n, a) : NULL;
    if (!b || !tc_first_report(cx, n) || !tc_can_emit(cx)) return;
    char msg[400], as[160], bs[160];
    snprintf(as, sizeof as, "%s", type_name(a));
    snprintf(bs, sizeof bs, "%s", type_name(b));
    snprintf(msg, sizeof msg, "%s have inconsistent types: '%s' vs '%s' -- a "
             "fallible value has one error type", what, as, bs);
    diag_emit(DIAG_ERROR, E4011, n->start, n->line, n->col, msg,
              "expected", as, "got", bs, (const char *)NULL);
}
static Type *err_value_type(Ctx *cx, const Node *scr, int depth) {
    if (!scr || depth > 4) return NULL;
    if (scr->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, scr);
        /* a `mut` binding too: assigning it a union of another error type is
         * E4031, so its initialiser says what it holds */
        if (b && (b->kind == NODE_BIND_STMT || b->kind == NODE_MUT_BIND_STMT)
            && b->child_count == 2) {
            Type *it = err_value_type(cx, b->children[1], depth + 1);
            const Type *hu = it || depth ? NULL : held_union(cx, scr);   /* a plain `mut` */
            return hu ? err_type_by_name(cx, hu->name) : it;
        }
    }
    const Type *rt = scr->rtype;
    if (scr->kind == NODE_INDEX_EXPR || scr->kind == NODE_IF_STMT || scr->kind == NODE_MATCH_STMT) {
        const Node *l = union_leaf(cx, scr, 0);           /* its rtype is the value's */
        if (l) return err_type_by_name(cx, union_of_node(cx, l)->name);
    }
    if (rt && rt->kind == TY_ERROR_TYPE && rt->name) return err_type_by_name(cx, rt->name);
    if (scr->kind != NODE_CALL_EXPR || scr->child_count < 1 || !scr->children[0])
        return NULL;
    const Node *callee = scr->children[0];
    if (callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1] || alias_shadowed(cx, callee->children[0]))
        return NULL;
    char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    char pb[256];
    if (!import_module_path(cx, ab, pb, sizeof pb)) return NULL;
    const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
    if (!f) return NULL;
    if (f->errty) return err_type_by_name(cx, f->errty);
    const char *bang = (f->ret && !f->abi_ret) ? strchr(f->ret, '!') : NULL;
    return bang ? err_type_by_name(cx, bang + 1) : NULL;
}
/* 127.702: does `n` name the `$err` binding of an `mt` arm in force there?
 * `$err:e e` and `$err:e <e` raise that value when its type is the enclosing
 * function's error type; a value of a str or scalar type written any other
 * way is an ok value, or a mismatch (`<$err(..)` raises it). */
static int names_err_binding(Ctx *cx, const Node *n) {
    if (!n || n->kind != NODE_IDENT) return 0;
    const Node *b = fnval_binding(cx, n);
    if (!b || b->kind != NODE_MATCH_ARM || b->child_count < 1 || !b->children[0]) return 0;
    char tag[16]; TOKSTR(tag, cx->src, b->children[0]);
    return !strcmp(tag, "err") || !strcmp(tag, "Err");
}
static int raises_err_binding(Ctx *cx, const Node *n, const Type *t) {
    const Type *r = cx->fn_ret;
    return r && r->kind == TY_ERROR_TYPE && r->name && t && !t->name
        && t->kind != TY_UNKNOWN && !strcmp(r->name, type_name(t))
        && names_err_binding(cx, n);
}
/* Does the arm body `body`, of type `at`, leave the RETURNED match `m` as the
 * enclosing function's error?  127.340: a value of its error type does;
 * 127.702: so does the bound error itself when that type is a str or a scalar
 * (`i64!$str`, `$err:e e`; 127.700). */
static int arm_raises(Ctx *cx, const Node *m, const Node *body, const Type *at) {
    const Type *r = cx->fn_ret;
    if (!r || !cx->fn_node) return 0;
    int is_err = at->kind == TY_STRUCT && at->name && r->kind == TY_ERROR_TYPE
              && r->name && !strcmp(r->name, at->name);
    if (!is_err && !(raises_err_binding(cx, body, at) && !types_equal(at, r->elem))) return 0;
    const Node *par = parent_of(cx->fn_node, m);
    return par && par->kind == NODE_RETURN_STMT;
}
/* 127.714: E4011 for arms whose types infer() left unknown but judged()
 * knows.  Fillers and raising arms are excepted as in the walk itself. */
static void arms_agree_nominal(Ctx *cx, const Node *m) {
    const Type *first = NULL; int first_known = 0;
    for (int i = 1; i < m->child_count; i++) {
        const Node *arm = m->children[i];
        if (!arm || arm->kind != NODE_MATCH_ARM || arm->child_count < 3 || !arm->children[2])
            continue;
        const Node *body = arm->children[2];
        if (body->kind == NODE_RETURN_STMT || !body->rtype) continue;
        const Type *t = judged(cx, body, body->rtype);
        if (!t || t->kind == TY_UNKNOWN || t->kind == TY_VOID || null_filler(cx, body)
            || arm_raises(cx, m, body, t))
            continue;
        int known = t == body->rtype;
        if (!first) { first = t; first_known = known; continue; }
        if ((first_known && known) || types_equal(first, t)) continue;
        if (!names_a_type(first, 0) && !names_a_type(t, 0)) continue;
        if (!tc_first_report(cx, arm) || !tc_can_emit(cx)) return;
        char msg[320];
        snprintf(msg, sizeof msg, "match arms have inconsistent types: '%s' vs '%s'",
                 type_name(first), type_name(t));
        diag_emit(DIAG_ERROR, E4011, body->start, body->line, body->col, msg,
                  "expected", type_name(first), "got", type_name(t), (const char *)NULL);
        return;
    }
}
static Type *arm_bind_type(Ctx *cx, const Node *m, const Node *arm) {
    Type *u = mk_type(cx->env->arena, TY_UNKNOWN);
    if (!arm->children[0] || m->child_count < 1) return u;
    char tag[16]; TOKSTR(tag, cx->src, arm->children[0]);
    /* 127.585: the `$err:e` binding of a call whose error type is a SUM
     * (std, user-module or local) is that sum, so a value of it is judged
     * wherever it flows -- a `mut.` copy, an argument, a return -- not only
     * where cov_scr_sum follows it.  127.702: and of a record, a str or a
     * scalar error type, that type.  An error type not known here stays
     * unknown. */
    if (!strcmp(tag, "err") || !strcmp(tag, "Err")) {
        Type *es = cov_err_sum(cx, m->children[0], 0);
        if (es && es->field_count > 0 && es->field_names) return es;
        es = err_value_type(cx, m->children[0], 0);           /* 127.702 */
        return es ? es : u;
    }
    if (strcmp(tag, "ok") != 0 && strcmp(tag, "Ok") != 0) {
        /* 127.721: a flat match's variant arm, `mt f(){$ok:v ..;$p:b ..}` */
        Type *vt = sum_variant_payload_type(cx, cov_err_sum(cx, m->children[0], 0), arm);
        return vt ? vt : u;
    }
    Type *t = mt_ok_payload_type(cx, m->children[0], 0);
    if (!t) t = std_i64_ok_payload(cx, m->children[0], 0);   /* 127.337 */
    /* 127.702: any other expression infer() typed `T!E` -- a call through a
     * function value, an `if` of fallible calls, a `mut` binding.  Unknown,
     * the arm was skipped, the match took its type from the `$err` arm, and
     * E4011 never saw `$ok:v v;$err:e e`. */
    if (!t && m->children[0]) {
        Type *rt = m->children[0]->rtype;
        if (rt && rt->kind == TY_ERROR_TYPE && rt->elem && rt->elem->kind != TY_VOID)
            t = rt->elem;
    }
    return t ? t : u;
}

/*
 * 127.195 — resolve `use` to an `mt` arm binding in force, innermost first.
 * Returns the binding's type, or NULL when the name is not an arm binding
 * here: a `let` of the same name inside the arm body, before the use, is the
 * one in force.  A use inside a closure in the arm body is answered
 * TY_UNKNOWN — a closure parameter of the same name would shadow the
 * binding, and the checker does not track closure parameters.
 */
static Type *arm_bind_lookup(Ctx *cx, const char *nb, int nlen, const Node *use) {
    for (int k = cx->armb_count - 1; k >= 0; k--) {
        if (cx->armb[k].len != nlen || memcmp(cx->armb[k].name, nb, (size_t)nlen) != 0)
            continue;
        const Node *body = cx->armb[k].body;
        /* A re-entered initialiser outside the arm is not in its scope.
         * 127.221: a use in an interpolation sub-parse is in the arm when
         * the literal holding it is — unless the `mt` is itself inside the
         * interpolation, and then the use is in its (sub-parse) body. */
        if (!node_contains(body, use)) {
            const Node *host = in_tree_use(cx, use);
            if (host == use || !node_contains(body, host)) continue;
            use = host;
        }
        if (cx->fn_node) {
            const Node *bn = find_binding_before(cx->fn_node, cx->src, nb, nlen, use);
            if (bn && node_contains(body, bn) && bn->start < use->start) return NULL;
        }
        if (closure_between(body, use)) return mk_type(cx->env->arena, TY_UNKNOWN);
        return cx->armb[k].ty;
    }
    return NULL;
}

/*
 * 127.581 -- the SUM a match scrutinee is known to hold, for the E4010
 * variant-coverage judgement only, when its inferred type does not already
 * name one.  A user `t=` sum reached the coverage check as a TY_STRUCT whose
 * fields are its variants; the error sum of a fallible call never did: the
 * `$err:e` binding is untyped (arm_bind_type answers only `$ok`), and a std
 * sum named as a parameter type stays unknown (resolve_type, 127.385).  So
 * `mt file.read(p){$ok:v v;$err:e mt e {$notfound:m m}}` passed --check,
 * and at run time an unlisted variant took the last arm (llvm.c's tag chain
 * made it the default) -- adding a variant to a std error sum silently
 * misrouted every old match.  design.md: `mt` is exhaustive pattern
 * matching on sum types AND error results.
 *
 * Answered, as the sum's TY_STRUCT (name + variant list), for an identifier
 * that is
 *   - the `$err`/`Err` binding of an enclosing match whose scrutinee is a
 *     fallible call (or an immutable `let` of one) whose error type is a sum:
 *     a std or user-module `alias.f(..)` (the .tki's "error" key, or the
 *     spelling after '!' of a hand-written record), or any expression the
 *     checker typed `T!$e` with `$e` a sum (a local function);
 *   - a parameter, or an immutable `let`, annotated with an imported sum;
 *   - an immutable `let` initialised from one of the above.
 * NULL for anything else, which is left as before.  The binding's own type
 * is not changed here -- only which variants its match must cover.
 *
 * 127.585: the value itself is now typed -- resolve_type gives a std sum
 * name its TY_STRUCT, and arm_bind_type gives the `$err` binding
 * cov_err_sum's answer -- so a scrutinee this lookup does not follow (a
 * `mut.` copy, a record field, a user function's std-sum result) is judged
 * by its inferred type.  This lookup stays as the fallback for an identifier
 * whose inferred type is not a sum.
 */
static const char *import_module_path(Ctx *cx, const char *alias,
                                      char *buf, size_t bufsz);
static int reraise_err_shape(Ctx *cx, const char *nm);
static const Node *fnval_binding(Ctx *cx, const Node *ident);
static Type *cov_sum_by_name(Ctx *cx, const char *nm) {
    if (!nm || !cx->env->names) return NULL;
    if (nm[0] == '$') nm++;
    if (!*nm || reraise_err_shape(cx, nm) != 2) return NULL;
    return imported_sum_param_type(cx, nm);   /* NULL for a local sum */
}
static Type *cov_err_sum(Ctx *cx, const Node *scr, int depth);
static Type *cov_scr_sum(Ctx *cx, const Node *scr, int depth) {
    if (!scr || depth > 4 || scr->kind != NODE_IDENT || !cx->env->names) return NULL;
    const Node *b = fnval_binding(cx, scr);
    if (!b) return NULL;
    if (b->kind == NODE_MATCH_ARM) {
        if (b->child_count < 1 || !b->children[0]) return NULL;
        char tag[16]; TOKSTR(tag, cx->src, b->children[0]);
        if (strcmp(tag, "err") && strcmp(tag, "Err")) return NULL;
        const Node *m = parent_of(cx->fn_node ? cx->fn_node : cx->root, b);
        if (!m || m->kind != NODE_MATCH_STMT || m->child_count < 1) return NULL;
        return cov_err_sum(cx, m->children[0], depth + 1);
    }
    const Node *tn = NULL, *init = NULL;
    if (b->kind == NODE_PARAM) tn = b->child_count > 1 ? b->children[1] : NULL;
    else if (b->kind == NODE_BIND_STMT) {
        if (b->child_count > 2) tn = b->children[1];
        else if (b->child_count == 2) init = b->children[1];
    } else return NULL;
    if (tn) {
        if (tn->kind != NODE_TYPE_IDENT) return NULL;
        char nb[128]; TOKSTR(nb, cx->src, tn);
        return cov_sum_by_name(cx, nb);
    }
    return init ? cov_scr_sum(cx, init, depth + 1) : NULL;
}
/* The sum the union `rt` has for its error type, or NULL. */
static Type *cov_union_sum(Ctx *cx, const Type *rt) {
    const char *nm = rt->name[0] == '$' ? rt->name + 1 : rt->name;
    if (reraise_err_shape(cx, nm) != 2) return NULL;
    Type *it = cov_sum_by_name(cx, nm);
    if (it) return it;
    if (rt->field_count <= 0 || !rt->field_names) return NULL;
    Type *st = mk_type(cx->env->arena, TY_STRUCT);
    if (!st) return NULL;
    st->name = rt->name;
    st->field_count = rt->field_count;
    st->field_names = rt->field_names;
    st->field_types = rt->field_types;
    return st;
}
static Type *cov_err_sum(Ctx *cx, const Node *scr, int depth) {
    if (!scr || depth > 4) return NULL;
    if (scr->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, scr);
        if (!b || (b->kind != NODE_BIND_STMT && b->kind != NODE_MUT_BIND_STMT)
            || b->child_count != 2) return NULL;
        Type *it = cov_err_sum(cx, b->children[1], depth + 1);
        const Type *hu = it || depth ? NULL : held_union(cx, scr);       /* a plain `mut` */
        return hu && hu->name != MAP_LOOKUP_ERR ? cov_union_sum(cx, hu) : it;
    }
    const Type *rt = scr->rtype;
    if (rt && rt->kind == TY_ERROR_TYPE && rt->name) return cov_union_sum(cx, rt);
    if (scr->kind != NODE_CALL_EXPR || scr->child_count < 1 || !scr->children[0])
        return NULL;
    const Node *callee = scr->children[0];
    if (callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1] || alias_shadowed(cx, callee->children[0]))
        return NULL;
    char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    char pb[256];
    if (!import_module_path(cx, ab, pb, sizeof pb)) return NULL;
    const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
    if (!f) return NULL;
    if (f->errty) return cov_sum_by_name(cx, f->errty);
    const char *bang = (f->ret && !f->abi_ret) ? strchr(f->ret, '!') : NULL;
    return bang ? cov_sum_by_name(cx, bang + 1) : NULL;
}

/*
 * tk_name_bound_at (127.214) — 1 when `name`, used at `use`, is there bound
 * LEXICALLY inside `root`: a parameter of the function or of a closure around
 * it, a `let`/`mut` earlier in an enclosing block, the
 * variable of an enclosing `lp`, or the binding of the `mt` arm whose body
 * holds it.  A binding in a block that has already closed does not count, nor
 * does the `let` whose initialiser holds `use`.  `name` is passed apart from
 * `use` because the emitter reads a sub-parsed interpolation's tokens from a
 * different buffer; `anchor` (the string literal) stands in for a `use` that
 * is not in the tree.
 *
 * The walk is tk_binder_at's (lex_binder_rec), which local_in_force uses
 * too since 127.196 made `let` block-scoped.  Exported so llvm.c answers
 * with this same walk.
 */
int tk_name_bound_at(const Node *root, const char *src, const Node *use,
                     const char *name, int nlen, const Node *anchor) {
    return tk_binder_at(root, src, use, name, nlen, anchor) != NULL;
}

/* tk_binder_of (127.725) -- the node that binds it there, or NULL. */
const Node *tk_binder_of(const Node *root, const char *src, const Node *use,
                         const char *name, int nlen, const Node *anchor) {
    return tk_binder_at(root, src, use, name, nlen, anchor);
}

/*
 * alias_shadowed (127.214) — 1 when the identifier `id`, spelled like an `I=`
 * import alias, is at that point a VALUE (tk_name_bound_at).  Then
 * `id.member(...)` is a receiver call on that value, not a call into the
 * module — the 75.1.7 shadowing decision.
 *
 * `i=s:std.str; f=first(s:str):str{<s.slice(0;1)}` was checked as
 * std.str.slice with two arguments: a false E4026.
 */
static int alias_shadowed(Ctx *cx, const Node *id) {
    if (!id || id->kind != NODE_IDENT) return 0;
    return tk_name_bound_at(cx->fn_node ? cx->fn_node : cx->root, cx->src, id,
                            cx->src + id->tok_start, id->tok_len,
                            cx->interp_host);
}

/* 127.384: `call` is `alias.fn(..)` with `alias` an unshadowed import of a
 * USER module (not std.*). */
/*
 * narrow_elem_type (127.632, review) -- the element type of the untyped array
 * `base`, when an interface declares that array and its elements are narrow
 * integers: `str.bytes(s)`, `file.readbytes(p)!$fileerr`, a user module's
 * `@(i16)`, or a `let` or `$ok` binding of one.  NULL otherwise.  The array
 * itself stays untyped, as std_array_ret leaves it; a read of an element has
 * this type, so `b.get(0)+100` wraps as it does on a `@(byte)` parameter.
 * `unwrapped`: a `!` or a match has taken the value out of a `T!E`; without
 * one a fallible call is no array (127.602).
 */
static const char *import_module_path(Ctx *cx, const char *alias,
                                      char *buf, size_t bufsz);
static Type *std_array_ret(Ctx *cx, const Node *n, int depth);
static Type *narrow_elem_type(Ctx *cx, const Node *n, int unwrapped, int depth) {
    if (!n || depth > 4 || !cx->env || !cx->env->names) return NULL;
    if (n->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, n);
        if (!b) return NULL;
        if (b->kind == NODE_BIND_STMT && b->child_count == 2)
            return narrow_elem_type(cx, b->children[1], unwrapped, depth + 1);
        if (b->kind == NODE_MUT_BIND_STMT) {      /* every store agrees: 127.315 */
            Type *t = std_array_ret(cx, n, 0);
            return t && is_narrow_int(t->elem) ? t->elem : NULL;
        }
        if (b->kind != NODE_MATCH_ARM || b->child_count < 1 || !b->children[0]) return NULL;
        char tag[16]; TOKSTR(tag, cx->src, b->children[0]);
        if (strcmp(tag, "ok") && strcmp(tag, "Ok")) return NULL;
        const Node *m = parent_of(cx->fn_node ? cx->fn_node : cx->root, b);
        return m && m->kind == NODE_MATCH_STMT && m->child_count > 0
             ? narrow_elem_type(cx, m->children[0], 1, depth + 1) : NULL;
    }
    if (n->kind == NODE_PROPAGATE_EXPR)
        return n->child_count > 0 ? narrow_elem_type(cx, n->children[0], 1, depth + 1) : NULL;
    if (n->kind == NODE_MATCH_STMT) {             /* `mt f(){$ok:b b;$err:e <..}` */
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            if (!a || a->child_count < 3 || !a->children[0] || !a->children[1]
                || !a->children[2] || a->children[2]->kind != NODE_IDENT) continue;
            char tag[16]; TOKSTR(tag, cx->src, a->children[0]);
            if ((!strcmp(tag, "ok") || !strcmp(tag, "Ok"))
                && a->children[1]->tok_len == a->children[2]->tok_len
                && !memcmp(cx->src + a->children[1]->tok_start,
                           cx->src + a->children[2]->tok_start, (size_t)a->children[1]->tok_len))
                return narrow_elem_type(cx, n->children[0], 1, depth + 1);
        }
        return NULL;
    }
    if (n->kind != NODE_CALL_EXPR || n->child_count < 1) return NULL;
    const Node *cal = n->children[0];
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2 || !cal->children[0]
        || cal->children[0]->kind != NODE_IDENT || !cal->children[1]
        || alias_shadowed(cx, cal->children[0])) return NULL;
    char ab[128]; TOKSTR(ab, cx->src, cal->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, cal->children[1]);
    char pb[256];
    if (!import_module_path(cx, ab, pb, sizeof pb)) return NULL;
    const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
    if (!f || f->abi_ret) return NULL;
    const char *sp = f->okret && f->okret[0] ? f->okret : f->ret;
    if (!sp || (sp != f->ret || strchr(sp, '!') != NULL) != unwrapped) return NULL;
    /* `[byte]`, or file.tki's `@(byte)` */
    size_t len = strcspn(sp, "!");
    if (len < 3 || len > 64) return NULL;
    if (sp[0] == '@' && sp[1] == '(' && sp[len - 1] == ')') { sp += 2; len -= 3; }
    else if (sp[0] == '[' && sp[len - 1] == ']') { sp += 1; len -= 2; }
    else return NULL;
    char eb[64]; memcpy(eb, sp, len); eb[len] = '\0';
    Type *et = tki_scalar_type(cx->env->arena, eb);
    return is_narrow_int(et) ? et : NULL;
}

static int user_module_call(Ctx *cx, const Node *call) {
    const Node *cal = (call && call->child_count > 0) ? call->children[0] : NULL;
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2
        || !cal->children[0] || cal->children[0]->kind != NODE_IDENT
        || alias_shadowed(cx, cal->children[0])) return 0;
    char ab[128]; TOKSTR(ab, cx->src, cal->children[0]);
    char mb[256];
    const char *mp = import_module_path(cx, ab, mb, sizeof mb);
    return mp && strncmp(mp, "std.", 4) != 0;
}

/*
 * 127.202 — a `$ok`/`$err` match over a value that is not an error union.
 *
 * Codegen lowers a result match as `value != 0 ? $ok : $err` (emit_expr,
 * NODE_MATCH_STMT: "non-zero i64 = Ok, zero i64 = Err").  Over a real
 * error union that is the fallible-call convention.  Over a plain scalar it
 * is a test against zero: `mt process.wait(h) {$ok:v v;$err:e 1}` —
 * process.wait returned an i32 exit status until 127.596 made it
 * i32!$waiterr — takes `$err` exactly when the
 * child SUCCEEDED, and printed 1 for an exit of 0.  That silently broke
 * `ooke compile`.
 *
 * mt_nonunion_scalar answers the scalar type spelling when the scrutinee is
 * KNOWN to be a non-union scalar (where 0 is an ordinary value), else NULL:
 *   - a numeric or bool literal;
 *   - a call to a user function whose declared return is a scalar;
 *   - a module-form call whose interface record states a scalar return with
 *     no "error" key, and is not a `"gen":"abi"` placeholder record;
 *   - a parameter annotated with a scalar type, or an immutable `let`
 *     annotated with one or bound to one of the above (a `mut` binding is
 *     never judged: an assignment may give it an error channel, C067).
 * Deliberately NOT judged: bool — the zero test IS the truth test, so
 * `mt file.exists(p) {$ok:v v;$err:e false}` yields exactly the bool (toke-ooke
 * test_cli.tk writes this three times); pointer-typed values (str, arrays, structs) —
 * the zero test is then a null test, which is how every fallible stdlib
 * pointer return signals failure, so an interface that omits its "error"
 * key would be a false diagnostic; receiver calls and `.get` (optional
 * results); anything the checker could not type.
 */
static const char *import_module_path(Ctx *cx, const char *alias,
                                      char *buf, size_t bufsz);
static int holds_integers(Ctx *cx, const Node *b);
static int kind_is_scalar(TypeKind k) {
    switch (k) {
    case TY_I64: case TY_U64: case TY_F64: case TY_I8:
    case TY_I16: case TY_I32: case TY_U8: case TY_U16: case TY_U32:
    case TY_F32: return 1;
    default: return 0;
    }
}
static int spelling_is_scalar(const char *t) {
    static const char *sc[] = { "i64", "u64", "f64", "i8", "i16",
                                "i32", "u8", "u16", "u32", "f32", "byte", NULL };
    if (!t) return 0;
    for (int i = 0; sc[i]; i++) if (strcmp(t, sc[i]) == 0) return 1;
    return 0;
}
/* 127.633: is `scr` an array's `.get(i)` / subscript, in place or through an
 * unannotated immutable `let`? */
static int scr_is_array_get(Ctx *cx, const Node *scr, int depth) {
    if (!scr || depth > 2) return 0;
    if (scr->kind == NODE_INDEX_EXPR) {
        const Type *bt = scr->child_count > 0 && scr->children[0]
                       ? scr->children[0]->rtype : NULL;
        return bt && bt->kind == TY_ARRAY;
    }
    if (scr->kind != NODE_IDENT || !cx->fn_node) return 0;
    char nb[128]; TOKSTR(nb, cx->src, scr);
    int nlen = (int)strlen(nb);
    if (arm_bind_lookup(cx, nb, nlen, scr)) return 0;
    const Node *bn = local_in_force(cx, nb, nlen, scr);
    return bn && bn->kind == NODE_BIND_STMT && bn->child_count == 2
        && scr_is_array_get(cx, bn->children[1], depth + 1);
}
/*
 * mt_sum_elem_lookup (127.633) -- is this a result match over an array lookup
 * whose element type is the sum `scr`?  Its arms test the lookup (`$ok`, and
 * `$err`), so the variant coverage of the element does not apply -- the record
 * case is 127.424 / 127.426.  Only when every arm is `$ok`/`$err`, the sum
 * itself declares neither name (`t=$r{$ok:i64;$err:$str}` is judged as the sum
 * it is), and the subject is a `.get` / subscript of an array, in place or
 * through an unannotated `let`.  A result match on any other plain sum value
 * keeps its E4010: no lookup stands there for `$ok` to name.
 */
static int mt_sum_elem_lookup(Ctx *cx, const Node *subj, const Type *scr,
                              const char *const *tags, int ntags) {
    for (int i = 0; i < ntags; i++)
        if (strcmp(tags[i], "ok") && strcmp(tags[i], "err")) return 0;
    for (int i = 0; i < scr->field_count; i++) {
        const char *vn = scr->field_names ? scr->field_names[i] : NULL;
        if (vn && vn[0] == '$') vn++;
        if (vn && (!strcmp(vn, "ok") || !strcmp(vn, "err"))) return 0;
    }
    return scr_is_array_get(cx, subj, 0);
}

/*
 * untyped_value (127.724, review) -- the type of the value `n` yields where
 * infer() leaves it unknown but the call or operand states it, or NULL.  Used
 * only to compare the branches of an `mt` or `if`: `$err:e m.getor("k";1)`,
 * `xs.contains(1)`, `s.toint("7")!$e` and a name bound to one were skipped as
 * unresolved, and beside a str arm their integer was used as a pointer.
 */
static Type *std_scalar_ret_any(Ctx *cx, const Node *call);
static Type *sc_recv_type(Ctx *cx, const Node *call);
static const Type *recv_method_recv(Ctx *cx, const Node *call, char member[128]);
/* `e.starts(p)` with `e` a str, array or map an arm in force binds. */
static int arm_value_recv(Ctx *cx, const Node *call, char member[128]) {
    const Node *cal = call->child_count > 0 ? call->children[0] : NULL;
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2 || !cal->children[0]
        || cal->children[0]->kind != NODE_IDENT || !cal->children[1]) return 0;
    char nb[128]; TOKSTR(nb, cx->src, cal->children[0]);
    const Type *t = arm_bind_lookup(cx, nb, (int)strlen(nb), cal->children[0]);
    if (!t || (t->kind != TY_STR && t->kind != TY_ARRAY && t->kind != TY_MAP)) return 0;
    char mb[128]; TOKSTR(mb, cx->src, cal->children[1]);
    memcpy(member, mb, sizeof mb);
    return 1;
}
static Type *untyped_value(Ctx *cx, const Node *n, int depth);
/* Does the assignment `x` store an integer, taking every `mut` not yet ruled out
 * (HeldInt.may) for one?  A union is not, in whichever branch it stands. */
/* 127.780: is every value given to `id`, a `mut.0`, an `el` or a union of one?
 * The type judged for it is then what one of them holds: `r=d.get("k")` over
 * records was "expected 'r', got 'r!$err'". */
static int holds_unions_of(Ctx *cx, const Node *id, const Type *el) {
    const Node *b = id && id->kind == NODE_IDENT ? fnval_binding(cx, id) : NULL;
    struct HeldCache *h = held_cache(cx);
    if (!h || !b || b->kind != NODE_MUT_BIND_STMT || b->child_count != 2
        || !b->children[1] || b->children[1]->kind != NODE_INT_LIT) return 0;
    for (int i = 0; i < h->n; i++) {
        if (h->asg[i].b != b) continue;
        const Node *v = h->asg[i].a->children[1];
        const Type *t = v ? v->rtype : NULL;
        if (!v || !t) continue;                    /* compared when it is inferred */
        HeldSeen seen; seen.n = 0; seen.when = HELD_HERE;
        const Type *u = t->kind == TY_ERROR_TYPE ? t : held_union_rec(cx, v, &seen);
        t = u ? u->elem : judged(cx, v, t);
        if (!t || t->kind == TY_UNKNOWN || !types_compat((Type *)t, (Type *)el)) return 0;
    }
    return 1;
}
static int arm_enter(Ctx *cx, const Node *m, const Node *a);
/* Every branch counts: in `b=if(c){a}el{1}` the 1 says nothing of an `a` that
 * holds a union.  An arm that returns gives no value. */
enum { INT_NO, INT_YES, INT_NONE };   /* NONE: every branch returns */
static int yields_integer(Ctx *cx, const Node *n, int depth) {
    if (!n || depth > 8) return INT_NO;
    if (n->kind == NODE_IF_STMT) {
        if (n->child_count < 3) return INT_NO;
        int some = INT_NONE;
        for (int i = 1; i < 3; i++) {
            const Node *b = n->children[i];
            int y = yields_integer(cx, b && b->kind == NODE_IF_STMT ? b : if_branch_tail_expr(b), depth + 1);
            if (y == INT_NO) return y;
            if (y == INT_YES) some = y;
        }
        return some;
    }
    if (n->kind == NODE_MATCH_STMT) {
        int some = INT_NONE;
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            const Node *b = a && a->kind == NODE_MATCH_ARM && a->child_count > 2 ? a->children[2] : NULL;
            if (!b) return INT_NO;
            if (b->kind == NODE_RETURN_STMT) continue;
            int pushed = arm_enter(cx, n, a);
            int y = yields_integer(cx, b, depth + 1);
            cx->armb_count -= pushed;
            if (y == INT_NO) return y;
            if (y == INT_YES) some = y;
        }
        return some;
    }
    const Type *t = untyped_value(cx, n, depth);
    if (t) return is_integer(t) ? INT_YES : INT_NO;
    /* what an arm binds, or a field: the declarations say.  Beside `$err:e 0`
     * it may be a record or an array, for which the 0 stands (a null). */
    const Node *b = n->kind == NODE_IDENT ? fnval_binding(cx, n) : NULL;
    if (n->kind != NODE_FIELD_EXPR && !(b && b->kind == NODE_MATCH_ARM)) return INT_NO;
    t = nominal_of(cx, n, n->rtype, 0);
    return t && is_integer(t) ? INT_YES : INT_NO;
}
static int stores_integer(Ctx *cx, const HeldAsg *x) {
    const Node *v = x->a->children[1];
    if (!v || yields_integer(cx, v, 1) != INT_YES) return 0;
    HeldSeen seen; seen.n = 0; seen.when = HELD_HERE;
    return !may_yield_union(v) || !held_union_rec(cx, v, &seen);
}
/* 127.757: is every value assigned to `b`, a `mut` begun with an integer, one
 * too?  `let r=mut.0;r=xs.get(1)` makes r a str, which it may be, so the 0 it
 * began with says nothing about it.
 *
 * Decided for the function's `mut`s together: each is taken for an integer
 * until an assignment says otherwise, and that is repeated until nothing
 * changes.  Asked binding by binding, a few `mut`s copied to one another took
 * minutes.  A yes is kept; a no may only mean "not inferred yet". */
static int holds_integers(Ctx *cx, const Node *b) {
    struct HeldCache *h = held_cache(cx);
    if (!h) return 0;
    if (h->n == 0) return 1;                             /* nothing is assigned */
    if (!h->ints) {
        h->ints = (HeldInt *)arena_alloc(cx->env->arena, h->n * (int)sizeof *h->ints);
        if (!h->ints) return 0;
        for (int i = 0; i < h->n; i++) {
            int k = 0;
            while (k < h->nints && h->ints[k].b != h->asg[i].b) k++;
            if (k == h->nints) { memset(&h->ints[k], 0, sizeof *h->ints); h->ints[h->nints++].b = h->asg[i].b; }
            h->asg[i].bi = k;
        }
    }
    int k = 0;
    while (k < h->nints && h->ints[k].b != b) k++;
    if (k == h->nints || h->ints[k].yes) return 1;
    if (h->deciding) return h->ints[k].may;
    h->deciding = 1;
    for (int i = 0; i < h->nints; i++) {
        const Node *m = h->ints[i].b;
        h->ints[i].may = m && m->child_count == 2 && m->children[1]
                      && m->children[1]->kind == NODE_INT_LIT;
    }
    /* A no stands until more of the assigned values has been inferred: only
     * that can change it. */
    int seen = 0;
    for (int i = 0; i < h->n; i++) {
        const Node *v = h->asg[i].a->children[1];
        seen += v && v->rtype != NULL;
    }
    if (!h->decided || seen != h->decided - 1) {
        h->decided = seen + 1;
        /* 127.771: up and down in turn, so that `a=b;b=c;..` in either order
         * is ruled out in one pass and not one name a pass */
        for (int again = 1, down = 0; again; down = !down) {
            again = 0;
            for (int j = 0; j < h->n; j++) {
                int i = down ? h->n - 1 - j : j;
                HeldInt *y = &h->ints[h->asg[i].bi];
                if (!y->may || y->yes || stores_integer(cx, &h->asg[i])) continue;
                y->may = 0; again = 1;
            }
        }
        for (int i = 0; i < h->nints; i++) if (h->ints[i].may) h->ints[i].yes = 1;
    }
    h->deciding = 0;
    return h->ints[k].yes;
}
/* Puts the name the arm `a` of `m` binds in force, as when its body was
 * inferred; 1 when there is one, for the caller to take off armb_count. */
static int arm_enter(Ctx *cx, const Node *m, const Node *a) {
    if (!a->children[1] || a->children[1]->kind != NODE_IDENT
        || cx->armb_count >= TKC_MAX_ARM_BINDS) return 0;
    int k = cx->armb_count++;
    cx->armb[k].name = cx->src + a->children[1]->tok_start;
    cx->armb[k].len = a->children[1]->tok_len;
    cx->armb[k].ty = arm_bind_type(cx, m, a);
    cx->armb[k].body = a->children[2];
    return 1;
}
static Type *untyped_value(Ctx *cx, const Node *n, int depth) {
    if (!n || depth > 8) return NULL;
    Arena *A = cx->env->arena;
    if (n->rtype && n->rtype->kind != TY_UNKNOWN)
        return tk_type_has_unknown(n->rtype) ? NULL : n->rtype;
    switch (n->kind) {
    case NODE_INT_LIT: return mk_type(A, TY_I64);
    case NODE_CALL_EXPR: {
        Type *t = std_scalar_ret_any(cx, n);
        if (t) return t;
        t = call_decl_ret_type(cx, n);
        if (t) return t->kind == TY_ERROR_TYPE || tk_type_has_unknown(t) ? NULL : t;
        t = map_getor_value(cx, n);
        if (!t) t = sc_recv_type(cx, n);
        /* the methods that answer a scalar whatever they are asked of, also of
         * a name an arm binds, which recv_method_recv does not follow */
        char m[128];
        if (!t && (recv_method_recv(cx, n, m) || arm_value_recv(cx, n, m))) {
            static const char *const bs[] = { "contains", "starts", "ends", "eq", NULL };
            static const char *const is[] = { "len", "indexof", "find", "charat", NULL };
            for (int i = 0; bs[i]; i++) if (!strcmp(m, bs[i])) t = mk_type(A, TY_BOOL);
            for (int i = 0; is[i]; i++) if (!strcmp(m, is[i])) t = mk_type(A, TY_I64);
        }
        return t && t->kind != TY_UNKNOWN && !tk_type_has_unknown(t) ? t : NULL;
    }
    case NODE_PROPAGATE_EXPR: {
        const Type *u = n->child_count > 0 ? held_union(cx, n->children[0]) : NULL;
        Type *t = u ? u->elem : NULL;
        return t && t->kind != TY_UNKNOWN && !tk_type_has_unknown(t) ? t : NULL;
    }
    case NODE_IDENT: {
        const Node *b = fnval_binding(cx, n);
        if (!b || b->child_count != 2 || !b->children[1]) return NULL;
        if (b->kind == NODE_BIND_STMT) return untyped_value(cx, b->children[1], depth + 1);
        /* a `mut` or a loop counter begun with an integer holds a number, or
         * a union of one */
        if ((b->kind != NODE_MUT_BIND_STMT && b->kind != NODE_LOOP_INIT)
            || b->children[1]->kind != NODE_INT_LIT) return NULL;
        return holds_integers(cx, b) ? mk_type(A, TY_I64) : NULL;
    }
    case NODE_UNARY_EXPR:
        return n->child_count > 0 ? untyped_value(cx, n->children[0], depth + 1) : NULL;
    case NODE_BINARY_EXPR:
        if (n->op != TK_PLUS && n->op != TK_MINUS && n->op != TK_STAR && n->op != TK_SLASH)
            return NULL;
        if (n->child_count == 2) {                /* both known, or it may be an f64 */
            Type *l = untyped_value(cx, n->children[0], depth + 1);
            Type *r = untyped_value(cx, n->children[1], depth + 1);
            if (is_numeric(l) && is_numeric(r)) return is_integer(l) ? r : l;
        }
        return NULL;
    case NODE_IF_STMT:
        for (int i = 1; i < n->child_count && i < 3; i++) {
            const Node *b = n->children[i];
            Type *t = untyped_value(cx, b && b->kind == NODE_IF_STMT ? b
                                        : if_branch_tail_expr(b), depth + 1);
            if (t) return t;
        }
        return NULL;
    case NODE_MATCH_STMT:
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            const Node *b = a && a->kind == NODE_MATCH_ARM && a->child_count > 2 ? a->children[2] : NULL;
            if (!b || b->kind == NODE_RETURN_STMT || null_filler(cx, b)) continue;
            int pushed = arm_enter(cx, n, a);
            Type *t = untyped_value(cx, b, depth + 1);
            cx->armb_count -= pushed;
            if (t) return t;
        }
        return NULL;
    default: return NULL;
    }
}

static const char *mt_nonunion_scalar(Ctx *cx, const Node *scr, int depth) {
    if (!scr || depth > 2) return NULL;
    switch (scr->kind) {
    case NODE_INT_LIT:   return "i64";
    case NODE_FLOAT_LIT: return "f64";
    case NODE_CALL_EXPR: {
        if (scr->child_count < 1 || !scr->children[0]) return NULL;
        const Node *callee = scr->children[0];
        if (callee->kind == NODE_FIELD_EXPR) {
            if (callee->child_count < 2 || !callee->children[0]
                || callee->children[0]->kind != NODE_IDENT || !callee->children[1])
                return NULL;
            char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
            char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
            char mbuf[256];
            if (alias_shadowed(cx, callee->children[0])) return NULL;   /* 127.214 */
            if (!import_module_path(cx, ab, mbuf, sizeof mbuf)) return NULL;
            Decl *d = tc_lookup(cx->env->names->module_scope, ab, (int)strlen(ab));
            if (d && d->kind != DECL_IMPORT_ALIAS) return NULL;
            const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
            if (!f || f->abi_ret || f->okret || !f->ret) return NULL;
            return spelling_is_scalar(f->ret) ? f->ret : NULL;
        }
        if (callee->kind != NODE_IDENT) return NULL;
        Type *rt = call_decl_ret_type(cx, scr);
        return rt && kind_is_scalar(rt->kind) ? type_name(rt) : NULL;
    }
    case NODE_IDENT: {
        if (!cx->fn_node) return NULL;
        char nb[128]; TOKSTR(nb, cx->src, scr);
        int nlen = (int)strlen(nb);
        if (arm_bind_lookup(cx, nb, nlen, scr)) return NULL;
        /* The binder in force at the use, found lexically: a closure
         * parameter, loop-init `let` or body `let` of the same name shadows
         * a function parameter.  A parameter binder is judged by its own
         * annotation, whether it belongs to the function or to a closure
         * inside it: it is exactly what the subject names. */
        const Node *bd = tk_binder_at(cx->fn_node, cx->src,
                                      in_tree_use(cx, scr), nb, nlen, NULL);
        if (bd && bd->kind == NODE_PARAM) {
            if (bd->child_count < 2 || !bd->children[1]) return NULL;
            Type *pt = resolve_type(cx, bd->children[1]);
            return pt && kind_is_scalar(pt->kind) ? type_name(pt) : NULL;
        }
        const Node *bn = local_in_force(cx, nb, nlen, scr);
        /* Not a `mut` binding: one later assigned a fallible call carries
         * that call's error channel (C067 — `let r=mut.0; r=s.toint("0");
         * mt r {..}` takes $ok with 0), so its initialiser does not say
         * what the match meets -- unless every value it is ever assigned is
         * known to be a plain integer (127.768). */
        if (bn && bn->kind == NODE_MUT_BIND_STMT && bn->child_count == 2 && bn->children[1]
            && bn->children[1]->kind == NODE_INT_LIT)
            return holds_integers(cx, bn) ? "i64" : NULL;
        if (!bn || bn->kind != NODE_BIND_STMT)
            return NULL;
        if (bn->child_count > 2 && bn->children[1]) {
            Type *lt = resolve_type(cx, bn->children[1]);
            return lt && kind_is_scalar(lt->kind) ? type_name(lt) : NULL;
        }
        if (bn->child_count == 2 && bn->children[1])
            return mt_nonunion_scalar(cx, bn->children[1], depth + 1);
        return NULL;
    }
    default:
        return NULL;
    }
}

/*
 * empty_arr_first_elem (127.229 item 6) — the element type of an un-annotated
 * `let r=mut.@()`, taken from the first append to it in source order:
 * `r=r+@(e;..)` (the literal's element type) or `r=r.append(e)` /
 * `r=r.push(e)` / a bare `r.append(e)` (the type of e).  NULL when there is
 * no such append, when it names another binding of `r` (a shadow), or when
 * the element's type is not established.
 *
 * Left untyped, `let r=mut.@(); r=r+@(@(i;j))` printed its inner arrays as
 * addresses: the emitter reads the checker's rtype to pick the element
 * rendering (json_arr_shape), and an unknown element is rendered as i64.
 * `:@@i64` fixed it; inferring what the first append stores gives the
 * binding the type that annotation states.  A later append of another type
 * is then E4031 through the ordinary array-concatenation rule, as for an
 * annotated binding.
 *
 * Runs under the caller's bind_infer_depth guard: the append's element may
 * name `r` itself (`r=r+@(r.len)`), which re-enters bind_init_type.
 */
static const Node *first_append_elem(const Node *a, const char *src,
                                     const Node *bn, const char *nm, int nl,
                                     int *is_lit) {
    if (!a) return NULL;
    const Node *tgt = NULL, *rhs = NULL, *call = NULL;
    if (a->kind == NODE_ASSIGN_STMT && a->child_count >= 2 && a->children[0]
        && a->children[0]->kind == NODE_IDENT
        && ident_same(a->children[0], src, nm, nl)
        && a->tok_start > bn->tok_start) {
        tgt = a->children[0]; rhs = a->children[1];
    } else if (a->kind == NODE_CALL_EXPR && a->tok_start > bn->tok_start) {
        call = a;
    }
    if (rhs && rhs->kind == NODE_BINARY_EXPR && rhs->op == TK_PLUS
        && rhs->child_count == 2 && rhs->children[0]
        && rhs->children[0]->kind == NODE_IDENT
        && ident_same(rhs->children[0], src, nm, nl)
        && rhs->children[1] && rhs->children[1]->kind == NODE_ARRAY_LIT
        && rhs->children[1]->child_count > 0) {
        (void)tgt;
        *is_lit = 1;
        return rhs->children[1];
    }
    if (rhs && rhs->kind == NODE_CALL_EXPR) call = rhs;
    if (call && call->child_count == 2 && call->children[0]
        && call->children[0]->kind == NODE_FIELD_EXPR
        && call->children[0]->child_count >= 2
        && call->children[0]->children[0]
        && call->children[0]->children[0]->kind == NODE_IDENT
        && ident_same(call->children[0]->children[0], src, nm, nl)
        && call->children[0]->children[1]) {
        const Node *m = call->children[0]->children[1];
        int ml = m->tok_len;
        const char *ms = src + m->tok_start;
        if ((ml == 6 && !strncmp(ms, "append", 6)) ||
            (ml == 4 && !strncmp(ms, "push", 4))) {
            *is_lit = 0;
            return call->children[1];
        }
    }
    for (int i = 0; i < a->child_count; i++) {
        const Node *r = first_append_elem(a->children[i], src, bn, nm, nl, is_lit);
        if (r) return r;
    }
    return NULL;
}
static Type *empty_arr_first_elem(Ctx *cx, const Node *bn) {
    if (!cx->fn_node || !bn || bn->child_count < 1 || !bn->children[0]) return NULL;
    if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
    char nb[128]; TOKSTR(nb, cx->src, bn->children[0]);
    int nl = (int)strlen(nb);
    if (!nl) return NULL;
    int is_lit = 0;
    const Node *e = first_append_elem(cx->fn_node, cx->src, bn, nb, nl, &is_lit);
    if (!e) return NULL;
    /* An integer LITERAL does not fix the element type -- it narrows to
     * whatever the array meets later (`r=r.append(5); <r` from an `:@u64`
     * function, corpus P3-A-SRT-0008v82).  Such an array keeps the unknown
     * element it had, which renders as i64 exactly as before. */
    {
        int neg; unsigned long long mag;
        if (!is_lit && lit_int_value(cx->src, e, &neg, &mag)) return NULL;
        if (is_lit) {
            int all = 1;
            for (int i = 0; i < e->child_count; i++)
                if (!e->children[i] || !lit_int_value(cx->src, e->children[i], &neg, &mag)) { all = 0; break; }
            if (all) return NULL;
        }
    }
    /* the append must be to THIS binding, not a later shadow of the name */
    if (find_binding_before(cx->fn_node, cx->src, nb, nl, e) != bn) return NULL;
    cx->bind_infer_depth++;
    Type *t = e->rtype ? e->rtype : infer(cx, e);
    cx->bind_infer_depth--;
    if (!t || t->kind == TY_UNKNOWN || t->kind == TY_VOID) return NULL;
    if (is_lit) {
        if (t->kind != TY_ARRAY || !t->elem || t->elem->kind == TY_UNKNOWN
            || t->elem->kind == TY_VOID) return NULL;
        t = t->elem;
    }
    /* An INTEGER element (any width) adds nothing the i64 default does not
     * render, and fixing it to u64 made `out=out.append(s.len(x)); <out`
     * from an `:@i64` function E4031 (corpus P3-D-DAT-0012v123): arrays do
     * not widen element types.  Only a representation-bearing element
     * (str, bool, float, array, map, struct) is adopted. */
    if (is_integer(t)) return NULL;
    return t;
}

/*
 * 127.326 — the value type of an expression-`if` used as an initialiser,
 * `let d=if(c){m}el{m2}`, or NULL to leave the binding unknown.
 *
 * Spec v0.4 §C: "Both arms are blocks whose value is the block's tail
 * expression; the two tails must have the same type."  So the binding takes
 * that type when the checker knows it for both tails and they are identical
 * (tk_type_identical; 127.374: known_value_type).  Any other shape — a branch whose last statement is not an expression (a `<`
 * return, a `br`, a binding), an unknown tail, or tails of different types —
 * answers NULL, the behaviour before this story.  No join rule is invented.
 *
 * The tails' types are read from the rtype memo infer() stored when the
 * binding statement itself was walked, never by re-walking the branches:
 * infer() on an IF_STMT pushes a scope and would repeat every diagnostic in
 * them once per reference to the binding.  A tail not yet walked has no
 * rtype and answers NULL.  An `el if` chain recurses (depth-guarded), and
 * since 127.327 so does a tail that is itself an `mt` (tail_value_type).
 * 127.632: an integer literal tail has the other tail's narrow type, as in
 * if_tails_agree: `if(c){200}el{y}` with y:u8 is a u8.
 */
static Type *if_expr_bind_type(Ctx *cx, const Node *ifn) {
    if (!ifn || ifn->kind != NODE_IF_STMT || ifn->child_count < 3) return NULL;
    if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
    Type *agreed = NULL;
    const Node *first = NULL;                    /* the then-tail expression */
    for (int i = 1; i < 3; i++) {
        const Node *br = ifn->children[i], *te = NULL;
        Type *bt = NULL;
        if (!br) return NULL;
        if (br->kind == NODE_IF_STMT) {
            bt = tail_value_type(cx, br);
        } else if (br->kind == NODE_STMT_LIST && br->child_count > 0) {
            const Node *tail = br->children[br->child_count - 1];
            if (!tail || tail->kind != NODE_EXPR_STMT || tail->child_count < 1
                || !tail->children[0])
                return NULL;
            te = tail->children[0];
            bt = tail_value_type(cx, te);                  /* 127.327 */
        }
        if (!known_value_type(bt)) return NULL;
        if (!agreed) { agreed = bt; first = te; }
        else if (arm_types_agree(agreed, bt)) continue;
        else if (is_narrow_int(agreed) && lit_narrows(cx->src, te, agreed)) continue;
        else if (is_narrow_int(bt) && lit_narrows(cx->src, first, bt)) agreed = bt;
        else return NULL;
    }
    return agreed;
}

static Type *recv_method_result_type(Ctx *cx, const Node *call);   /* 127.364 */
static Type *recv_method_mut_result_type(Ctx *cx, const Node *bn); /* 127.371 */
static Type *recv_slot_union(Ctx *cx, const Node *call);          /* 127.462 */
static Type *handle_callee_type(Ctx *cx, const Node *callee);   /* 127.570 */
static Type *bind_init_type(Ctx *cx, const Node *bn) {
    if (!bn || bn->child_count < 2 || !bn->children[1]) return NULL;
    const Node *initN = bn->children[1];
    switch (initN->kind) {
    /* 127.570: `let h=sc w(x)` binds the task's handle, `sc():T`. */
    case NODE_SC_TASK_EXPR: {
        if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
        cx->bind_infer_depth++;
        Type *it = infer(cx, initN);
        cx->bind_infer_depth--;
        return it && it->kind == TY_TASK ? it : NULL;
    }
    case NODE_CALL_EXPR: {
        /* 127.570: `let r=h()` binds what the read yields, T. */
        if (cx->has_sc) {
            Type *ht = handle_callee_type(cx, initN->child_count > 0 ? initN->children[0] : NULL);
            if (ht) return ht->elem && ht->elem->kind != TY_UNKNOWN
                         && ht->elem->kind != TY_VOID ? ht->elem : NULL;
        }
        /* 138.3: a std call's adopted scalar return types an IMMUTABLE let
         * only -- the rule 127.176 set for std-str bindings, pinned by C055
         * case 3 (`let t=mut.st.trim(..)` is not judged). */
        if (bn->kind != NODE_BIND_STMT && std_scalar_ret(cx, initN)) return NULL;
        Type *rt = call_decl_ret_type(cx, initN);
        if (rt && rt->kind != TY_UNKNOWN && rt->kind != TY_VOID) return rt;
        /* 127.319: a std `T!E` binds its union, `let` and `mut` alike -- a
         * user `T!E` call (call_decl_ret_type) and a map lookup (127.244,
         * C881 v12) bind theirs either way. */
        {
            Type *su = std_slot_union(cx, initN);
            if (su) return su;
        }
        /* 127.462: and so does its receiver spelling (`t.slice(a;b)`). */
        if (cx->bind_infer_depth < MAX_BIND_INFER_DEPTH) {
            cx->bind_infer_depth++;
            Type *ru = recv_slot_union(cx, initN);
            cx->bind_infer_depth--;
            if (ru) return ru;
        }
        /* 127.325: `let d=mm.getor(k;D)` binds the map's value V, the type
         * the same call has in place (infer, 127.320).  Left unknown, `d`
         * on a map of maps lost its value type, so `d.getor("k";0.5)` read
         * an inner f64 as its raw bits and a bool as 1/0.  A `mut` binding
         * is typed too: unlike a std scalar (138.3), V is the map's own
         * stated type, not an interface spelling.  The receiver may name
         * another binding, so this takes the depth guard. */
        if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
        cx->bind_infer_depth++;
        Type *gt = map_getor_type(cx, initN);
        /* 127.364: `let x=a.slice(0;2)` binds what the same call has in
         * place -- a kind-preserving receiver method's result.  A `mut`
         * binding's initialiser does not state what later assignments store
         * (the 127.176 / 138.3 rule), so 127.371 types one only when every
         * assignment to it stores the same type (recv_method_mut_result_type,
         * the 127.315 model). */
        if (!gt && bn->kind == NODE_BIND_STMT)
            gt = recv_method_result_type(cx, initN);
        else if (!gt && bn->kind == NODE_MUT_BIND_STMT)
            gt = recv_method_mut_result_type(cx, bn);
        cx->bind_infer_depth--;
        /* 127.632: a call of a closure or another function value (`let v=c(1)`)
         * binds the type the call has; 127.713: also where the value called is
         * itself an expression, `mk(2)(1)` or, for a task, `h()(1)`. */
        if (!gt && initN->children[0] && initN->children[0]->kind != NODE_FIELD_EXPR
            && known_value_type(initN->rtype))
            gt = initN->rtype;
        return gt;
    }
    /* 127.632: `let v=f(x)!$e` binds the ok payload and `let n=-k` what `k`
     * is: the type the statement's own walk gave the initialiser, as for a
     * binary (below).  Untyped, a u8 field or value bound this way was
     * computed at 64 bits, and a u8 of 200 printed -56. */
    case NODE_PROPAGATE_EXPR:
        return known_value_type(initN->rtype) ? initN->rtype : NULL;
    case NODE_IDENT: {
        if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
        cx->bind_infer_depth++;
        Type *it = infer(cx, initN);
        cx->bind_infer_depth--;
        if (it && it->kind != TY_UNKNOWN && it->kind != TY_VOID) return it;
        return NULL;
    }
    case NODE_STRUCT_LIT: case NODE_MAP_LIT: {
        Type *it = infer(cx, initN);
        if (it && (it->kind == TY_MAP || it->kind == TY_STRUCT)) return it;
        return NULL;
    }
    /* 127.224: a field read also binds an ARRAY (`let ws=b.words` on a
     * `words:@str` field).  Leaving it out left `ws` untyped, so
     * `ws.get(1)`/`ws.contains(..)` dispatched on the backend's guess.  A
     * field's operand can name another binding, so this takes the depth
     * guard like the other re-entrant cases. */
    case NODE_FIELD_EXPR: {
        if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
        cx->bind_infer_depth++;
        Type *it = infer(cx, initN);
        cx->bind_infer_depth--;
        if (it && (it->kind == TY_MAP || it->kind == TY_STRUCT ||
                   it->kind == TY_ARRAY || is_narrow_int(it))) return it;   /* 127.632 */
        return NULL;
    }
    /* 127.224 / 127.223 item 7: `let s=a+a` on u64, `let w=v-1`.  The
     * binding was untyped, so `\(s>a)` compared signed and `w as u64` drew
     * no W1001 while `(v-1) as u64` did.  Operands name other bindings, so
     * this takes the depth guard. */
    case NODE_BINARY_EXPR: {
        /* The binding statement inferred its initialiser already (and
         * reported anything wrong with it there); re-walking it on every
         * reference repeated those diagnostics — `let s=a+"x"` drew its
         * E4031 once per use of `s` (C043).  Use the memoised type; infer
         * only when the statement has not been walked yet. */
        Type *it = initN->rtype;
        if (!it) {
            if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
            cx->bind_infer_depth++;
            it = infer(cx, initN);
            cx->bind_infer_depth--;
        }
        if (it && it->kind != TY_UNKNOWN && it->kind != TY_VOID) return it;
        return NULL;
    }
    /*
     * 127.129 / 127.152 (landed 2026-09-24) — the three remaining container
     * cases.  Measured before the change with the compiler's own AST
     * (`--dump-ast` over 438 parsable .tk/.toke sources in this repo): 236
     * un-annotated ARRAY_LIT bindings in 174 files, 59 INDEX_EXPR in 42, 40
     * CAST_EXPR in 8.  A regex cannot find these — `;` is toke's argument
     * separator as well as its statement separator — so the AST is the only
     * honest way to size it.
     *
     * All three go through infer() and take the depth guard, because unlike
     * MAP_LIT their operands can name other bindings (`let b=a.get(0); let
     * a=b.get(0);` would otherwise recurse forever through NODE_IDENT).
     *
     * NODE_INDEX_EXPR is the `.get(k)` spelling: `parse_get_postfix` lowers a
     * one-argument `.get` to an index expression, not a call, so `let
     * s=m.get("k")` was TY_UNKNOWN even though `m` has been a typed map since
     * 127.114.  That hole is what fed the segfaults in 127.128/127.151.
     *
     * Re-entry is what makes this delicate: infer() has no memo, so the
     * initialiser is re-walked on every reference to the binding.  The three
     * E4031s in NODE_INDEX_EXPR and the W1001 in NODE_CAST_EXPR had no
     * tc_first_report() guard and would have double-reported; they are
     * guarded now, the same fix 136.36 made for the map path.
     */
    case NODE_ARRAY_LIT: {
        if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
        cx->bind_infer_depth++;
        Type *it = infer(cx, initN);
        cx->bind_infer_depth--;
        /* An empty literal `@()` infers elem TY_UNKNOWN; that is still a
         * useful array type, so only the kind is required here. */
        if (it && it->kind == TY_ARRAY) {
            /* 127.229 item 6: a `mut` empty `@()` takes its element type
             * from its first append (empty_arr_first_elem). */
            if ((!it->elem || it->elem->kind == TY_UNKNOWN)
                && initN->child_count == 0 && bn->kind == NODE_MUT_BIND_STMT) {
                Type *et = empty_arr_first_elem(cx, bn);
                if (et) {
                    Type *at = mk_type(cx->env->arena, TY_ARRAY);
                    if (at) { at->elem = et; return at; }
                }
            }
            return it;
        }
        return NULL;
    }
    case NODE_CAST_EXPR: case NODE_INDEX_EXPR: {
        if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
        cx->bind_infer_depth++;
        Type *it = infer(cx, initN);
        cx->bind_infer_depth--;
        if (it && it->kind != TY_UNKNOWN && it->kind != TY_VOID) return it;
        return NULL;
    }
    /*
     * 127.157 (2026-09-24) — a string literal initialiser is a `str`.
     *
     * Without this `let a="x"; let b="y"; a+b` left both operands
     * TY_UNKNOWN, the numeric-only `+` rule (ADR-0004; v0.3 spec §operators,
     * "`+` add (numeric only)", not superseded by v0.4) could not fire, and
     * the program compiled and printed "xy" — while the identical expression
     * through two `str` parameters was E4031.  The rule is the spec's; the
     * local-binding path was the false negative.
     *
     * Deliberately NOT routed through infer(): a literal's type is fixed by
     * its token, and infer() on a STR_LIT runs check_interp_composites(),
     * which re-lexes every `\(…)` and emits E4032 with no tc_first_report()
     * guard — re-entering it once per reference to the binding would repeat
     * that diagnostic.  The literal is still inferred exactly once, at its
     * own binding statement.
     *
     * Only STR_LIT here: the rest of the literal group (INT/FLOAT/BOOL) is
     * below, each landed on its own blast radius.
     */
    case NODE_STR_LIT:
        return mk_type(cx->env->arena, TY_STR);
    /*
     * 127.229 item 1 / 127.230 item 2 — an integer literal initialiser is an
     * i64 (the type infer() gives the literal itself, and the type a
     * `lp(let i=0;..)` counter already gets, 127.178).
     *
     * Left out, `let x=5` was TY_UNKNOWN, so nothing downstream judged it:
     * `x.len`, `x.slice(0;1)`, `x.charat(0)` passed --check and read an i64
     * as a pointer at run time (garbage or SIGBUS), and `let b=3; g(b)` into
     * a str parameter was clean while `g(3)` was E4031.  A negated literal
     * (`let d=-1`) is the same fact.  FLOAT_LIT and BOOL_LIT are below
     * (127.230 item 7, 127.248 (1)).
     *
     * Immutable `let` only.  A `let x=mut.0` is routinely re-assigned a
     * value of another type -- an error union (`acc=check(0-2); mt acc
     * {..}`, test/codegen/cg_err_union.tk, the C067 shape) or a u64 that a
     * later `hi=mid-1` stores back -- so its initialiser does not state its
     * type; typing it turned both into false E4031s in the tree sweep.
     */
    case NODE_INT_LIT:
        return bn->kind == NODE_BIND_STMT ? mk_type(cx->env->arena, TY_I64) : NULL;
    /* 127.230 item 7: the same hole for a float literal -- `let a=2.5;
     * g(a)` into an i64 parameter passed --check and handed over the raw
     * f64 bits (4612811918334230528), and `let c:i64=a+1.0` was accepted.
     * Same immutable-only rule. */
    case NODE_FLOAT_LIT:
        return bn->kind == NODE_BIND_STMT ? mk_type(cx->env->arena, TY_F64) : NULL;
    /* 127.248 (1): the last of the literal group.  `let b=true; b.len()`
     * passed --check -- 127.229 item 1's scalar-receiver rule never saw a
     * bool it could judge -- and died in codegen (E9003, `'%t1' defined
     * with type 'i1' but expected 'i64'`).  A bool PARAMETER and a bound
     * comparison (`let b=1<2`) were already judged.  Same immutable-only
     * rule as the int and float literals. */
    case NODE_BOOL_LIT:
        return bn->kind == NODE_BIND_STMT ? mk_type(cx->env->arena, TY_BOOL) : NULL;
    case NODE_UNARY_EXPR:
        if (bn->kind == NODE_BIND_STMT && initN->op == TK_MINUS && initN->child_count == 1 && initN->children[0]
            && initN->children[0]->kind == NODE_INT_LIT)
            return mk_type(cx->env->arena, TY_I64);
        if (bn->kind == NODE_BIND_STMT && initN->op == TK_MINUS && initN->child_count == 1 && initN->children[0]
            && initN->children[0]->kind == NODE_FLOAT_LIT)
            return mk_type(cx->env->arena, TY_F64);
        return is_narrow_int(initN->rtype) ? initN->rtype : NULL;   /* 127.632 */
    /* 124.0c: a local bound to a closure or a function reference holds a
     * function value of that signature (the emitter's indirect-call and
     * reference-counting paths read it off every use of the name). */
    case NODE_CLOSURE:
        return params_sig(cx, initN, 1);
    case NODE_FUNC_REF:
        return func_ref_sig(cx, initN);
    /* 127.180: `let x = mt scr {$ok:v v; ...}`, and since 127.327 any
     * `mt` whose value arms agree — see mt_bind_type. */
    case NODE_MATCH_STMT:
        return mt_bind_type(cx, initN);
    /* 127.326: `let d=if(c){m}el{m2}` — see if_expr_bind_type. */
    case NODE_IF_STMT:
        return if_expr_bind_type(cx, initN);
    /*
     * 127.114 (landed 2026-09-22) — NODE_MAP_LIT is now in the case above.
     *
     * It was held out here from 127.106 until the coercion question it
     * depends on was settled, and that history is worth keeping: typing the
     * binding is not a no-op, because it makes `m.len` a u64 and a
     * bool-valued `m.get` a bool at call sites that were previously
     * TY_UNKNOWN — which rejected test_127_8 and test_127_27, both correct
     * programs.  The owner's u64/bool -> i64 widening rule (int_widens_to,
     * above) is what makes those two legal again, so the case could land.
     * Both tests are green and C028 covers the whole rule.
     *
     * What this switched on, all of it dead code for `let m=@(…)` until now:
     * 127.12's `.len`/`.keys` properties, 127.106's E4035 unknown-property
     * diagnostic at --check, and the map-key type check NODE_INDEX_EXPR has
     * carried since 113.B.12.
     *
     * STILL MISSING after 127.129/127.152, and measured rather than guessed
     * (same AST scan as above): INT_LIT 239 sites, BINARY_EXPR 111,
     * MATCH_STMT 110, STR_LIT 93, FLOAT_LIT 29, BOOL_LIT 18, IF_STMT 10,
     * CLOSURE 5, UNARY_EXPR 4, PROPAGATE_EXPR 3.  STR_LIT has since landed
     * (127.157, above), and IF_STMT too (127.326, if_expr_bind_type;
     * the IR of 3852 tree sources was unchanged).  The rest are a larger
     * blast radius than the
     * container cases and are held out deliberately, not overlooked.
     */
    default:
        return NULL;
    }
}

/*
 * ── 127.570: reading a task handle, `h()` (ADR-0017 D1.4, D4.2) ──────────
 *
 * handle_callee_type -- the handle type `sc():T` of a call's callee when the
 * call reads a task handle, or NULL.  Two callee shapes can hold a handle:
 *
 *   * a name bound to one: `let h=sc w(x); h()`, an annotated
 *     `let h:sc():i64=..`, a copy `let g=h`, an element `let g=hs.get(0)`;
 *   * an element read in place: `hs.get(i)()` (the `.get` spelling is a
 *     NODE_INDEX_EXPR), or `m.getor(k;h)()`.
 *
 * Only answered when the program holds an `sc` form (cx->has_sc), so every
 * other call is judged exactly as before.  An INDEX_EXPR callee is inferred
 * to learn its type; when it is not a handle its rtype is put back, because
 * the emitter keys an indirect call on that node and nothing here may change
 * what it reads for a program that is not about handles.
 */
static Type *handle_callee_type(Ctx *cx, const Node *callee) {
    if (!cx->has_sc || !callee) return NULL;
    if (callee->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, callee);
        if (!b) return NULL;
        if (b->kind == NODE_PARAM) {
            const Node *tn = b->child_count > 1 ? b->children[1] : NULL;
            Type *t = tn && tn->kind == NODE_SC_TYPE ? resolve_type(cx, tn) : NULL;
            return t && t->kind == TY_TASK ? t : NULL;
        }
        /* An `mt` arm binding: `mt m.get(k){$ok:h h(); ..}` on a map of
         * handles (a map lookup is fallible, 127.244). */
        if (b->kind == NODE_MATCH_ARM) {
            const Node *ms = parent_of(cx->root, b);
            const Node *scr = ms && ms->kind == NODE_MATCH_STMT && ms->child_count > 0
                            ? ms->children[0] : NULL;
            char pat[16] = {0};
            if (b->child_count > 0 && b->children[0]) TOKSTR(pat, cx->src, b->children[0]);
            if (!scr || strcmp(pat[0] == '$' ? pat + 1 : pat, "ok") != 0) return NULL;
            if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
            Type *saved = scr->rtype;
            cx->bind_infer_depth++;
            Type *t = infer(cx, scr);
            cx->bind_infer_depth--;
            ((Node *)scr)->rtype = saved;
            if (t && t->kind == TY_ERROR_TYPE && t->elem && t->elem->kind == TY_TASK) return t->elem;
            return NULL;
        }
        if (b->kind != NODE_BIND_STMT && b->kind != NODE_MUT_BIND_STMT) return NULL;
        if (b->child_count > 2 && b->children[1]) {
            Type *t = resolve_type(cx, b->children[1]);
            return t && t->kind == TY_TASK ? t : NULL;
        }
        const Node *init = b->child_count > 1 ? b->children[1] : NULL;
        /* 127.571: also a handle chosen by an `mt` or `if` expression, or
         * answered by a collection's method (`m.getor(k;h)`); the call used
         * to go unrecognised and fail in clang (undefined @h). */
        if (!init || (init->kind != NODE_SC_TASK_EXPR && init->kind != NODE_INDEX_EXPR
                      && init->kind != NODE_IDENT && init->kind != NODE_MATCH_STMT
                      && init->kind != NODE_IF_STMT && init->kind != NODE_CALL_EXPR)) return NULL;
        if (cx->bind_infer_depth >= MAX_BIND_INFER_DEPTH) return NULL;
        cx->bind_infer_depth++;
        Type *t = bind_init_type(cx, b);
        cx->bind_infer_depth--;
        return t && t->kind == TY_TASK ? t : NULL;
    }
    if (callee->kind == NODE_INDEX_EXPR || callee->kind == NODE_CALL_EXPR) {
        Type *saved = callee->rtype;
        Type *t = infer(cx, callee);
        if (t && t->kind == TY_TASK) return t;
        /* `m.get(k)()` on a map of handles calls the lookup's union: the
         * lookup has to be unwrapped first (E4031, the 127.323 rule). */
        if (t && t->kind == TY_ERROR_TYPE && t->elem && t->elem->kind == TY_TASK)
            (void)union_value_use(cx, callee, t, NULL, "reading a task handle with ()");
        ((Node *)callee)->rtype = saved;
        return NULL;
    }
    return NULL;
}

/*
 * handle_value_use (127.570, semantics.md 7.1.4) -- a task handle read as a
 * value: an operand of an arithmetic or comparison operator, of unary `-` or
 * `!`, of `as`, or in a string interpolation.  A handle has no value but its
 * result, so each is E4031, no `fix` (the read `h()` is the likely repair, but
 * the operand may as well be meant as another binding).  Returns 1 when `t` is
 * a handle (reported once per node).
 */
static int handle_value_use(Ctx *cx, const Node *at, const Type *t, const char *where) {
    if (!t || t->kind != TY_TASK || !at) return 0;
    if (!tc_first_report(cx, at) || !tc_can_emit(cx)) return 1;
    char msg[512], got[200];
    snprintf(got, sizeof got, "%s", type_name(t));
    snprintf(msg, sizeof msg,
             "type mismatch: %s reads a task handle '%s' as a value; a handle "
             "has no value but its result: read it by calling it, h()",
             where, got);
    diag_emit(DIAG_ERROR, E4031, at->start, at->line, at->col, msg,
              "expected", "a value (read the handle with h())", "got", got,
              (const char *)NULL);
    return 1;
}

/* ── 127.14: stdlib parameters declared `str` ───────────────────────────
 *
 * `io.println(x.len)` / `io.println(s.contains(..))` passed a non-str value
 * straight through to glue that dereferences it as a string handle: a clean
 * `--check` followed by a segfault at runtime (the "check-blind" class).
 *
 * std.io ships native glue and no .tki, so the checker has no signature source
 * for it. The str-typed parameters of the print family are declared here and
 * enforced at the call site against the argument types the checker already
 * computed. `str_params` is a bitmask of 0-based argument positions that must
 * be `str`; an argument the checker cannot type (TY_UNKNOWN) is left alone.
 *
 * `ret` is the declared return type, used only to type an argument that is
 * itself one of these calls — `io.println(s.contains(a;b))` is the second
 * shape 127.14 reports. It is deliberately NOT returned from NODE_CALL_EXPR,
 * so stdlib return types do not leak into general inference here.
 */
typedef struct {
    const char *module;
    const char *fn;
    unsigned    str_params;   /* bitmask of 0-based args declared `str` */
    TypeKind    ret;          /* declared return type (TY_UNKNOWN = not modelled) */
} StdStrSig;

static const StdStrSig s_std_str_sigs[] = {
    /* std.io ships native glue and no .tki — declared here. */
    { "std.io",  "print",      0x1u, TY_UNKNOWN },
    { "std.io",  "println",    0x1u, TY_UNKNOWN },
    { "std.io",  "eprint",     0x1u, TY_UNKNOWN },
    { "std.io",  "eprintln",   0x1u, TY_UNKNOWN },
    /* std.str predicates (stdlib/str.tki: params ["str","str"] → bool). */
    { "std.str", "contains",   0x3u, TY_BOOL },
    { "std.str", "eq",         0x3u, TY_BOOL },
    { "std.str", "gt",         0x3u, TY_BOOL },
    { "std.str", "lt",         0x3u, TY_BOOL },
    { "std.str", "ge",         0x3u, TY_BOOL },
    { "std.str", "le",         0x3u, TY_BOOL },
    { "std.str", "startswith", 0x3u, TY_BOOL },
    { "std.str", "endswith",   0x3u, TY_BOOL },
    { NULL,      NULL,         0u,   TY_UNKNOWN }
};

/*
 * import_module_path — the dotted module path an import alias names
 * (`io` → "std.io"), or NULL when the identifier is not an import alias.
 *
 * Name resolution registers aliases with def_node == NULL, so the NODE_IMPORT
 * is found by scanning the program root instead.
 */
static const char *import_module_path(Ctx *cx, const char *alias,
                                      char *buf, size_t bufsz) {
    if (!cx->root || !alias) return NULL;
    for (int i = 0; i < cx->root->child_count; i++) {
        const Node *imp = cx->root->children[i];
        if (!imp || imp->kind != NODE_IMPORT || imp->child_count < 2) continue;
        const Node *an = imp->children[0];
        const Node *pn = imp->children[1];
        if (!an || !pn || pn->kind != NODE_MODULE_PATH) continue;
        char ab[128]; TOKSTR(ab, cx->src, an);
        if (strcmp(ab, alias) != 0) continue;
        size_t used = 0; buf[0] = '\0';
        for (int j = 0; j < pn->child_count; j++) {
            const Node *seg = pn->children[j];
            if (!seg) continue;
            char sb[128]; TOKSTR(sb, cx->src, seg);
            size_t need = strlen(sb) + (used ? 1u : 0u);
            if (used + need + 1 >= bufsz) return NULL;
            if (used) buf[used++] = '.';
            memcpy(buf + used, sb, strlen(sb));
            used += strlen(sb);
            buf[used] = '\0';
        }
        return used ? buf : NULL;
    }
    return NULL;
}

/*
 * std_sig_for — the modelled signature of a `alias.method(...)` call, or NULL.
 */
static const StdStrSig *std_sig_for(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 1) return NULL;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2) return NULL;
    if (!callee->children[0] || callee->children[0]->kind != NODE_IDENT) return NULL;
    if (!callee->children[1]) return NULL;

    char alias[128]; TOKSTR(alias, cx->src, callee->children[0]);
    char method[128]; TOKSTR(method, cx->src, callee->children[1]);
    char mbuf[256];
    if (alias_shadowed(cx, callee->children[0])) return NULL;   /* 127.214 */
    const char *mpath = import_module_path(cx, alias, mbuf, sizeof mbuf);
    if (!mpath) return NULL;

    for (int i = 0; s_std_str_sigs[i].module; i++)
        if (strcmp(s_std_str_sigs[i].module, mpath) == 0 &&
            strcmp(s_std_str_sigs[i].fn, method) == 0)
            return &s_std_str_sigs[i];
    return NULL;
}

/*
 * check_std_str_args — enforce the str-typed stdlib parameters above.
 *
 * Called for a `alias.method(...)` call the checker could not resolve to a
 * user function. Argument types are read from the rtype the caller's infer()
 * pass has already stored, so no diagnostic is emitted twice; an argument that
 * is itself a modelled stdlib call is typed from its `ret`.
 */
static Type *std_scalar_ret_any(Ctx *cx, const Node *call);   /* 138.3 */
static void check_std_str_args(Ctx *cx, const Node *call) {
    const StdStrSig *sig = std_sig_for(cx, call);
    if (!sig) return;
    unsigned mask = sig->str_params;
    {
        for (int a = 1; a < call->child_count; a++) {
            if (!(mask & (1u << (a - 1)))) continue;
            const Node *arg = call->children[a];
            if (!arg) continue;
            Type *at = arg->rtype;
            if ((!at || at->kind == TY_UNKNOWN) && arg->kind == NODE_CALL_EXPR) {
                const StdStrSig *asig = std_sig_for(cx, arg);
                if (asig && asig->ret != TY_UNKNOWN)
                    at = mk_type(cx->env->arena, asig->ret);
            }
            /* 138.3 (LH): any scalar a typed record declares, width types
             * included -- `io.println(str.len("abc"))` passed a u64 to the
             * print glue, which read it as a string and segfaulted.  The
             * general return adoption leaves u64 out (it carries no
             * representation, and adopting it everywhere was noise); here
             * the question is only "is it a str", which a u64 answers. */
            if ((!at || at->kind == TY_UNKNOWN) && arg->kind == NODE_CALL_EXPR)
                at = std_scalar_ret_any(cx, arg);
            /* `.len` is the universal length property (arrays, maps, strings
             * all answer u64), so it is never a str — even on a receiver the
             * checker could not type. Applied here only: typing every `.len`
             * globally would surface a corpus-wide u64-vs-i64 migration that
             * is not this story. A struct may declare a field named `len`,
             * which NODE_FIELD_EXPR resolves properly. */
            if ((!at || at->kind == TY_UNKNOWN) &&
                arg->kind == NODE_FIELD_EXPR && arg->child_count > 1 &&
                arg->children[0] && arg->children[1]) {
                char fnm[128]; TOKSTR(fnm, cx->src, arg->children[1]);
                Type *bt = arg->children[0]->rtype;
                if (strcmp(fnm, "len") == 0 && (!bt || bt->kind != TY_STRUCT))
                    at = mk_type(cx->env->arena, TY_U64);
            }
            if (!at || at->kind == TY_UNKNOWN || at->kind == TY_STR) continue;
            if (!tc_can_emit(cx)) return;
            /* 127.201's representation check runs after this one over the
             * same argument; marking it reported keeps one E4031 per arg. */
            if (!tc_first_report(cx, arg)) continue;
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "type mismatch: expected 'str', got '%s'", type_name(at));
            /* AGENTS §6 — a `fix` only where the rewrite is deterministic.
             * Wrapping a *scalar* in an interpolation always yields a str;
             * wrapping a composite would just trip E4032 instead, so no fix
             * is offered there. */
            int scalar = (at->kind == TY_I64 || at->kind == TY_U64 ||
                          at->kind == TY_F64 || at->kind == TY_BOOL ||
                          at->kind == TY_I8  || at->kind == TY_I16 ||
                          at->kind == TY_I32 || at->kind == TY_U8  ||
                          at->kind == TY_U16);
            if (scalar)
                diag_emit(DIAG_ERROR, E4031, arg->start, arg->line, arg->col, msg,
                          "expected", "str", "got", type_name(at),
                          "fix", "wrap the argument in a string interpolation",
                          (const char *)NULL);
            else
                diag_emit(DIAG_ERROR, E4031, arg->start, arg->line, arg->col, msg,
                          "expected", "str", "got", type_name(at),
                          (const char *)NULL);
        }
    }
}

/* ── 136.1: check a call against the interface that declares it ────────
 *
 * Nothing used to compare `alias.member(...)` with anything at all.  A call
 * that disagreed on arity type-checked clean, reached codegen, and linked
 * against whatever symbol happened to exist — arguments landed in the wrong
 * places and the program **corrupted silently** rather than failing.  A member
 * nothing provides fell through to the generic `tk_<mod>_<method>_w` symbol
 * name and surfaced as an E9003 link failure naming a mangled symbol, instead
 * of a diagnostic naming the function and the line (the 127.77 shape).
 *
 * There are two declarations of a stdlib function and they do not agree.  The
 * `.tki` is the published interface; g_stdlib_decls (llvm.c, plus the
 * generated stdlib_decls_gen.h) is what the native side actually provides.
 * Epic 136 exists because nine functions on the bindings surface have one
 * arity in the interface and another in the implementation, and toke's own
 * hand-written stdlib interfaces have drifted the same way (`math.max` is
 * declared to take one argument and implemented to take two; `db.close` is
 * declared to take none and implemented to take one).  So the check is
 * grounded on the ABI wherever the ABI is known, because the ABI is what
 * decides whether a call corrupts, and falls back to the interface only where
 * the compiler has no symbol to consult:
 *
 *   1. the glue symbol's declared arity, when the compiler knows the symbol;
 *   2. otherwise the `.tki` parameter list, for a *generated* interface —
 *      ir.c writes one record per top-level `f=`, so its export list is
 *      derived from the module source and is complete by construction;
 *   3. a member declared by neither → E4027.
 *
 * What is deliberately NOT checked, because this runs against every call in
 * every program and a check that fires wrongly is worse than one that is
 * incomplete — the same boundary 127.66 drew for sum types and error unions:
 *
 *   * A `std.*` member the hand-written `.tki` does not declare but the glue
 *     does provide (`str.equals`, `str.format`, `test.eq`, `json.getobj`,
 *     `file.tempdir` — 46 distinct members across the four codebases swept
 *     for this story).  Those calls work; the interface is the incomplete
 *     side.  Enforcing the interface there would reject hundreds of correct
 *     programs, so the gap is reported as a finding rather than diagnosed.
 *   * Parameter *types*.  A `.tki` spells them as toke source text
 *     (`@(f32)`, `?(TlsConn)`, `fn($discovered):void`, `[byte]`), a grammar
 *     resolve_type() does not consume; the glue table spells every one of
 *     them `i64`, which carries no information at all; and the checker leaves
 *     most arguments to an unresolved call TY_UNKNOWN, so the comparison
 *     would be made against a poison type.  The str-typed stdlib parameters
 *     that *are* modelled keep being enforced by check_std_str_args() above.
 *   * Return types — 127.66 owns those and left scalars, collections and
 *     error unions alone on purpose.
 *   * Sub-namespace calls (`row.str(...)`, `df.head(...)`, `tpl.render(...)`).
 *     Those prefixes are registered as aliases by the .tki scan but are not
 *     `I=` aliases, so import_module_path() does not resolve them and the
 *     call is skipped.  Their declarations are recorded under the *import*
 *     alias, so widening this later is a lookup change, not a data change.
 *   * Any USER alias whose interface recorded no function exports at all: a
 *     missing or export-less `.tki` is an absence of knowledge about the
 *     interface.  127.61 narrowed this: it is not an absence of knowledge
 *     about the *runtime*, and the std modules that shipped no `.tki` when
 *     it landed (std.io, std.array, std.collections, std.soap, std.xml;
 *     each has a generated one since 137.12) needed the branches grounded
 *     on the glue table, which now run for any alias without exports.
 *
 * Two exemptions 136.1 recorded here were removed by 127.61, both of them
 * defaults standing in for facts that turned out to be establishable:
 *
 *   * "A `std.*` member with no glue symbol under either spelling this file
 *     tries" was exempt because resolve_stdlib_call carries roughly two
 *     hundred special-case mappings and "I could not find a symbol" was not
 *     evidence that none exists.  But this file no longer guesses the
 *     spelling — it asks stdlib_symbol_for(), which IS the emitter's mapping
 *     — and every `_w` wrapper defined in the glue sources is now known to be
 *     in g_stdlib_decls (a check_tki gate holds that invariant).  So an
 *     undeclared arity for the emitter's own symbol is evidence of absence.
 *   * The zero-argument dummy-parameter convention was exempt for every
 *     one-parameter symbol.  The symbols that actually ignore their parameter
 *     are now generated from the glue sources into stdlib_dummyarg_gen.h.
 * ──────────────────────────────────────────────────────────────────────── */

/* 136.1: the compiler's record of the native side, and the same module.method
 * → symbol mapping codegen uses. Forward-declared rather than pulled in
 * through llvm.h, which would put the codegen header in the type checker's
 * include graph for two functions. */
int stdlib_glue_arity(const char *sym);
const char *stdlib_symbol_for(const char *mod, int is_std, const char *method);

/*
 * tki_glue_arity_for — the implementation arity of `<mpath>.<member>`, or -1
 * when the compiler knows no symbol for it.
 *
 * Asks llvm.c for the symbol the call will actually lower to, then reads that
 * symbol's declared arity out of the same table the emitter declares it from,
 * so "unknown" here means exactly what it means at codegen.
 */
static int tki_glue_arity_for(const char *mpath, const char *member,
                              const char **out_sym) {
    if (out_sym) *out_sym = NULL;
    if (!mpath || strncmp(mpath, "std.", 4) != 0) return -1;
    const char *sym = stdlib_symbol_for(mpath, 1, member);
    if (!sym) return -1;
    if (out_sym) *out_sym = sym;
    return stdlib_glue_arity(sym);
}

/*
 * tki_member_sig — render a declaration the way the source writes it, so the
 * diagnostic names both signatures instead of two bare counts.
 */
static void tki_member_sig(const ImportedFunc *f, const char *alias,
                           const char *member, char *out, size_t outsz) {
    int n = snprintf(out, outsz, "%s.%s(", alias, member);
    if (n < 0) { out[0] = '\0'; return; }
    size_t used = (size_t)n < outsz ? (size_t)n : outsz - 1;
    for (int i = 0; i < f->param_count && used + 2 < outsz; i++) {
        const char *pt = f->param_types[i] ? f->param_types[i] : "?";
        n = snprintf(out + used, outsz - used, "%s%s", i ? "; " : "", pt);
        if (n < 0) break;
        used += (size_t)n < outsz - used ? (size_t)n : outsz - used - 1;
    }
    if (used + 2 < outsz) { out[used++] = ')'; out[used] = '\0'; }
}

/* 138.51: E4026 carries no `fix` -- which side is wrong (the call, or an
 * interface that disagrees with its implementation) is not decidable at the
 * call site -- so the advice that used to be the `fix` ends the message. */
#define E4026_ADVICE "match the call to the declaration, or reconcile the " \
                     "interface with the implementation if they disagree"

static void tki_arity_error(const Node *call, const char *what,
                            const char *mpath, const char *member,
                            const char *decl, int expected, int actual) {
    char msg[512], exp_str[16], got_str[16];
    snprintf(exp_str, sizeof exp_str, "%d", expected);
    snprintf(got_str, sizeof got_str, "%d", actual);
    if (decl && decl[0])
        snprintf(msg, sizeof msg,
                 "wrong number of arguments for '%s.%s': the %s declares "
                 "%s — %d argument%s, the call passes %d; " E4026_ADVICE,
                 mpath, member, what, decl, expected,
                 expected == 1 ? "" : "s", actual);
    else
        snprintf(msg, sizeof msg,
                 "wrong number of arguments for '%s.%s': the %s takes %d "
                 "argument%s, the call passes %d; " E4026_ADVICE,
                 mpath, member, what, expected,
                 expected == 1 ? "" : "s", actual);
    /* AGENTS.md §6 — no `fix` (138.51): the interface and the implementation
     * may be the two things that disagree (Epic 136), so no one edit is right
     * in every case; the advice is in the message. */
    diag_emit(DIAG_ERROR, E4026, call->start, call->line, call->col, msg,
              "expected", exp_str, "got", got_str,
              (const char *)NULL);
}

/*
 * tki_closest_member — 127.122.  The "did you mean" candidate for an E4027,
 * or NULL when there is not a good enough one.  In the message since 127.707.
 *
 * E4027 already names the module, the member and the symbol the call would
 * have linked against, but its `fix` was the generic "check the module's
 * interface for the correct member name" even when the answer was one
 * transposition away: `str.concta` is edit distance 2 from `concat`, a real
 * export of an imported module, and the compiler had the export list in hand.
 *
 * The guards are the point, because AGENTS.md §3.1 forbids a `fix` that is a
 * guess and 131.78 is the case study of an "obvious" suggestion that was
 * wrong:
 *
 *   - the candidate must be a REAL recorded export of THIS alias, never a
 *     name invented from the spelling;
 *   - distance ≤ 2, so a member sharing a prefix with an unrelated one does
 *     not attract a suggestion;
 *   - the best candidate must be STRICTLY better than every other. Two
 *     exports at the same distance means the compiler does not know which was
 *     meant, and the generic text is then the honest answer;
 *   - names shorter than 4 characters are not scored: at length 3 a distance
 *     of 2 relates almost any pair;
 *   - an export the interface marks `"internal": true` is never a candidate
 *     (127.220 item 7): it exists for the glue, not for toke source.
 *
 * When no candidate clears all five, the message names none. It reuses E3011's edit-distance
 * routine (tk_edit_distance, names.c) rather than adding a second one.
 */
/* Defined below, next to the receiver-call checks that share it. 127.135 asks
 * it the same question they do: is this identifier a VALUE at all? */
static int recv_ident_is_bound(Ctx *cx, const Node *id, const char *name);

static const char *tki_closest_member(const NameEnv *env, const char *alias,
                                      const char *member) {
    if (!env || !alias || !member) return NULL;
    size_t mlen = strlen(member);
    if (mlen < 4) return NULL;
    const char *best = NULL;
    int best_d = 3;          /* accept 1 and 2; 3 is already too loose */
    int best_ties = 0;
    for (int i = 0; i < env->ifunc_count; i++) {
        const ImportedFunc *f = &env->ifuncs[i];
        if (!f->alias || !f->member) continue;
        if (strcmp(f->alias, alias) != 0) continue;
        if (strlen(f->member) < 4) continue;
        if (strcmp(f->member, member) == 0) continue;   /* not a miss */
        /* 127.220 item 7: an `"internal": true` export is a glue helper
         * (`array.arrayappend`), not something to steer an author to. */
        if (f->internal) continue;
        int d = tk_edit_distance(member, f->member);
        if (d < best_d) { best_d = d; best = f->member; best_ties = 1; }
        else if (d == best_d && best) best_ties++;
    }
    if (!best || best_ties != 1) return NULL;
    return best;
}

/* 127.707: a similar name is a guess, so E4027's message names it and `fix`
 * stays absent (AGENTS.md section 6, as 127.642 did for E3011). */
static void name_closest_member(Ctx *cx, const char *alias, const char *member,
                                char *msg, size_t sz) {
    const char *near = tki_closest_member(cx->env->names, alias, member);
    size_t ml = strlen(msg);
    if (near) snprintf(msg + ml, sz - ml, "; the closest one is '%s.%s'", alias, near);
}

/* 127.224 item 4 (127.218's remainder) — the glue symbols of quarantined
 * interface exports that no stdlib C source names, generated from
 * scripts/check_tki_skiplist.txt by scripts/gen_tki_quarantine_h.py (see its
 * header for why the skiplist alone is not taken as proof). */
typedef struct { const char *sym, *module, *member; } QuarantinedExport;
static const QuarantinedExport s_quarantined[] = {
#include "stdlib_quarantine_gen.h"
    { NULL, NULL, NULL }
};
static const QuarantinedExport *quarantined_export(const char *sym) {
    if (!sym) return NULL;
    for (int i = 0; s_quarantined[i].sym; i++)
        if (strcmp(s_quarantined[i].sym, sym) == 0) return &s_quarantined[i];
    return NULL;
}

/* 138.3: the std.http members that are ROUTE registration, `(path;handler)`
 * -- their .tki records are `"kind":"route"`.  Each has a client
 * counterpart named http.client<member>. */
static int http_route_member(const char *m) {
    return m && (!strcmp(m, "get") || !strcmp(m, "post") || !strcmp(m, "put")
              || !strcmp(m, "delete") || !strcmp(m, "patch"));
}

static void check_tki_call(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 1) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2)
        return;
    if (!callee->children[0] || callee->children[0]->kind != NODE_IDENT) return;
    if (!callee->children[1]) return;
    if (!cx->env || !cx->env->names) return;

    char alias[128];  TOKSTR(alias, cx->src, callee->children[0]);
    char member[128]; TOKSTR(member, cx->src, callee->children[1]);

    /* The base identifier must be an `I=` alias of *this* file. A module-scope
     * declaration of the same name (a function, type or const) means the
     * identifier is not the module, so the call is not ours to judge. */
    char mbuf[256];
    /* 127.214: a parameter or local in force named like the alias is a
     * receiver value, so the call is not a module call and not ours. */
    if (alias_shadowed(cx, callee->children[0])) return;
    const char *mpath = import_module_path(cx, alias, mbuf, sizeof mbuf);
    /* 127.135 — `str.concat("a";"b")` with `std.str` NOT imported.
     *
     * The filed row said name resolution gives nothing for an undefined
     * alias. That is false, and the correction inverts the row: `zzz.frob(x)`
     * already gets a correct E3011. The failing set is
     * the PRIMITIVE TYPE KEYWORDS — str, i64, u64, f64, bool, void — because
     * names.c seeds them as DECL_PREDEFINED, and 137.4's "a type name is not
     * a value" check keys on DECL_TYPE, so the keywords are exempt from it.
     *
     * The trigger is whether the member is REAL, which is why this was never
     * noticed:
     *
     *   str.nosuchmember(...)  -> clean E9004 "module 'std.str' is not
     *                             imported", right position, right fix;
     *   str.concat(...)        -> --check exit 0, --lint exit 0, then clang
     *                             fails with `use of undefined value '%str'`
     *                             in a temp .ll file the author never saw.
     *
     * So the one case with no diagnostic is the common, correct-looking
     * mistake: calling a REAL member of a module you forgot to import. A real
     * member is recognised by codegen's receiver dispatch and lowered against
     * the keyword as if it were a value; a fake one falls through to the
     * unresolved-call path, which does have a diagnostic.
     *
     * Worse on i64/f64/bool, where no std module of that name exists: a fake
     * member there emits an undefined C symbol NAMED AFTER IT at any arity,
     * so a colliding symbol in the runtime would link and be called with the
     * wrong signature.
     *
     * This is E4033's documented meaning — "a type name used where a value is
     * required" — reaching a spelling it did not cover, not a new rule. It is
     * checked here rather than in resolve_ident because only here is the AST
     * shape known to be `keyword.member(...)`: a bare `str` in a cast or an
     * annotation is a legitimate type position and must stay untouched. */
    if (!mpath) {
        static const char *prim[] = { "str", "i64", "u64", "f64", "bool",
                                      "void", NULL };
        /* A keyword can legitimately be a VALUE: names.c seeds the primitives
         * into module scope, and scope_insert REPLACES a seed rather than
         * rejecting it, so `let str="x"; str.len()` is a legal program with a
         * str receiver. Firing on that would reject correct code to diagnose
         * incorrect code, which is the 136.36 mistake (AGENTS.md §2). Ask the
         * same question the receiver-call checks ask before saying anything. */
        if (recv_ident_is_bound(cx, callee->children[0], alias)) return;
        for (int i = 0; prim[i]; i++) {
            if (strcmp(alias, prim[i]) != 0) continue;
            if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
            char msg[384];
            /* Of the primitive keywords only `str` names a std module, so it
             * is the only one where a missing import is a deterministic
             * repair. For the others there is nothing to import and no
             * deterministic fix, so the field stays absent (§3.1). */
            if (strcmp(alias, "str") == 0) {
                snprintf(msg, sizeof msg,
                         "'str' here is the primitive type keyword, not a "
                         "module alias: 'std.str' is not imported, so "
                         "'str.%s(...)' is a member call on a type name",
                         member);
                diag_emit(DIAG_ERROR, E4033, call->start, call->line,
                          call->col, msg,
                          "expected", "an imported module alias or a value",
                          "got", alias,
                          "fix", "add i=str:std.str; to imports",
                          (const char *)NULL);
            } else {
                snprintf(msg, sizeof msg,
                         "'%s' is a type name, not a value: '%s.%s(...)' is a "
                         "member call on a type, and no module is imported "
                         "under that alias",
                         alias, alias, member);
                diag_emit(DIAG_ERROR, E4033, call->start, call->line,
                          call->col, msg,
                          "expected", "an imported module alias or a value",
                          "got", alias,
                          (const char *)NULL);
            }
            return;
        }
        return;
    }
    {
        Decl *d = tc_lookup(cx->env->names->module_scope, alias,
                            (int)strlen(alias));
        /* 136.63 — a colliding TYPE does not disqualify the alias.
         *
         * This guard exists so that a module-scope FUNCTION, CONST or binding
         * named like the alias means the identifier is not the module, and
         * the call is not ours to judge. A TYPE is different: toke has no
         * value of a type's name (E4033 / C024 — "a type name used where a
         * value is required"), so `alias.member(...)` in call position cannot
         * be a reference to the type and must be the import.
         *
         * Treating a type as a shadow silently disabled the whole E4027
         * member check for any module that exports a type named like its own
         * alias — which is the most natural alias a user would pick. Nine std
         * modules were swept and exactly one escaped: `i=canvas:std.canvas;`
         * plus `canvas.nosuchmemberatall(c)` passed `--check` and died at the
         * linker, while the identical program aliased `cv` got a correct
         * E4027. std.canvas exports a type named `canvas`, and that was the
         * entire reason. Same family as 127.62 / 127.77: a check that exists
         * and is correct, bypassed by a path that reaches the linker.
         *
         * C035's link canary uses the alias `cv` deliberately and so does not
         * depend on this hole.
         *
         * Stated as an allowlist of kinds that DO shadow, because the two
         * spellings of "a type" are not adjacent: a type declared in this
         * file is DECL_TYPE, while a type an IMPORT brought in is registered
         * by seed_predefined as DECL_PREDEFINED (names.c, "Register type name
         * as predefined so $typename is valid") — and the imported spelling
         * is the one std.canvas produces. Both scope entries exist for
         * `canvas`; scope insertion prepends, so the type is found before the
         * alias and an exclusion list keyed on DECL_TYPE alone still missed
         * it. Only a value can shadow a module alias. */
        if (d && (d->kind == DECL_FUNC || d->kind == DECL_CONST ||
                  d->kind == DECL_LET  || d->kind == DECL_MUT   ||
                  d->kind == DECL_PARAM)) return;
    }
    int is_std = (strncmp(mpath, "std.", 4) == 0);
    int actual = call->child_count - 1;

    /* 1. The implementation, where the compiler knows it. This is the arity
     *    that decides whether the call corrupts.
     *
     *    127.61: this branch consults nothing but the glue table, so it runs
     *    BEFORE the interface-presence gate below. 136.1 put the gate first,
     *    which meant a std.* module with no hand-written `.tki` at all was
     *    exempt from the one check that does not need one — `std.io` has no
     *    interface file, so `io.println()` and `io.println(a;b)` were never
     *    looked at even though tk_io_println_w's arity is known exactly. */
    const char *sym = NULL;
    int abi = tki_glue_arity_for(mpath, member, &sym);
    if (abi >= 0) {
        /* 127.220 item 6: no zero-argument exemption.  136.1 exempted
         * `actual == 0 && abi == 1` for every one-parameter symbol; 127.61
         * narrowed it to the symbols whose glue body never reads its
         * parameter (stdlib_dummyarg_gen.h).  136.14 then rewrote every
         * genuinely zero-argument wrapper to take `(void)`, which left that
         * list holding only STUBS of real one-parameter functions --
         * `tk_infer_load_w(int64_t model_path)`, `tk_mdns_stopbrowse_w(
         * int64_t handle)`, `tk_mlx_load_w`, ... -- whose parameter is
         * ignored only because the stub is unimplemented.  `m.load()` and
         * `d.stopbrowse()` passed --check on that exemption; they are calls
         * with the argument missing, and are now E4026 like any other. */
        if (actual != abi && is_std && strcmp(mpath, "std.http") == 0
            && http_route_member(member) && abi == 2) {
            /* 138.3 (b), loke T-10: `http.post(c;"/p";body;type)` read
             * "takes 2 arguments" with nothing to say that http.post is a
             * ROUTE REGISTRATION (path; handler), not a client call, nor
             * where the client call is. */
            if (!tc_can_emit(cx)) return;
            char msg[512], got_str[16], client[64];
            snprintf(got_str, sizeof got_str, "%d", actual);
            if (strcmp(member, "patch") == 0)
                snprintf(client, sizeof client, "std.http has no client PATCH");
            else
                snprintf(client, sizeof client, "the client call is http.client%s",
                         member);
            snprintf(msg, sizeof msg,
                     "wrong number of arguments for 'std.http.%s': http.%s is "
                     "route registration (path; handler), which takes 2 "
                     "arguments, and the call passes %d -- it does not send a "
                     "request; %s", member, member, actual, client);
            /* No `fix`: whether a route or a request was meant is the
             * program's call. */
            diag_emit(DIAG_ERROR, E4026, call->start, call->line, call->col, msg,
                      "expected", "2", "got", got_str,
                      (const char *)NULL);
            return;
        }
        if (actual != abi && tc_can_emit(cx))
            tki_arity_error(call, "implementation", mpath, member,
                            NULL, abi, actual);
        return;
    }

    /* 1b. 127.224: an export the interface declares and the runtime does not
     *     implement — quarantined, and its symbol named by no C source.  The
     *     build already stops at ld (127.218 reports it there, located); saying
     *     so at --check puts the same diagnostic where the repair loop looks.
     *     This is not the "blame the consumer" case branch 2 declines below:
     *     the message names the stdlib as the missing side.  No `fix` —
     *     nothing the caller can change supplies the implementation. */
    {
        const QuarantinedExport *q = is_std ? quarantined_export(sym) : NULL;
        if (q && strcmp(q->module, mpath) == 0) {
            if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
            const char *mod = mpath + 4;
            char msg[640];
            snprintf(msg, sizeof msg,
                     "'%s.%s' has no implementation: %s declares it in %s.tki, "
                     "but no stdlib C source defines its glue symbol '%s', so "
                     "the program cannot link (quarantined interface exports "
                     "are listed in docs/reference/tki-quarantine.md)",
                     alias, member, mpath, mod, sym);
            /* At the alias, as the link-time report (127.218) places it. */
            const Node *at = callee->children[0];
            diag_emit(DIAG_ERROR, E4027, at->start, at->line, at->col, msg,
                      "got", member, (const char *)NULL);
            return;
        }
    }

    /* An alias with no recorded exports is an absence of knowledge for the
     * INTERFACE, not for the runtime — so it does not disqualify branch 2,
     * which asks only whether the runtime declares the member.  When 127.61
     * landed, std modules shipped with no `.tki` at all (std.io, std.array,
     * std.collections, std.soap, std.xml -- generated since 137.12), and
     * gating branch 2 on the interface left every member name on them
     * unchecked: `io.printline("x")` passed
     * `--check` and failed at link with an undefined `tk_io_printline_w`,
     * which is the 127.62 / 127.77 symptom exactly. */
    int have_iface = imported_alias_has_funcs(cx->env->names, alias);
    const ImportedFunc *f =
        have_iface ? imported_func_lookup(cx->env->names, alias, member) : NULL;

    /* 2. A std.* member that *neither* side declares is the 127.77 shape: the
     *    name is a mistake, codegen emits a call to it anyway, and the user
     *    gets an E9003 naming the mangled symbol. Name the member instead.
     *
     *    A member the INTERFACE publishes and the runtime does not implement
     *    is deliberately left alone. The consumer wrote exactly what the
     *    documentation told them to; the defect is in the stdlib, and
     *    blaming their call site puts it in the wrong place. That belongs in
     *    a stdlib-side gate (136.7 — eighteen documented functions have no
     *    symbol at all), and unlike an arity mismatch it already fails
     *    loudly at link rather than corrupting. It accounts for 52 of the
     *    call sites swept for this story, reported as a finding instead.
     *
     *    127.61: reaching here means branch 1 found no declared arity for
     *    `sym`, and `sym` is the emitter's own mapping — so the runtime does
     *    not declare this member under the name codegen will emit. Every `_w`
     *    wrapper defined in the glue sources is in g_stdlib_decls (a check_tki
     *    gate now holds that invariant, after five wrapped C signatures were
     *    found missing from the table), so "no declared arity" is evidence of
     *    absence here rather than merely absence of evidence. */
    if (is_std && sym && !f) {
        if (!tc_can_emit(cx)) return;
        char msg[640];
        snprintf(msg, sizeof msg,
                 "module '%s' has no member '%s': neither the interface "
                 "nor the runtime declares it (the call would link "
                 "against '%s')",
                 mpath, member, sym);
        /* diag.c records only "fix", "expected" and "got", so the member is
         * carried in "got" — that is the structured field a consumer greps. */
        name_closest_member(cx, alias, member, msg, sizeof msg);
        diag_emit(DIAG_ERROR, E4027, call->start, call->line, call->col, msg,
                  "got", member, (const char *)NULL);
        return;
    }

    /* 3. The interface, for a generated one. A hand-written std.* interface is
     *    a partial, drifted document (see the header comment) and is not
     *    enforced against calls beyond what the runtime already settled. */
    if (is_std) return;
    if (!have_iface) return;   /* a user module with no interface records */

    if (!f) {
        if (!tc_can_emit(cx)) return;
        char msg[512];
        snprintf(msg, sizeof msg,
                 "module '%s' has no exported member '%s'", mpath, member);
        name_closest_member(cx, alias, member, msg, sizeof msg);
        diag_emit(DIAG_ERROR, E4027, call->start, call->line, call->col, msg,
                  "got", member, (const char *)NULL);
        return;
    }
    if (!f->param_types) return;   /* record states no parameter list */
    if (actual == f->param_count) return;
    if (!tc_can_emit(cx)) return;

    char decl[320]; tki_member_sig(f, alias, member, decl, sizeof decl);
    tki_arity_error(call, "interface", mpath, member, decl,
                    f->param_count, actual);
}

/* ── 138.3: std-module argument TYPES against the typed .tki ─────────────
 *
 * check_tki_call judges arity and the member's existence, 127.201 judges a
 * str/array REPRESENTATION clash read out of the glue -- and nothing
 * compared an argument's type with the type the interface declares.
 * `str.len(5)`, `str.len(true)`, `http.serveworkers(hc;2)` and
 * `http.serveon(8080;"127.0.0.1")` all passed --check.
 *
 * Judged only where both sides are facts:
 *   - a hand-written record: a `"gen":"abi"` record's `i64` parameters are
 *     ABI placeholders (127.165), never types;
 *   - the call's argument count equals the record's (arity is the other
 *     check's, and positions do not line up otherwise);
 *   - a parameter spelling the checker can read (a scalar, `[T]`, `[K:V]`,
 *     an imported record) -- `funcdecl`, `fn(..)`, `?(T)` are skipped;
 *   - an argument type the checker established (TY_UNKNOWN is not judged).
 * An integer literal narrows as everywhere else.  E4031, no `fix`.
 *
 * 138.3 (a): the ROUTE registrations http.get/post/put/delete/patch are
 * `"kind":"route"` records, `(str; funcdecl)`, which the .tki loader does
 * not record as functions -- so they are judged here from that shape: the
 * path must not be a non-str, and the handler must be a function
 * reference.  `http.get(client;path)` registered a GET route and never sent a
 * request (loke T-57, T-15); it is E4031 naming http.clientget. */
/* 138.3: the representation class of a type, for check_tki_arg_types:
 * 1 str, 2 integer or bool (an i64 slot), 3 float, 4 array, 5 map,
 * 6 record/struct; 0 = not judged (function, pointer, error union, ...). */
static int tki_arg_class(const Type *t) {
    if (!t) return 0;
    switch (t->kind) {
    case TY_STR: return 1;
    case TY_I64: case TY_U64: case TY_I8: case TY_I16: case TY_I32:
    case TY_U8: case TY_U16: case TY_U32: case TY_BOOL: return 2;
    case TY_F64: case TY_F32: return 3;
    case TY_ARRAY: return 4;
    case TY_MAP: return 5;
    case TY_STRUCT: return opaque_handle_type(t) ? 0 : 6;
    default: return 0;
    }
}

/* ── 138.9 (loke T-17): a json.parse result is never a JSON document ─────
 *
 * json.parse (tk_json_parse) reads a str, an integer, a bool or an array and
 * returns that value -- never a document.  The std.json members below read
 * their first argument as a decoded document (`Json *`, what json.dec and
 * json.decode return), so `let d=json.parse(src); json.getstr(d;"a")` read a
 * string pointer or an integer as a document: loke's repro printed
 * `parse a=[]` beside `decode a=[xyz]` and exited 0.  Owner decision
 * docs/owner-decisions-2026-10-01.md §2.9 (b): refuse it at compile time,
 * keeping json.parse's own API (C255).  A `"gen":"abi"` record's i64 says
 * nothing (check_tki_arg_types), so the value is traced instead: the
 * argument is a json.parse call, or a name an un-annotated `let` bound to
 * one (an annotated `let`, a `mut` or anything computed is not judged).
 * The list is the json_glue.c wrappers that cast their first parameter to
 * `Json *` (directly or through another wrapper); C707 recomputes it from
 * the glue so the two cannot drift.  E4031, no `fix`. */
static const char *const JSON_DOC_READERS[] = {
    "arr", "at", "bool", "entries", "f64", "get", "getarr", "getarray",
    "getbool", "getf32", "getfloat", "geti32", "geti64", "getint", "getobj",
    "getopt", "getregulations", "getstr", "getstring", "getval", "has",
    "haskey", "i64", "isnullkey", "keys", "len", "serialize", "set",
    "setbool", "setf64", "setint", "setval", "str", "tryarr", "trybool", "tryboolkey", "tryfloat",
    "tryfloatkey", "tryint", "tryintkey", "trystr", "trystrkey", "u64",
    "values", NULL
};

/* 1 when `n` is a call `<alias>.parse(..)` with <alias> importing std.json. */
static int is_json_parse_call(Ctx *cx, const Node *n) {
    if (!n || n->kind != NODE_CALL_EXPR || n->child_count < 1) return 0;
    const Node *callee = n->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1]) return 0;
    if (alias_shadowed(cx, callee->children[0])) return 0;
    char alias[128];  TOKSTR(alias, cx->src, callee->children[0]);
    char member[128]; TOKSTR(member, cx->src, callee->children[1]);
    if (strcmp(member, "parse") != 0) return 0;
    char mbuf[256];
    const char *mpath = import_module_path(cx, alias, mbuf, sizeof mbuf);
    return mpath && strcmp(mpath, "std.json") == 0;
}

/* The json.parse call `an` stands for: itself, or the initialiser of the
 * un-annotated immutable `let` an identifier names; NULL otherwise. */
static const Node *json_parse_origin(Ctx *cx, const Node *an) {
    if (!an) return NULL;
    if (is_json_parse_call(cx, an)) return an;
    if (an->kind != NODE_IDENT) return NULL;
    char nb[128]; TOKSTR(nb, cx->src, an);
    int nlen = (int)strlen(nb);
    const Node *bn = local_in_force(cx, nb, nlen, an);
    if (!bn && cx->env && cx->env->names) {
        Decl *d = tc_lookup(cx->env->names->module_scope, nb, nlen);
        if (d && d->def_node) bn = d->def_node;
    }
    if (!bn || bn->kind != NODE_BIND_STMT || bn->child_count != 2) return NULL;
    return is_json_parse_call(cx, bn->children[1]) ? bn->children[1] : NULL;
}

static void check_json_parse_as_doc(Ctx *cx, const Node *call, const char *alias,
                                    const char *member) {
    int reads = 0;
    for (int i = 0; JSON_DOC_READERS[i]; i++)
        if (strcmp(member, JSON_DOC_READERS[i]) == 0) { reads = 1; break; }
    if (!reads || call->child_count < 2) return;
    const Node *an = call->children[1];
    if (!json_parse_origin(cx, an)) return;
    if (!tc_first_report(cx, an) || !tc_can_emit(cx)) return;
    char msg[640];
    snprintf(msg, sizeof msg,
             "type mismatch: argument 1 of '%s.%s' is a JSON document (what "
             "json.dec or json.decode returns), but this value comes from "
             "json.parse, which returns a str, number, bool or array and "
             "never a document; decode the text with json.decode (or "
             "json.dec) to read fields from it", alias, member);
    diag_emit(DIAG_ERROR, E4031, an->start, an->line, an->col, msg,
              "expected", "a JSON document (json.decode)",
              "got", "a json.parse result", (const char *)NULL);
}

/* 127.402: the opaque std handle (a `.tki` record with no fields: strbuf,
 * vechandle, svgelem, securebuf, ...) that a value of type `t` is or holds --
 * itself, an array element at any depth, or a field of a plain record at any
 * depth -- or NULL.  A map and a sum are not looked into: what j.print / j.enc
 * do with those is 127.363's question, not this one's. */
static int reraise_err_shape(Ctx *cx, const char *nm);
static const Type *json_opaque_handle_in(Ctx *cx, const Type *t, int depth) {
    if (!t || depth > 16) return NULL;
    if (opaque_handle_type(t)) return t;
    if (t->kind == TY_ARRAY) return json_opaque_handle_in(cx, t->elem, depth + 1);
    if (t->kind == TY_STRUCT && t->field_count > 0 && t->field_types && t->name
        && reraise_err_shape(cx, t->name[0] == '$' ? t->name + 1 : t->name) == 1) {
        for (int i = 0; i < t->field_count; i++) {
            const Type *h = json_opaque_handle_in(cx, t->field_types[i], depth + 1);
            if (h) return h;
        }
    }
    return NULL;
}

/* 127.402: `j.print(v)` / `j.enc(v)` where v is, or holds, an opaque std
 * handle.  The handle's memory is the runtime's own (a C struct, not toke's
 * i64-slot layout), so it has no JSON representation and codegen's
 * descriptor path (llvm.c json_type_desc) refuses it -- but only at build
 * time, as an E9002 internal compiler error after --check had passed.  The
 * argument is reported here as the type mismatch it is: E4031, as for an
 * opaque handle passed where another kind is declared (138.21) and for
 * `j.encode(handle)`.  E9002 stays the codegen backstop.  No `fix`: which
 * value read from the handle was meant to be printed is not decidable. */
static void check_json_opaque_arg(Ctx *cx, const Node *call, const char *mpath,
                                  const char *alias, const char *member) {
    if (call->child_count != 2) return;
    const char *sym = stdlib_symbol_for(mpath, 1, member);
    if (!sym) return;
    int is_print = strcmp(sym, "tk_json_print") == 0;
    if (!is_print && strcmp(sym, "tk_json_enc_w") != 0) return;
    const Node *an = call->children[1];
    if (!an || !an->rtype) return;
    const Type *h = json_opaque_handle_in(cx, an->rtype, 0);
    if (!h) return;
    if (!tc_first_report(cx, an) || !tc_can_emit(cx)) return;
    char got[96], hn[96], msg[640];
    snprintf(got, sizeof got, "%s", type_name(an->rtype));
    snprintf(hn, sizeof hn, "%s", type_name(h));
    snprintf(msg, sizeof msg,
             "type mismatch: argument 1 of '%s.%s' %s '%s', an opaque std "
             "handle: its memory is the runtime's own and it has no JSON "
             "representation, so it cannot be %s; %s values read from the "
             "handle instead", alias, member,
             h == an->rtype ? "is a" : "holds a", hn,
             is_print ? "printed" : "encoded", is_print ? "print" : "encode");
    diag_emit(DIAG_ERROR, E4031, an->start, an->line, an->col, msg,
              "expected", "a value with a JSON representation",
              "got", got, (const char *)NULL);
}

/* 127.497 -- the element of an array argument against the element of the
 * array a std interface declares, by the representation class
 * check_tki_arg_types judges a scalar by (tki_arg_class): nested arrays are
 * followed down, an unknown element (an empty literal) or an opaque handle
 * is not judged, and an integer where a record is declared is a handle, as
 * at the top level.  1 when the classes differ. */
static int std_elem_clash(const Type *at, const Type *pt) {
    for (int d = 0; d < 8 && at && pt && at->kind == TY_ARRAY
                    && pt->kind == TY_ARRAY; d++) {
        at = at->elem; pt = pt->elem;
    }
    int ac = tki_arg_class(at), pc = tki_arg_class(pt);
    if (!ac || !pc || ac == pc) return 0;
    if (pc == 6 && ac == 2) return 0;
    return 1;
}
static Type *std_array_ret(Ctx *cx, const Node *n, int depth);   /* 127.314 */
/* 138.62: the std interface function a SUB-namespace call names -- the
 * export spelled "<prefix>.<member>" verbatim (std.db's "row.str") in an
 * interface imported from a std module -- with that module's path written
 * into buf; NULL when there is none.  names.c registers the prefix as an
 * import alias from the same exports (Story 7.6.1), and the emitter lowers
 * the call to tk_<prefix>_<member>_w. */
static const ImportedFunc *std_subnamespace_func(Ctx *cx, const char *prefix,
                                                 const char *member,
                                                 char *buf, size_t bufsz) {
    const NameEnv *env = cx->env->names;
    /* Only the prefixes the emitter lowers as a sub-namespace
     * (llvm.c resolve_sub_namespace_call: "row").  dataframe's "df." and
     * template's "tpl." exports lower another way and are not this story. */
    if (strcmp(prefix, "row") != 0) return NULL;
    char want[256];
    int n = snprintf(want, sizeof want, "%s.%s", prefix, member);
    if (n < 0 || n >= (int)sizeof want) return NULL;
    for (int i = 0; i < env->ifunc_count; i++) {
        const ImportedFunc *f = &env->ifuncs[i];
        if (!f->fn || !f->alias || strcmp(f->fn, want) != 0) continue;
        if (strcmp(f->alias, prefix) == 0) continue;   /* an ordinary import */
        const char *mp = import_module_path(cx, f->alias, buf, bufsz);
        if (mp && strncmp(mp, "std.", 4) == 0) {
            if (mp != buf) snprintf(buf, bufsz, "%s", mp);
            return f;
        }
    }
    return NULL;
}

static void check_tki_arg_types(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 1 || !cx->env || !cx->env->names) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1]) return;
    if (alias_shadowed(cx, callee->children[0])) return;
    char alias[128];  TOKSTR(alias, cx->src, callee->children[0]);
    char member[128]; TOKSTR(member, cx->src, callee->children[1]);
    char mbuf[256];
    const char *mpath = import_module_path(cx, alias, mbuf, sizeof mbuf);
    /* 138.62: a std SUB-NAMESPACE call (`row.str(r;"k")`: std.db exports
     * "row.str") names no import, so it was never judged -- `row.str(5;"k")`
     * checked clean and died with SIGSEGV.  It is resolved the way the
     * emitter's call works: the std interface that exports "<alias>.<member>"
     * verbatim, judged against that module's record. */
    const ImportedFunc *subf = NULL;
    if (!mpath) {
        subf = std_subnamespace_func(cx, alias, member, mbuf, sizeof mbuf);
        if (subf) mpath = mbuf;
    }
    if (!mpath || strncmp(mpath, "std.", 4) != 0) return;
    Decl *ad = tc_lookup(cx->env->names->module_scope, alias, (int)strlen(alias));
    if (ad && (ad->kind == DECL_FUNC || ad->kind == DECL_CONST ||
               ad->kind == DECL_LET  || ad->kind == DECL_MUT ||
               ad->kind == DECL_PARAM)) return;
    int actual = call->child_count - 1;

    if (strcmp(mpath, "std.http") == 0 && http_route_member(member) && actual == 2) {
        const Node *pn = call->children[1], *hn = call->children[2];
        const Type *pt = pn ? pn->rtype : NULL, *ht = hn ? hn->rtype : NULL;
        int bad_path = pt && pt->kind != TY_UNKNOWN && pt->kind != TY_STR;
        int bad_handler = hn && hn->kind != NODE_FUNC_REF
                       && ht && ht->kind != TY_UNKNOWN && !func_has_sig(ht)
                       && ht->kind != TY_FUNC;
        if ((bad_path || bad_handler) && tc_first_report(cx, call) && tc_can_emit(cx)) {
            const Node *at = bad_path ? pn : hn;
            const Type *aty = bad_path ? pt : ht;
            char msg[512], got[96], client[96];
            snprintf(got, sizeof got, "%s", type_name(aty));
            if (strcmp(member, "patch") == 0)
                snprintf(client, sizeof client, "std.http has no client PATCH");
            else
                snprintf(client, sizeof client,
                         "to send a request call http.client%s", member);
            snprintf(msg, sizeof msg,
                     "type mismatch: http.%s is route registration (path; "
                     "handler) and its %s is %s, but this argument is a '%s' "
                     "-- the call registers a route and sends nothing; %s",
                     member, bad_path ? "first argument (the path)" : "second argument (the handler)",
                     bad_path ? "a 'str'" : "a function reference ('&name')",
                     got, client);
            diag_emit(DIAG_ERROR, E4031, at->start, at->line, at->col, msg,
                      "expected", bad_path ? "str" : "a function reference",
                      "got", got, (const char *)NULL);
        }
        return;
    }

    if (strcmp(mpath, "std.json") == 0) {
        check_json_parse_as_doc(cx, call, alias, member);           /* 138.9 */
        check_json_opaque_arg(cx, call, mpath, alias, member);      /* 127.402 */
    }

    const ImportedFunc *f = subf ? subf
        : imported_func_lookup(cx->env->names, alias, member);
    if (!f || f->abi_ret || !f->param_types || f->param_count != actual) return;
    /* A symbol codegen redirects by argument type accepts every kind
     * (`j.enc(x)` -> tk_json_encarr_w / encbool / encf64 / encnum): the same
     * list 127.201 keeps. */
    const char *sym = stdlib_symbol_for(mpath, 1, member);
    if (sym && strcmp(sym, "tk_json_enc_w") == 0) return;
    for (int i = 0; i < actual; i++) {
        const Node *an = call->children[i + 1];
        const char *ps = f->param_types[i];
        if (!an || !ps || !ps[0]) continue;
        /* `i64` is also the ABI-placeholder spelling, and hand-written
         * records use it for handles and strings too (`http.resjson` spells
         * its str body `i64`; examples/apihandler passes a str there and
         * works) -- so an `i64` parameter says nothing about a handle and
         * is not judged for one.
         * 127.304: a `str` argument IS judged.  A str is never a handle, and
         * the glue behind a typed `i64` parameter reads an integer: str.fromint("x")
         * printed the string's address.  The records that spelled a str
         * parameter `i64` were retyped with this check. */
        const Type *at = an->rtype;
        /* 127.314: a `[T]` an interface declares, reaching a `str`
         * parameter untyped -- `let a=s.split(t;"\n"); s.len(a)` passed
         * --check and returned 1, while `s.len(@("x";"y"))` was E4031.
         * The 127.230 item 5 rule for user calls: judged here, never
         * stored, so the emitter sees the rtypes it saw before. */
        if ((!at || at->kind == TY_UNKNOWN) && strcmp(ps, "str") == 0)
            at = std_array_ret(cx, an, 0);
        /* 138.26: a std call whose interface returns a RECORD, written in
         * place -- `http.geturl(http.client(u))` passed --check while the
         * same client bound by `let` first was E4031: infer() adopts an
         * in-place record return only for a map (the emitter keys on the
         * rtype), so the argument reached here untyped.  The declared
         * record (call_decl_ret_type, the 127.66 rule) is judged here and
         * never stored, as 127.314 does for an array. */
        if ((!at || at->kind == TY_UNKNOWN) && an->kind == NODE_CALL_EXPR) {
            Type *rt = call_decl_ret_type(cx, an);
            if (rt && rt->kind == TY_STRUCT) at = rt;
        }
        if (!at || at->kind == TY_UNKNOWN) continue;
        if (strcmp(ps, "i64") == 0 && at->kind != TY_STR) continue;
        /* 127.304: two `i64` parameters take a str by contract.
         *   test.eq -- codegen lowers a str pair to tk_test_eqstr_w (127.68,
         *     llvm.c test_eq_args_are_str: a str argument and no provable
         *     number/bool), so a str is judged only beside a number or bool,
         *     where the integer compare would read the string's address.
         *   str.padleft / padright's pad -- the glue reads a str pad's first
         *     byte (138.11, str_glue.c pad_byte; C313 pins "0" and "*"). */
        if (strcmp(ps, "i64") == 0 && sym && strcmp(sym, "tk_test_eq_w") == 0
            && actual == 2) {
            const Node *on = call->children[i == 0 ? 2 : 1];
            const Type *ot = on ? on->rtype : NULL;
            int other_num = ot && ot->kind != TY_UNKNOWN && ot->kind != TY_STR
                            && tki_arg_class(ot) >= 2 && tki_arg_class(ot) <= 3;
            if (!other_num) continue;
        }
        if (strcmp(ps, "i64") == 0 && i == 2 && sym
            && (strcmp(sym, "tk_str_padleft_w") == 0
                || strcmp(sym, "tk_str_padright_w") == 0)) continue;
        Type *pt = tki_compound_type(cx, ps, strlen(ps), 0);
        if (!pt || pt->kind == TY_UNKNOWN || pt->kind == TY_VOID) continue;
        /* 138.21: an OPAQUE std record (`"fields": []`: process's `handle`,
         * vechandle, strbuf, ...) is the C handle itself.  tki_arg_class
         * leaves it unjudged (class 0) because an integer is a legitimate
         * handle there (136.36: the ABI value IS the i64), and that let
         * `process.wait("abc")` through: the glue read the string's bytes
         * as a ProcessHandle.  What is certain is a value of another KIND:
         * a str, float, array or map where an opaque handle is declared,
         * or an opaque handle where one of those is; an integer either way,
         * or the same record, is not judged.  A record of another name is
         * judged as for any record. */
        if (opaque_handle_type(pt) || opaque_handle_type(at)) {
            const Type *h = opaque_handle_type(pt) ? pt : at;
            const Type *o = h == pt ? at : pt;
            int oc = tki_arg_class(o);
            /* 138.35: except an integer INTO a handle slot -- only the
             * literal 0 (the null handle) may stand for one. */
            if (h == pt && forged_handle_arg(cx->src, an, at, pt)) {
                if (!tc_first_report(cx, an) || !tc_can_emit(cx)) return;
                char msg[512], en[96], gn[96];
                snprintf(en, sizeof en, "%s", type_name(pt));
                snprintf(gn, sizeof gn, "%s", type_name(at));
                snprintf(msg, sizeof msg,
                         "type mismatch: argument %d of '%s.%s' is declared "
                         "'%s' (%s.tki), got '%s' -- an opaque std handle is "
                         "read by the runtime as a pointer, so only a handle "
                         "or the literal 0 (the null handle) may be passed",
                         i + 1, alias, member, en, mpath + 4, gn);
                diag_emit(DIAG_ERROR, E4031, an->start, an->line, an->col,
                          msg, "expected", en, "got", gn, (const char *)NULL);
                continue;
            }
            if (scalar_int_type(o)) continue;
            if (o->kind == TY_STRUCT && o->name && h->name
                && strcmp(o->name, h->name) == 0) continue;
            if (o->kind != TY_STRUCT && oc != 1 && oc != 3 && oc != 4 && oc != 5)
                continue;
        } else {
            /* Judged by REPRESENTATION class, not width: a hand-written record
             * spells `u64`/`u8` where the glue takes an i64 slot and programs
             * pass an i64 (str.slice, mem.store8, s.addbyte -- 150+ call sites in
             * the tree sweep), and an array's element width is not the glue's
             * business either.  What is certain is a value of another KIND --
             * a number where a str is read, a str or a record where a number
             * is, an array where a scalar is. */
            int ac = tki_arg_class(at), pc = tki_arg_class(pt);
            /* 127.497: an array against an array is judged by its element
             * class too, as a user call is: `csv.serialize(@("a";"b"))`
             * passed where `[[str]]` is declared, and the glue read each
             * char* as a row array (handle[-1]). */
            if (!ac || !pc || (ac == pc && !(ac == 4 && std_elem_clash(at, pt))))
                continue;
            /* An integer where a RECORD is declared used to pass as a handle
             * (a std callback's `f=onconn(conn:i64)` for tls.listen, then
             * `tls.read(conn)`).  138.46 (the T-67 class, owner answer T-67
             * extended from opaque records by the Z213 survey): the runtime
             * reads through a std record -- http.clientget(5;..),
             * tls.read(5), svg.render(5), image.fliph(5), vecstore.flush(5)
             * all checked clean and died with SIGSEGV (and std.db's `row.`
             * calls, judged here since 138.62) -- so
             * only the literal 0 (the null record) may stand for one; a
             * callback declares its parameter with the record's type
             * (`conn:$tlsconn`).  E4031, no `fix`: retyping the parameter or
             * passing the record itself are both repairs.  The reverse (a
             * record where a number is read) stays judged. */
            if (pc == 6 && ac == 2) {
                if (int_lit_zero(cx->src, an)) continue;
                if (!tc_first_report(cx, an) || !tc_can_emit(cx)) return;
                char msg[512], en[96], gn[96];
                snprintf(en, sizeof en, "%s", type_name(pt));
                snprintf(gn, sizeof gn, "%s", type_name(at));
                snprintf(msg, sizeof msg,
                         "type mismatch: argument %d of '%s.%s' is declared "
                         "'%s' (%s.tki), got '%s' -- the runtime reads a std "
                         "record through its address, so only the record "
                         "itself or the literal 0 may be passed",
                         i + 1, alias, member, en, mpath + 4, gn);
                diag_emit(DIAG_ERROR, E4031, an->start, an->line, an->col,
                          msg, "expected", en, "got", gn, (const char *)NULL);
                continue;
            }
            if (pc == 6 && at->kind == TY_STRUCT && pt->kind == TY_STRUCT
                && at->name && pt->name && strcmp(at->name, pt->name) == 0) continue;
        }
        if (!tc_first_report(cx, an) || !tc_can_emit(cx)) return;
        char msg[512], en[96], gn[96];
        snprintf(en, sizeof en, "%s", type_name(pt));
        snprintf(gn, sizeof gn, "%s", type_name(at));
        snprintf(msg, sizeof msg,
                 "type mismatch: argument %d of '%s.%s' is declared '%s' "
                 "(%s.tki), got '%s'", i + 1, alias, member, en, mpath + 4, gn);
        diag_emit(DIAG_ERROR, E4031, an->start, an->line, an->col, msg,
                  "expected", en, "got", gn, (const char *)NULL);
    }
}

/* 127.377 / 127.378: `alias.fn(..)` into another USER module: every
 * argument is judged by the rule a same-module call applies to its parameter
 * (types_compat, or an integer literal that fits), so `l.ap(1;20)` and
 * `l.ap(dbl;"x")` are E4031 as `ap(1;20)` and `ap(dbl;"x")` are.  Untyped,
 * the first passed --check and the callee called the integer (SIGSEGV), the
 * second printed the str's address doubled.  127.377 judged only the
 * function-typed parameters; 127.378 judges every parameter whose generated
 * .tki spelling tki_compound_type types -- a scalar, `[T]`, `[K:V]`, an
 * imported record, a function type.  A spelling it cannot type (a sum, an
 * error union, another module's qualified type, the bare "(" of a
 * pre-127.376 interface) is NULL, and an untyped parameter or argument
 * (TY_UNKNOWN) is never judged, as in a same-module call.  No `fix`: the
 * same-module call offers a cast between numeric types, but here the
 * declared type is read from an interface, and which repair was meant (cast,
 * other value, other callee) is not certain. */
/* 127.382: a parameter whose generated .tki spelling is the bare name of an
 * imported SUM type (`"params": ["sh"]`, the type export `"is_sum": true`)
 * is judged as the same-module parameter `s:$sh` is: resolve_type gives a
 * local sum a TY_STRUCT named for the type whose "fields" are its variants,
 * so the type built here is that one -- the sum's name and its variant
 * list.  types_equal compares structs by name, so a variant literal
 * `$sh{$ci:4}` or a value of the sum passes, and an integer, a str, a record
 * or a sum of another name is E4031, as in one module.  The variant list
 * also keeps the type from reading as a zero-field opaque handle, which
 * types_equal lets an integer stand for.  Built here, for argument judging
 * only: imported_struct_type still answers NULL for a sum, so the E4010
 * variant-exhaustiveness path it guards is untouched.  A sum nested in a
 * spelling (`[sh]`, `[str:sh]`) is not read and stays unjudged. */
static Type *imported_sum_param_type(Ctx *cx, const char *ps) {
    Arena *A = cx->env->arena;
    if (!ps || !*ps || strpbrk(ps, "[]():;!.@$")) return NULL;
    const ImportedType *it = imported_type_lookup(cx->env->names, ps);
    if (!it || !it->is_sum || it->field_count <= 0 || !it->field_names)
        return NULL;
    Type *st = mk_type(A, TY_STRUCT);
    const char **fns = (const char **)arena_alloc(
        A, (size_t)it->field_count * sizeof(char *));
    Type **fts = (Type **)arena_alloc(A, (size_t)it->field_count * sizeof(Type *));
    if (!st || !fns || !fts) return NULL;
    st->name = it->name;
    st->field_count = it->field_count;
    st->field_names = fns;
    st->field_types = fts;
    for (int i = 0; i < it->field_count; i++) {
        fns[i] = it->field_names[i] ? it->field_names[i] : "";
        const char *sp = it->field_types ? it->field_types[i] : NULL;
        Type *ft = sp ? tki_scalar_type(A, sp) : NULL;
        fts[i] = ft ? ft : mk_type(A, TY_UNKNOWN);
    }
    return st;
}

static void check_user_fn_args(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 2 || !cx->env || !cx->env->names) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1]) return;
    if (alias_shadowed(cx, callee->children[0])) return;
    char alias[128];  TOKSTR(alias, cx->src, callee->children[0]);
    char member[128]; TOKSTR(member, cx->src, callee->children[1]);
    char mbuf[256];
    const char *mpath = import_module_path(cx, alias, mbuf, sizeof mbuf);
    if (!mpath || strncmp(mpath, "std.", 4) == 0) return;
    Decl *ad = tc_lookup(cx->env->names->module_scope, alias, (int)strlen(alias));
    if (ad && ad->kind != DECL_IMPORT_ALIAS) return;
    const ImportedFunc *f = imported_func_lookup(cx->env->names, alias, member);
    int actual = call->child_count - 1;
    if (!f || !f->param_types || f->param_count != actual) return;
    for (int i = 0; i < actual; i++) {
        const char *ps = f->param_types[i];
        const Node *an = call->children[i + 1];
        if (!ps || !*ps || !an) continue;
        /* 127.382: a sum, and 127.714: a type of a module this file does not
         * import, or a compound of either, are typed too (nominal_leaf). */
        Type *pt = nominal_spell(cx, ps);
        const Type *at = judged(cx, an, an->rtype);
        if (!pt || pt->kind == TY_UNKNOWN || pt->kind == TY_VOID
            || (pt->kind == TY_FUNC && !func_has_sig(pt))
            || !at || at->kind == TY_UNKNOWN) continue;
        if ((types_compat(at, pt) || lit_narrows(cx->src, an, pt))
            && !forged_handle_arg(cx->src, an, at, pt)) continue;   /* 138.35 */
        if (subtree_reported(cx, an) || !tc_first_report(cx, an)) continue;
        emit_mm(cx, an, pt, at, NULL);
    }
}

/* ── 127.201: module-form stdlib calls, argument REPRESENTATION ──────────
 *
 * `s.join(p;"-")` — `(@(str),str)` against `str.join(sep;arr)` — passed
 * `--check`, built, and died with SIGSEGV: the glue read the array handle as
 * a `char *` separator and the string literal as an array whose length word
 * is at ptr[-1].  check_tki_call checks a std module call's arity against the
 * glue and deliberately never its types, because a std module's `.tki`
 * parameter types are ABI placeholders (`"gen":"abi"`, all `i64` — 127.165).
 *
 * So the types come from where 124.2f took them for `[byte]`: the glue
 * bodies.  scripts/gen_stdlib_decls.py writes src/stdlib_paramkind_gen.h,
 * one string per `tk_*_w` wrapper, one character per parameter:
 *
 *   S  the body reads it as a C string            -> a toke `str`;
 *   A  the body reads it as an i64 array (ptr[-1]) -> a toke array;
 *   .  neither, or both — not established, never judged.
 *
 * The rule fires only on a CERTAIN representation clash, with an argument
 * type the checker established (arg->rtype; TY_UNKNOWN is never judged):
 *
 *   S parameter, argument an array, map or struct  -> a pointer read as text;
 *   A parameter, argument a `str`                  -> a C string read as an
 *                                                     array with a length word.
 *
 * Deliberately NOT judged, because a wrong diagnostic is worse than none:
 *   - a scalar in an S or A slot — `0` is a legitimate null handle for
 *     several wrappers (`if (!arr)`), and 127.14 already owns the print
 *     family;
 *   - a struct or map in an A slot — a wrapper may read a toke struct through
 *     `int64_t *` (its fields are i64 slots);
 *   - an A slot that 124.2f's [byte] table also covers — that check owns it
 *     and carries the certain `str.bytes(...)` fix;
 *   - a call whose argument count differs from the wrapper's — arity is
 *     check_tki_call's diagnostic, and positions do not line up;
 *   - a symbol codegen redirects by argument type (`json.enc`, below).
 * No `fix`: swapping, converting or changing the callee are all possible
 * repairs, and none is certain. */
typedef struct { const char *sym; const char *kinds; } GlueParamKinds;
static const GlueParamKinds s_glue_param_kinds[] = {
#include "stdlib_paramkind_gen.h"
    { NULL, NULL }
};

static const char *glue_param_kinds(const char *sym) {
    if (!sym) return NULL;
    for (int i = 0; s_glue_param_kinds[i].sym; i++)
        if (strcmp(s_glue_param_kinds[i].sym, sym) == 0)
            return s_glue_param_kinds[i].kinds;
    return NULL;
}

static unsigned glue_byte_params(const char *sym);

static void check_stdlib_param_kinds(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 1) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2)
        return;
    if (!callee->children[0] || callee->children[0]->kind != NODE_IDENT) return;
    if (!callee->children[1]) return;
    if (!cx->env || !cx->env->names) return;

    char alias[128];  TOKSTR(alias, cx->src, callee->children[0]);
    char member[128]; TOKSTR(member, cx->src, callee->children[1]);
    char mbuf[256];
    if (alias_shadowed(cx, callee->children[0])) return;   /* 127.214 */
    const char *mpath = import_module_path(cx, alias, mbuf, sizeof mbuf);
    if (!mpath || strncmp(mpath, "std.", 4) != 0) return;
    {   /* the same alias gate check_stdlib_byte_args applies */
        Decl *d = tc_lookup(cx->env->names->module_scope, alias,
                            (int)strlen(alias));
        if (d && d->kind != DECL_IMPORT_ALIAS) return;
    }
    const char *sym = stdlib_symbol_for(mpath, 1, member);
    /* Symbols the emitter REDIRECTS by argument type before the call is
     * lowered (emit_expr, NODE_CALL_EXPR): `j.enc(x)` becomes
     * tk_json_encarr_w / encbool / encf64 / encnum for a non-str x, so the
     * symbol's own parameter kind is not what the argument meets.  Keep in
     * step with llvm.c; a redirect missing here is a false diagnostic. */
    static const char *redirected[] = { "tk_json_enc_w", NULL };
    for (int r = 0; sym && redirected[r]; r++)
        if (strcmp(sym, redirected[r]) == 0) return;
    const char *kinds = glue_param_kinds(sym);
    if (!kinds) return;
    int actual = call->child_count - 1;
    if (actual != (int)strlen(kinds)) return;
    unsigned bytemask = glue_byte_params(sym);

    for (int a = 1; a < call->child_count; a++) {
        int idx = a - 1;
        char k = kinds[idx];
        const Node *arg = call->children[a];
        if (!arg || (k != 'S' && k != 'A')) continue;
        Type *at = arg->rtype;
        if (!at) continue;
        int clash = 0;
        /* 138.35 (owner answer T-67): an integer in an S slot, other than
         * the literal 0 (the NULL a wrapper's `if (!s)` answers), is read
         * as an address: `str.toupper(42)` died with SIGSEGV. */
        if (k == 'S')
            clash = at->kind == TY_ARRAY || at->kind == TY_MAP
                 || at->kind == TY_STRUCT
                 || (is_integer(at) && !int_lit_zero(cx->src, arg));
        else
            clash = at->kind == TY_STR
                 && !(idx < 32 && (bytemask & (1u << idx)));
        if (!clash) continue;
        if (!tc_first_report(cx, arg) || !tc_can_emit(cx)) continue;
        const char *want = k == 'S' ? "str" : "an array";
        char msg[448];
        snprintf(msg, sizeof msg,
                 "type mismatch: expected %s%s%s, got '%s' — argument %d of "
                 "'%s.%s' is read by the runtime as %s",
                 k == 'S' ? "'" : "", want, k == 'S' ? "'" : "",
                 type_name(at), idx + 1, mpath, member,
                 k == 'S' ? (is_integer(at)
                             ? "a C string, so an integer other than the "
                               "literal 0 is read as an address"
                             : "a C string, so a handle of another kind is "
                               "read as text")
                          : "an array whose length precedes its first "
                            "element, which a str does not have");
        diag_emit(DIAG_ERROR, E4031, arg->start, arg->line, arg->col, msg,
                  "expected", want, "got", type_name(at),
                  (const char *)NULL);
    }
}

/* ── 124.2f: a `str` where the runtime unpacks a toke `[byte]` array ──────
 *
 * THE DEFECT.  `crypto.sha256("hello")` compiled clean, exited 0, and
 * returned 32 bytes that looked like a digest.  It was the digest of the
 * EMPTY STRING — e3b0c442…b855 — for every input, so every string hashed to
 * one constant and everything built on it (signatures, content addressing,
 * password hashing, HMAC) collapsed to a single value.  Shipped in 3.0.0.
 *
 * THE MECHANISM.  A toke `[byte]` is an i64-array whose backing block stores
 * its element count at `ptr[-1]` (bytes_rt.h).  `tk_bytes_unpack` reads that
 * word as the length.  A `str` handle is a bare `char *` with no such header,
 * so the glue reads the eight bytes that happen to precede the literal in
 * `__cstring` and uses them as a count:
 *
 *   * that word is usually 0 or negative → length 0 → the empty digest;
 *   * when the preceding literal leaves a large value there, the unpack loop
 *     walks `n` i64s off the end of the literal and past the mapped page →
 *     SIGSEGV / SIGBUS.  Shifting the preceding literal by ONE byte flips
 *     between the two, which is how the two-call reproduction crashes while
 *     the same two calls with a marker string between them do not.
 *
 * The glue is not at fault and needs no change: given a real `[byte]` it
 * produces the correct digest.  An i64 handle carries no tag that would let
 * it tell a str pointer from an array pointer, so the call site is the only
 * place this can be caught.
 *
 * THE RULE.  Ground the check on the IMPLEMENTATION, never on the `.tki`.
 * This is the same principle check_tki_call states for arity — the ABI is
 * what decides whether a call corrupts — and here it is load-bearing in both
 * directions:
 *
 *   * `df.fromcsv` is declared `[byte]` in dataframe.tki and implemented as
 *     `(const char *)csv; strlen(s)` — it takes a `str`.  Trusting the
 *     interface would reject `df.fromcsv("a,b\n1,2")`, a program that works
 *     today.  AGENTS.md §2, and 136.36's over-eager check, are exactly this.
 *   * five exports (crypto.constanttimeequal, encoding.base64encode,
 *     encoding.base64urlencodenopad, encoding.frombytes) spell a byte
 *     parameter `i64` in the `.tki`, so the interface would have missed them.
 *
 * So the member is resolved to the symbol the EMITTER will lower it to
 * (stdlib_symbol_for — the same mapping check_tki_call and codegen use), and
 * that symbol is looked up in the table below, whose every row was read out
 * of the glue source: parameter *i* is set when the body of that `_w` wrapper
 * passes its *i*-th parameter to `tk_bytes_unpack`.  A symbol absent from the
 * table is not checked at all.
 *
 * WHAT IS DELIBERATELY NOT CHECKED, because this runs against every call in
 * every program and a check that fires wrongly is worse than one that is
 * incomplete:
 *
 *   * An argument the checker could not type (TY_UNKNOWN).  Most arguments to
 *     an unresolved call are exactly that — including every nested stdlib
 *     call, since stdlib return types are deliberately not propagated here.
 *     `enc.hexencode(cry.sha256(b))` is therefore silent, as it must be.
 *   * Every type other than `str`.  An array, a map, a struct or a scalar in
 *     a byte position is a different question and is not established here.
 *   * Sub-namespace calls (`tpl.*`, `df.*`, `row.*`, `ocr.*` under an alias
 *     that is not theirs).  Those prefixes are not `I=` aliases, so
 *     import_module_path() does not resolve them and the call is skipped —
 *     the same boundary check_tki_call draws.
 *   * Receiver calls (`b.sha256()`).  check_recv_method_call owns those.
 *
 * TABLE PROVENANCE.  Derived by reading every `int64_t tk_*_w(...)` body in
 * the src/stdlib glue sources and recording which parameters reach `tk_bytes_unpack`
 * (following a wrapper that does nothing but delegate to another `_w`).  It
 * belongs in scripts/gen_stdlib_decls.py beside stdlib_dummyarg_gen.h, which
 * is generated from the same sources for the same reason; that script is
 * another worker's territory this cycle, so the table is declared here — the
 * precedent s_std_str_sigs above sets — and moving it is a follow-up.
 * ──────────────────────────────────────────────────────────────────────── */

typedef struct {
    const char *sym;          /* glue symbol, as the emitter names it      */
    unsigned    byte_params;  /* bitmask of 0-based params unpacked [byte] */
} GlueByteSig;

static const GlueByteSig s_glue_byte_sigs[] = {
    { "tk_auth_jwtsign_w", 0x2u },
    { "tk_auth_jwtverify_w", 0x2u },
    { "tk_base64_encode_w", 0x1u },
    { "tk_crypto_constanteq_w", 0x3u },
    { "tk_crypto_constanttimeequal_w", 0x3u },
    { "tk_crypto_hmacsha256_w", 0x3u },
    { "tk_crypto_hmacsha512_w", 0x3u },
    { "tk_crypto_sha256_w", 0x1u },
    { "tk_crypto_sha512_w", 0x1u },
    { "tk_crypto_to_hex_w", 0x1u },
    { "tk_crypto_tohex_w", 0x1u },
    { "tk_csv_parse_w", 0x1u },
    { "tk_csv_reader_w", 0x1u },
    { "tk_csv_readeropts_w", 0x1u },
    { "tk_csv_sniff_w", 0x1u },
    { "tk_encoding_b64encode_w", 0x1u },
    { "tk_encoding_b64urlencode_w", 0x1u },
    { "tk_encoding_base64encode_w", 0x1u },
    { "tk_encoding_base64urlencodenopad_w", 0x1u },
    { "tk_encoding_frombytes_w", 0x1u },
    { "tk_encoding_hexencode_w", 0x1u },
    { "tk_encrypt_aes256gcmdecrypt_w", 0xfu },
    { "tk_encrypt_aes256gcmencrypt_w", 0xfu },
    { "tk_encrypt_ed25519sign_w", 0x3u },
    { "tk_encrypt_ed25519verify_w", 0x7u },
    { "tk_encrypt_hkdfsha256_w", 0x7u },
    { "tk_encrypt_x25519dh_w", 0x3u },
    { "tk_file_writebytes_w", 0x2u },
    { "tk_image_decode_w", 0x1u },
    { "tk_image_fromraw_w", 0x1u },
    { "tk_image_tiffdecode_w", 0x1u },
    { "tk_image_tiffpages_w", 0x1u },
    { "tk_ocr_runs_w", 0x1u },
    { "tk_ocr_runsraw_w", 0x1u },
    { "tk_ocr_text_w", 0x1u },
    { "tk_pdf_open_w", 0x1u },
    { "tk_str_from_bytes_w", 0x1u },
    { "tk_str_frombytes_w", 0x1u },
    { "tk_xlsx_open_w", 0x1u },
    { "tk_zip_open_w", 0x1u },
    { NULL, 0u }
};

/* glue_byte_params — which parameters of `sym` the runtime unpacks as a toke
 * [byte] array, or 0 when the symbol is not one the table establishes. */
static unsigned glue_byte_params(const char *sym) {
    if (!sym) return 0u;
    for (int i = 0; s_glue_byte_sigs[i].sym; i++)
        if (strcmp(s_glue_byte_sigs[i].sym, sym) == 0)
            return s_glue_byte_sigs[i].byte_params;
    return 0u;
}

/*
 * byte_param_spelling — how the interface writes the declared type, so the
 * diagnostic names the type the caller's documentation shows.  Both `[byte]`
 * and `@(byte)` both appear across the stdlib interfaces; anything else (the five exports
 * that spell it `i64`, or no record at all) falls back to the canonical form.
 */
static const char *byte_param_spelling(Ctx *cx, const char *alias,
                                       const char *member, int idx) {
    const ImportedFunc *f = imported_func_lookup(cx->env->names, alias, member);
    if (f && f->param_types && idx < f->param_count && f->param_types[idx]) {
        const char *t = f->param_types[idx];
        if (strcmp(t, "[byte]") == 0 || strcmp(t, "@(byte)") == 0) return t;
    }
    return "[byte]";
}

static void check_stdlib_byte_args(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 1) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2)
        return;
    if (!callee->children[0] || callee->children[0]->kind != NODE_IDENT) return;
    if (!callee->children[1]) return;
    if (!cx->env || !cx->env->names) return;

    char alias[128];  TOKSTR(alias, cx->src, callee->children[0]);
    char member[128]; TOKSTR(member, cx->src, callee->children[1]);

    /* The base must be an `I=` alias of this file and nothing else — the same
     * gate check_tki_call applies, for the same reason: a module-scope
     * declaration of that name means the identifier is not the module. */
    char mbuf[256];
    if (alias_shadowed(cx, callee->children[0])) return;   /* 127.214 */
    const char *mpath = import_module_path(cx, alias, mbuf, sizeof mbuf);
    if (!mpath) return;
    {
        Decl *d = tc_lookup(cx->env->names->module_scope, alias,
                            (int)strlen(alias));
        if (d && d->kind != DECL_IMPORT_ALIAS) return;
    }
    if (strncmp(mpath, "std.", 4) != 0) return;

    const char *sym = stdlib_symbol_for(mpath, 1, member);
    unsigned mask = glue_byte_params(sym);
    if (!mask) return;

    for (int a = 1; a < call->child_count; a++) {
        int idx = a - 1;
        if (idx >= 32 || !(mask & (1u << idx))) continue;
        const Node *arg = call->children[a];
        if (!arg) continue;
        Type *at = arg->rtype;
        /* Only a type the checker ESTABLISHED as str is diagnosed. */
        if (!at || at->kind != TY_STR) continue;
        if (!tc_can_emit(cx)) return;

        const char *want = byte_param_spelling(cx, alias, member, idx);
        char msg[448];
        snprintf(msg, sizeof msg,
                 "type mismatch: expected '%s', got 'str' — argument %d of "
                 "'%s.%s' is unpacked as a byte array by the runtime, which "
                 "reads its length from the handle; a str carries no such "
                 "header, so the call reads a foreign length",
                 want, idx + 1, mpath, member);
        /* AGENTS.md §3.1 — a `fix` only where the rewrite is deterministic.
         * `str.bytes(s:str):[byte]` (docs/spec/toke-spec-v0.3.md §1322) is
         * the declared conversion and is total: it yields the string's UTF-8
         * bytes for every str.  Verified against the SHA-256 vectors in
         * test/conform/C037. */
        diag_emit(DIAG_ERROR, E4031, arg->start, arg->line, arg->col, msg,
                  "expected", want, "got", "str",
                  "fix", "wrap the argument in str.bytes(...) — std.str's "
                         "str.bytes(s:str):[byte] is the declared conversion "
                         "from a string to its UTF-8 bytes",
                  (const char *)NULL);
    }
}

/* ── 127.1 / 127.96 / 127.115 / 127.128: member calls on a VALUE receiver ──
 *
 * `recv.member(args)` where `recv` is not an import alias was checked by
 * nothing at all.  infer_impl's NODE_CALL_EXPR case takes TOKSTR of
 * `children[0]` to get a callee name; for a NODE_FIELD_EXPR callee that token
 * is the '.', so the module-scope lookup fails, the call falls into the
 * unresolved branch, and both checks that live there are gated on
 * import_module_path() resolving the base — which it cannot, because the base
 * is a value.  The callee subexpression is never inferred either, so even the
 * E4025 / E4033 / E4035 field diagnostics are dead in callee position.
 *
 * Codegen then emitted a call to a BARE, unmangled symbol named after the
 * member.  A toke function is mangled `<module>_<name>`, so:
 *
 *   x.pair("A")          --check exit 0, then ld: Undefined symbols: "_pair"
 *   x.pair(), x.pair("A";"B")                       accepted identically
 *   a.nosuch(), s.nosuch(), m.values(), p.nosuch()  same shape, `_nosuch`
 *   http.res.ok("hi")    parsed as dispatch on the VALUE `http.res` -> `_ok`
 *   s.push(1) on a str, s.slice(0;2), s.nosuchmember(1) on an untyped
 *                        receiver                   all --check clean
 *
 * and, where the member IS a receiver method, surplus arguments were dropped
 * silently on the way — `a.concat("A";"B")` returns "xxA", `a.len(1;2;3)`
 * returns 5 — because the receiver path never compared the call to the
 * signature it dispatches to.
 *
 * THE RULE.  A member call on a value receiver is an ERROR when the compiler
 * can establish that the receiver dispatch has nothing to lower it to, and an
 * E4026 when it can establish the arity and the call disagrees.  It is not
 * deferred to the linker: deferral is the defect.  `E9003 "clang invocation
 * failed with exit code 1"` arrives at line 0, col 0, with an empty `fix` and
 * the module declaration as its source_line, and names a mangled symbol
 * rather than the member — it cannot drive the repair loop, which is the one
 * thing AGENTS.md §2 says a diagnostic is for.
 *
 * ESTABLISHED, not guessed.  The member set is g_recv_methods in llvm.c — the
 * very gate the emitter's dispatch chain uses — so "the emitter cannot lower
 * this" is read off the emitter rather than modelled beside it.  The arity
 * comes from g_stdlib_decls and only when every symbol the member may lower
 * to agrees; where they disagree, recv_method_arity() answers -1 and this
 * says nothing.  That is 127.61's ground exactly.
 *
 * WHAT IS DELIBERATELY NOT CHECKED, because this runs against every member
 * call in every program and a check that fires wrongly is worse than one that
 * is incomplete:
 *
 *   * An `I=` alias receiver.  That is a module call and check_tki_call owns
 *     it; judging it here as well would double-report.
 *   * A stdlib SUB-NAMESPACE prefix — `row.f64(r;"c")`, `df.head(d;5)`,
 *     `tpl.render(t;m)`.  Those prefixes are not `I=` aliases, so they look
 *     exactly like value receivers, but an imported interface declares the
 *     member under a dotted export name and the call works.  Recognised from
 *     the interface records rather than from a list in this file.
 *   * `alias.seg.member(...)` where the glue table has no symbol for the
 *     concatenated spelling.  The three-segment form that IS declared now
 *     lowers correctly (127.96); one that is not is an absence of knowledge
 *     about a namespace this compiler barely models, not evidence of absence.
 *   * A NODE_TYPE_IDENT receiver — `Point.x` is E4033's diagnostic.
 *   * Receiver TYPES.  `s.push(1)` on a proven str is still accepted here:
 *     `push` is a real receiver method, and refusing it needs type-directed
 *     dispatch, which is a wider change than closing the hole.  Reported as a
 *     finding rather than diagnosed.
 * ──────────────────────────────────────────────────────────────────────── */

/* llvm.c — the emitter's own record of the receiver-method set and of the
 * sub-path spelling.  Forward-declared rather than pulled in through llvm.h,
 * matching the 136.1 declarations above. */
int recv_method_known(const char *member);
int recv_method_arity(const char *member);
const char *stdlib_subpath_symbol(const char *mpath, int is_std,
                                  const char *seg, const char *member);

/*
 * tki_subnamespace_member — does some imported interface declare `<prefix>`
 * as a namespace with a member `<member>`?
 *
 * Handwritten stdlib interfaces namespace their exports ("row.str",
 * "infer.load", "http.res.ok"), and names.c records the export name verbatim
 * in ImportedFunc.fn.  A match on the dotted tail is what distinguishes
 * `row.f64(...)` — a working call through a prefix that is not an import
 * alias — from `x.nosuch(...)`.
 */
static int tki_subnamespace_member(const NameEnv *env, const char *prefix,
                                   const char *member) {
    if (!env || !prefix || !member) return 0;
    char tail[256];
    int n = snprintf(tail, sizeof tail, "%s.%s", prefix, member);
    if (n < 0 || n >= (int)sizeof tail) return 1;   /* too long to judge */
    size_t tl = strlen(tail);
    for (int i = 0; i < env->ifunc_count; i++) {
        const char *fn = env->ifuncs[i].fn;
        if (!fn) continue;
        size_t fl = strlen(fn);
        if (fl < tl) continue;
        if (strcmp(fn + (fl - tl), tail) != 0) continue;
        if (fl == tl || fn[fl - tl - 1] == '.') return 1;
    }
    return 0;
}

/*
 * recv_ident_is_bound — does `name` name a module-scope declaration, a
 * parameter of the enclosing function, or a local binding in its body?
 *
 * Mirrors the three lookups infer_impl's NODE_IDENT case makes, and is asked
 * only to decide whether an identifier is a VALUE at all.
 */
static int recv_ident_is_bound(Ctx *cx, const Node *id, const char *name) {
    int nlen = (int)strlen(name);
    if (!cx->env || !cx->env->names) return 1;   /* cannot tell: say nothing */
    Decl *d = tc_lookup(cx->env->names->module_scope, name, nlen);
    if (d && d->def_node) return 1;
    if (!cx->fn_node) return 0;
    for (int i = 0; i < cx->fn_node->child_count; i++) {
        const Node *pc = cx->fn_node->children[i];
        if (!pc || pc->kind != NODE_PARAM || pc->child_count < 1) continue;
        char pn[128]; TOKSTR(pn, cx->src, pc->children[0]);
        if (strcmp(pn, name) == 0) return 1;
    }
    /* 127.733: or an arm's, a loop's or a closure parameter's binding */
    return find_binding_node(cx->fn_node, cx->src, name, nlen) != NULL
        || (id && fnval_binding(cx, id) != NULL);
}

static void recv_arity_error(const Node *call, const char *member,
                             int expected, int actual, const char *note) {
    char msg[640], exp_str[16], got_str[16];
    snprintf(exp_str, sizeof exp_str, "%d", expected);
    snprintf(got_str, sizeof got_str, "%d", actual);
    snprintf(msg, sizeof msg,
             "wrong number of arguments for '.%s': the implementation takes "
             "%d argument%s including the receiver, the call passes %d%s",
             member, expected, expected == 1 ? "" : "s", actual,
             note ? note : "");
    /* AGENTS.md §6 — no `fix` (138.51): too few is the same diagnostic as
     * too many, and the surplus-argument form was silently DROPPING them, so
     * the author's intent is not recoverable from the call site.  The message
     * already says the receiver counts as the first argument. */
    diag_emit(DIAG_ERROR, E4026, call->start, call->line, call->col, msg,
              "expected", exp_str, "got", got_str,
              (const char *)NULL);
}

/*
 * The per-kind receiver table (127.151) is the emitter's: g_recv_methods in
 * llvm.c carries a `kinds` column beside the dispatch it describes, and this
 * file asks recv_method_on_kind().  It used to be a copy here (s_recv_kinds),
 * kept honest only by C049's drift guard; 127.177 made it one table.
 *
 * The check fires only when recv_value_type() proves the receiver a str, an
 * array or a map.  For those three the emitter's own kind tests
 * (len_recv_kind, recv_is_array, recv_is_map) are decided by the same rtype
 * the checker computes, so checker and emitter cannot disagree about the kind
 * on any receiver this judges — the false-diagnostic risk 127.128's worker
 * declined to take is closed by construction, not by hope.
 */
int recv_method_on_kind(const char *member, char kind);
#define RK_S 1u
#define RK_A 2u
#define RK_M 4u

static const Type *recv_value_type(Ctx *cx, const Node *recv);

static Type *recv_map_fn_sig(Ctx *cx, const Node *a);   /* 127.550 */
/*
 * check_combinator_fn_sig (127.552) -- the function value handed to `.map`,
 * `.filter`, `.reduce`, `.fold` or `.sort` is judged against the receiver's
 * ESTABLISHED element type T.
 *
 * E4026 (recv_method_arity) checks only the combinator's own argument count,
 * so `fs.map(&add)` with add:(f64;f64):f64 and `@(1;2).map(&dbl)` with
 * dbl:(f64):f64 passed --check: at run time 127.548's adapter read an
 * argument slot nobody passed, or bitcast an i64 element to a double.  The
 * runtime calls the value as (glue, collections_glue.c):
 *   map    f(T)        -- the result is the new element (127.550 types it);
 *   filter f(T)        -- a predicate: kept when the i64 it widens to is
 *                         non-zero, so bool or an integer;
 *   reduce/fold f(A;T) -- A the accumulator, seeded by `init` and replaced by
 *                         each return, so init and the return must be an A;
 *   sort   f(T;T):i64  -- a three-way comparator read by its sign
 *                         ((r>0)-(r<0)): negative when a sorts first, 0 when
 *                         equal, positive when b does.  127.557 (owner
 *                         decision 2026-11-28): the return is exactly i64,
 *                         the one canonical form.  A bool answers only two
 *                         ways (c(a;b)=1 and c(b;a)=0 for a pair), which is
 *                         not a consistent qsort order: a 23-element input
 *                         mis-sorted silently.  f64 and the other integer
 *                         widths are rejected too: one form, not equivalents
 *                         (an unsigned a-b wraps and never goes negative; an
 *                         f64 -0.0 widens by its bits to a negative i64).
 * The signature is read exactly as recv_map_fn_sig reads it; a value with no
 * known signature, a parameter or return the checker leaves unknown, and a
 * receiver whose element type is not established are not judged.  The
 * parameter count and each parameter are judged with types_compat (the
 * value-flow rule a direct call uses: the element flows into the parameter),
 * `init` also with lit_narrows.  One E4031 on the function argument (on
 * `init` for an init that is not an A), no `fix`: whether the function or
 * the receiver is wrong is the program's to decide.
 */
static void check_combinator_fn_sig(Ctx *cx, const Node *call, const char *member,
                                    const Type *rt) {
    int nparams, fi;
    int is_map = !strcmp(member, "map"), is_filter = !strcmp(member, "filter");
    int is_sort = !strcmp(member, "sort");
    int is_reduce = !strcmp(member, "reduce") || !strcmp(member, "fold");
    if (is_map || is_filter || is_sort) { fi = 1; nparams = is_sort ? 2 : 1; }
    else if (is_reduce) { fi = 2; nparams = 2; }
    else return;
    if (!rt || rt->kind != TY_ARRAY || !rt->elem || shape_unknown(rt->elem, 0))
        return;
    if (call->child_count != fi + 1 || !call->children[fi]) return;
    const Node *fa = call->children[fi];
    const Type *sig = recv_map_fn_sig(cx, fa);
    if (!sig) return;
    sig = judged(cx, fa, sig);                                        /* 127.714 */
    if (!func_has_sig(sig)) return;
    const Type *T = rt->elem;
    const Type *A = (is_reduce && sig->field_count == 2) ? sig->field_types[0] : NULL;
    int known_A = A && A->kind != TY_UNKNOWN && !shape_unknown(A, 0);
    char exp[256], why[256]; why[0] = '\0';
    const char *tn = type_name(T);
    if (is_map) snprintf(exp, sizeof exp, "(%s):R", tn);
    else if (is_filter) snprintf(exp, sizeof exp, "(%s):bool", tn);
    else if (is_sort) snprintf(exp, sizeof exp, "(%s;%s):i64", tn, tn);
    else if (known_A) snprintf(exp, sizeof exp, "(%s;%s):%s", type_name(A), tn, type_name(A));
    else snprintf(exp, sizeof exp, "(A;%s):A", tn);
    const Node *at_node = fa;
    if (sig->field_count != nparams) {
        snprintf(why, sizeof why, "it takes %d parameter%s, and '.%s' calls it with %d",
                 sig->field_count, sig->field_count == 1 ? "" : "s", member, nparams);
    } else {
        for (int i = 0; i < nparams && !why[0]; i++) {
            if (is_reduce && i == 0) continue;            /* the accumulator */
            const Type *pt = sig->field_types[i];
            if (!pt || pt->kind == TY_UNKNOWN || shape_unknown(pt, 0)) continue;
            if (!types_compat(T, pt))
                snprintf(why, sizeof why, "its parameter %d is a '%s', and '.%s' passes "
                         "it an element of a '%s'", i + 1, type_name(pt), member,
                         type_name(rt));
        }
        const Type *ret = sig->elem;
        int known_ret = ret && ret->kind != TY_UNKNOWN && !shape_unknown(ret, 0);
        if (!why[0] && is_map && ret && ret->kind == TY_ERROR_TYPE)   /* 127.725 */
            snprintf(why, sizeof why, "it returns a '%s', and '.map' keeps each "
                     "result's value, not its error", type_name(ret));
        if (!why[0] && known_ret && is_filter
            && !(ret->kind == TY_BOOL || is_integer(ret)))
            snprintf(why, sizeof why, "it returns a '%s', and '.filter' keeps an "
                     "element by a bool (or integer) predicate", type_name(ret));
        if (!why[0] && known_ret && is_sort && ret->kind != TY_I64)
            snprintf(why, sizeof why, "it returns a '%s', and '.sort' orders by the "
                     "sign of a three-way 'i64' comparator (negative: a first, 0: "
                     "equal, positive: b first)%s", type_name(ret),
                     ret->kind == TY_BOOL ? "; a bool answers only two ways" : "");
        if (!why[0] && is_reduce && known_A && known_ret && !types_compat(ret, A))
            snprintf(why, sizeof why, "it returns a '%s', and '.%s' passes the result "
                     "back as its first parameter, a '%s'", type_name(ret), member,
                     type_name(A));
        if (!why[0] && is_reduce && known_A && call->children[1]) {
            const Node *in = call->children[1];
            const Type *it = judged(cx, in, in->rtype);
            if (it && it->kind != TY_UNKNOWN && !shape_unknown(it, 0)
                && !types_compat(it, A) && !lit_narrows(cx->src, in, A)) {
                snprintf(why, sizeof why, "the initial value is a '%s', and '.%s' "
                         "passes it as the function's first parameter, a '%s'",
                         type_name(it), member, type_name(A));
                at_node = in;
            }
        }
    }
    if (!why[0]) return;
    if (!tc_first_report(cx, at_node) || !tc_can_emit(cx)) return;
    char got[256], msg[768];
    snprintf(got, sizeof got, "%s", at_node == fa ? type_name(sig) : type_name(judged(cx, at_node, at_node->rtype)));
    snprintf(msg, sizeof msg,
             "type mismatch: the function value passed to '.%s' on a '%s' must be "
             "'%s', but %s", member, type_name(rt), exp, why);
    /* No `fix` (AGENTS.md §6). */
    diag_emit(DIAG_ERROR, E4031, at_node->start, at_node->line, at_node->col, msg,
              "expected", at_node == fa ? exp : type_name(A), "got", got,
              (const char *)NULL);
}

static void check_recv_method_call(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 1) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2)
        return;
    const Node *recv = callee->children[0];
    if (!recv || !callee->children[1]) return;
    if (!cx->env || !cx->env->names) return;

    char member[128]; TOKSTR(member, cx->src, callee->children[1]);
    if (!member[0]) return;

    if (recv->kind == NODE_TYPE_IDENT) return;   /* E4033's business */

    /* 127.214: when the receiver is a local spelled like an import alias,
     * every message below says so — `s.len(s)` in `f(s:str)` reads as a
     * module call and is not one, and that is the thing to repair. */
    char note[256]; note[0] = '\0';
    if (recv->kind == NODE_IDENT) {
        char alias[128]; TOKSTR(alias, cx->src, recv);
        char mbuf[256];
        /* 127.214: a value named like an alias is a receiver — judge it here. */
        int shadowed = alias_shadowed(cx, recv);
        if (!shadowed && import_module_path(cx, alias, mbuf, sizeof mbuf)) return;
        if (shadowed && import_module_path(cx, alias, mbuf, sizeof mbuf))
            snprintf(note, sizeof note,
                     " ('%s' here is a local value, which shadows the import "
                     "alias '%s' of %s)", alias, alias, mbuf);
        Decl *d = tc_lookup(cx->env->names->module_scope, alias,
                            (int)strlen(alias));
        if (!shadowed && d && d->kind == DECL_IMPORT_ALIAS) return;
        if (tki_subnamespace_member(cx->env->names, alias, member)) return;
        /* An identifier that names NOTHING is not a receiver: it is an
         * unresolved name, and saying anything about its member would be
         * confidently wrong about a program whose defect is elsewhere. The
         * shape this guards is a stdlib call whose import is missing —
         * `str.concat("a";"b")` with no `i=str:std.str;` — where the right
         * diagnostic already exists and names the import (E9004, llvm.c
         * story 84.1.5). C021's `semicolons.tk` fixture is exactly that, and
         * without this guard it drew an E4026 about `.concat`'s arity. */
        if (!recv_ident_is_bound(cx, recv, alias)) return;
    } else if (recv->kind == NODE_FIELD_EXPR && recv->child_count >= 2 &&
               recv->children[0] && recv->children[1] &&
               recv->children[0]->kind == NODE_IDENT) {
        char alias[128]; TOKSTR(alias, cx->src, recv->children[0]);
        char seg[128];   TOKSTR(seg,   cx->src, recv->children[1]);
        char mbuf[256];
        const char *mpath = alias_shadowed(cx, recv->children[0]) ? NULL   /* 127.214 */
                          : import_module_path(cx, alias, mbuf, sizeof mbuf);
        if (mpath) {
            /* `http.res.ok(body)` — a module sub-path, not a value receiver.
             * It lowers through stdlib_subpath_symbol, so judge it against
             * that symbol's arity; a spelling the glue table does not declare
             * is left alone (see the header comment). */
            int is_std = (strncmp(mpath, "std.", 4) == 0);
            const char *sym = stdlib_subpath_symbol(mpath, is_std, seg, member);
            int abi = sym ? stdlib_glue_arity(sym) : -1;
            int actual = call->child_count - 1;
            if (abi >= 0 && actual != abi && tc_first_report(cx, call) &&
                tc_can_emit(cx)) {
                char msg[512], exp_str[16], got_str[16];
                snprintf(exp_str, sizeof exp_str, "%d", abi);
                snprintf(got_str, sizeof got_str, "%d", actual);
                snprintf(msg, sizeof msg,
                         "wrong number of arguments for '%s.%s.%s': the "
                         "implementation takes %d argument%s, the call "
                         "passes %d; " E4026_ADVICE,
                         alias, seg, member, abi, abi == 1 ? "" : "s", actual);
                /* 138.51: no `fix` (see E4026_ADVICE). */
                diag_emit(DIAG_ERROR, E4026, call->start, call->line, call->col,
                          msg, "expected", exp_str, "got", got_str,
                          (const char *)NULL);
            }
            return;
        }
        if (tki_subnamespace_member(cx->env->names, seg, member)) return;
    }

    if (!recv_method_known(member)) {
        if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
        char msg[640];
        /* 127.1: when a module-scope function of that name exists, say so.
         * It is the commonest way into this diagnostic and it is a statement
         * of fact, not an instruction — toke has no UFCS, so `x.pair(a)` is
         * not `pair(x;a)` and telling the repair loop to rewrite it that way
         * would be a `fix` that is not deterministically correct. */
        Decl *fd = tc_lookup(cx->env->names->module_scope, member,
                             (int)strlen(member));
        if (fd && fd->def_node && fd->def_node->kind == NODE_FUNC_DECL)
            snprintf(msg, sizeof msg,
                     "no receiver method '%s': a value receiver has no member "
                     "'%s' (a function '%s' is declared in this module, but a "
                     "receiver call is not a call to it)%s",
                     member, member, member, note);
        else
            snprintf(msg, sizeof msg,
                     "no receiver method '%s': no built-in receiver type "
                     "answers '%s'%s", member, member, note);
        /* 127.153 — the `fix`, and why it is CONDITIONAL.
         *
         * The row asked for this field to be filled with `pair(x;"A")`,
         * because "the compiler already located that function, so it knows
         * the answer". It knows the function exists; it does not know it was
         * meant. toke has no UFCS, so `x.pair(a)` is not a spelling of
         * `pair(x;a)` — the two share a name and nothing else, and 127.1 left
         * the field empty for exactly that reason.
         *
         * An unconditional rewrite is a guess, so it stays refused. What is
         * NOT a guess is the case where the module function's declared arity
         * matches the receiver plus the supplied arguments: the rewrite is
         * then guaranteed well-formed, the receiver is genuinely a candidate
         * first argument, and the transformation is the only one toke admits.
         * There the field is filled and the numbers that justify it are
         * stated, so a repair loop can check the reasoning rather than trust
         * it. When the arities disagree the rewrite would not even compile,
         * and the field stays absent — AGENTS.md §3.1: if you are not
         * certain, leave it out.
         *
         * The other ways into this diagnostic — a misspelling, or a method
         * that exists on no receiver — still get no `fix`. A did-you-mean for
         * an arbitrary member name is the 127.106 / 131.78 lesson. */
        char fixbuf[320];
        const char *fixtext = NULL;
        if (fd && fd->def_node && fd->def_node->kind == NODE_FUNC_DECL) {
            int declared = 0;
            for (int i = 0; i < fd->def_node->child_count; i++) {
                const Node *pc = fd->def_node->children[i];
                if (pc && pc->kind == NODE_PARAM) declared++;
            }
            /* call->child_count counts the callee slot, which stands in for
             * the receiver, plus one per argument — so it is exactly the
             * argument count a direct call would supply. */
            if (declared == call->child_count) {
                snprintf(fixbuf, sizeof fixbuf,
                         "toke has no UFCS: if you meant the module function "
                         "'%s', call it directly with the receiver as its "
                         "first argument — it declares %d parameter%s and this "
                         "call supplies %d",
                         member, declared, declared == 1 ? "" : "s",
                         call->child_count);
                fixtext = fixbuf;
            }
        }
        if (fixtext)
            diag_emit(DIAG_ERROR, E4036, call->start, call->line, call->col,
                      msg,
                      "expected", "a member the receiver dispatch lowers",
                      "got", member,
                      "fix", fixtext,
                      (const char *)NULL);
        else
            diag_emit(DIAG_ERROR, E4036, call->start, call->line, call->col,
                      msg,
                      "expected", "a member the receiver dispatch lowers",
                      "got", member,
                      (const char *)NULL);
        return;
    }

    /* 127.151: the member exists, but does it exist on THIS receiver? */
    {
        const Type *rt = recv_value_type(cx, recv);
        /* 127.229 item 1: a scalar receiver answers no receiver method at
         * all -- every member of g_recv_methods lowers to str, array, map or
         * Vec glue, which reads the i64 as a pointer: `let x=5;
         * x.slice(0;1)` / `x.charat(0)` passed --check and read garbage or
         * died with SIGBUS.  Judged only when recv_value_type() establishes
         * the scalar; `j.parse(..)`'s untyped handle stays unjudged. */
        if (rt && (is_numeric(rt) || rt->kind == TY_BOOL)) {
            if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
            char msg[640], got[160];
            snprintf(msg, sizeof msg,
                     "no receiver method '%s' on a '%s': a scalar value "
                     "answers no receiver method%s",
                     member, type_name(rt), note);
            snprintf(got, sizeof got, "%s.%s", type_name(rt), member);
            /* No `fix` (AGENTS.md §6), as below. */
            diag_emit(DIAG_ERROR, E4036, call->start, call->line, call->col,
                      msg,
                      "expected", "a str, array or map receiver",
                      "got", got, (const char *)NULL);
            return;
        }
        /* 127.355: nor does a record.  A record is a bare malloc(nfields *
         * 8) block with no header (llvm.c struct_lit), and the receiver
         * dispatch lowers every member to str, array or map glue: `r.len()`
         * read the length from r[-1], before the allocation, and
         * `r.contains(x)` / `r.slice(a;b)` / `r.indexof(x)` walked the
         * record's slots as a NUL-terminated string.  All four passed
         * --check.  Judged only for a record that declares fields, so an
         * opaque std handle with no declared fields (`$vechandle`, whose
         * receiver calls lower to Vec glue) is left alone. */
        if (rt && rt->kind == TY_STRUCT && rt->field_count > 0) {
            if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
            char msg[640], got[160];
            snprintf(msg, sizeof msg,
                     "no receiver method '%s' on a '%s': a record answers no "
                     "receiver method -- read a field with '.name'%s",
                     member, type_name(rt), note);
            snprintf(got, sizeof got, "%s.%s", type_name(rt), member);
            /* No `fix` (AGENTS.md §6): which field, if any, was meant is not
             * decidable here. */
            diag_emit(DIAG_ERROR, E4036, call->start, call->line, call->col,
                      msg,
                      "expected", "a str, array or map receiver",
                      "got", got, (const char *)NULL);
            return;
        }
        unsigned rk = !rt ? 0u : rt->kind == TY_STR ? RK_S
                    : rt->kind == TY_ARRAY ? RK_A : rt->kind == TY_MAP ? RK_M : 0u;
        char kc = rk == RK_S ? 's' : rk == RK_A ? 'a' : rk == RK_M ? 'm' : 0;
        if (kc && recv_method_on_kind(member, kc) == 0) {
            if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
            char msg[640], got[96];
            const char *kn = rk == RK_S ? "str" : rk == RK_A ? "array" : "map";
            snprintf(msg, sizeof msg,
                     "no receiver method '%s' on a '%s': '.%s' is a receiver "
                     "method of another type, and a '%s' does not answer it%s",
                     member, type_name(rt), member, kn, note);
            snprintf(got, sizeof got, "%s.%s", kn, member);
            /* In general no `fix`: whether the receiver or the member is
             * wrong is not decidable here (AGENTS.md §6).
             *
             * 127.358: one shape is decidable.  `a.concat(b)` where `a` and
             * `b` are both identifiers of the SAME established array type
             * `@T`: array `+` is toke's concatenation (patterns-v0.4,
             * acc-array form b), so `(a+b)` is the one spelling that means
             * what was written, with the type it was written for.  Any other
             * argument (a literal, a call, a different or unknown type) or
             * receiver shape gets no fix: the rewrite would be a guess or
             * would need source spans the AST does not keep. */
            char cfix[320];
            const char *cfixp = NULL;
            if (rk == RK_A && strcmp(member, "concat") == 0 &&
                recv->kind == NODE_IDENT && call->child_count == 2 &&
                call->children[1] && call->children[1]->kind == NODE_IDENT) {
                const Type *bt = recv_value_type(cx, call->children[1]);
                if (bt && bt->kind == TY_ARRAY && rt->elem &&
                    rt->elem->kind != TY_UNKNOWN && types_equal(rt, bt)) {
                    char an[128], bn[128];
                    TOKSTR(an, cx->src, recv);
                    TOKSTR(bn, cx->src, call->children[1]);
                    snprintf(cfix, sizeof cfix, "(%s+%s)", an, bn);
                    cfixp = cfix;
                }
            }
            if (cfixp)
                diag_emit(DIAG_ERROR, E4036, call->start, call->line, call->col,
                          msg,
                          "expected", "a member the receiver's type answers",
                          "got", got, "fix", cfixp, (const char *)NULL);
            else
                diag_emit(DIAG_ERROR, E4036, call->start, call->line, call->col,
                          msg,
                          "expected", "a member the receiver's type answers",
                          "got", got, (const char *)NULL);
            return;
        }
        /* 127.168: `.join` has str glue only.  Both of its lowerings
         * (`arr.join(sep)` → tk_arr_join_w, `sep.join(arr)` → tk_str_join_w)
         * read every element as a char*, so on an @i64 the first element
         * was dereferenced as an address: `@(1;2).join(",")` passed --check
         * and exited 139.  Judged only when the element type is KNOWN and is
         * not str; an unknown element type is left alone. */
        if (strcmp(member, "join") == 0 && (rk == RK_A || rk == RK_S)) {
            const Type *at = NULL;
            if (rk == RK_A) at = rt;
            else if (call->child_count == 2 && call->children[1])
                at = call->children[1]->rtype;
            const Type *et = (at && at->kind == TY_ARRAY) ? at->elem : NULL;
            if (et && et->kind != TY_UNKNOWN && et->kind != TY_STR) {
                if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
                char msg[384], got[96], an[64];
                snprintf(an, sizeof an, "%s", type_name(at));
                snprintf(msg, sizeof msg,
                         "'.join' joins the elements of a '@(str)', but this "
                         "array is a '%s': its elements are not strings", an);
                snprintf(got, sizeof got, "%s", an);
                /* No `fix`: converting each element (and how) is the
                 * program's choice, not a mechanical rewrite. */
                diag_emit(DIAG_ERROR, E4036, call->start, call->line, call->col,
                          msg, "expected", "@(str)", "got", got,
                          (const char *)NULL);
                return;
            }
        }
    }

    int want = recv_method_arity(member);
    if (want < 0) return;                 /* no established arity */
    int actual = call->child_count;       /* the receiver is argument 1 */
    if (actual == want) {
        /* 127.552: and the function value a combinator calls */
        check_combinator_fn_sig(cx, call, member,                     /* 127.714 */
                                judged(cx, recv, recv_value_type(cx, recv)));
        return;
    }
    if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
    recv_arity_error(call, member, want, actual, note);
}

static Type *infer_impl(Ctx *cx, const Node *node);

/*
 * recv_value_type — the checker's type for a method-call receiver, or NULL
 * when it will not judge the receiver.
 *
 * Only an identifier or a string literal is judged.  Other receiver shapes
 * (a call, a field, an index) are left alone: they are either module paths
 * whose handling lives in check_recv_method_call, or expressions this check
 * has no evidence about.
 *
 * infer_impl, not infer: infer() memoises onto node->rtype, and the emitter
 * reads a receiver's rtype to pick glue (recv_is_map / recv_is_array /
 * len_recv_kind).  A CHECK must not change what the emitter does to a
 * program it accepts, so the receiver node is left exactly as it was.
 */
/*
 * stdlib_str_bound (127.176) — 1 when identifier `recv` is bound, by the
 * binding in force, as `let x=alias.member(..)` and the imported interface
 * declares that member's return as exactly `str`.
 *
 * `let t=st.trim(x); t.push(1)` passed --check: stdlib returns are not typed
 * in the checker, so 127.151's member-kind check had no kind to judge.  The
 * emitter tags that binding "$str" from the SAME declaration (llvm.c,
 * tki_declared_tag, 127.80), and its receiver dispatch reads that tag when
 * the node carries no rtype — so a receiver typed here is one the emitter
 * already lowers as a str, and the check and the dispatch cannot disagree.
 * Deliberately narrow:
 *   - only `str`, never `T!E` (not a T) nor collections (the emitter's "@str"
 *     overrides for split/chars/fields/json.keys/values are not modelled);
 *   - only an immutable `let` (a `mut` binding can be re-assigned);
 *   - only for this receiver check: infer() and the node's rtype are not
 *     touched, so codegen of accepted programs cannot move.
 */
static int stdlib_str_bound(Ctx *cx, const Node *recv) {
    if (!recv || recv->kind != NODE_IDENT || !cx->fn_node || !cx->env
        || !cx->env->names) return 0;
    char nb[128]; TOKSTR(nb, cx->src, recv);
    int nlen = (int)strlen(nb);
    if (!nlen || is_param_at(cx, nb, nlen, recv)) return 0;
    if (arm_bind_lookup(cx, nb, nlen, recv)) return 0;   /* 127.195 */
    const Node *bn = find_binding_before(cx->fn_node, cx->src, nb, nlen, recv);
    if (!bn || bn->kind != NODE_BIND_STMT || bn->child_count != 2) return 0;
    const Node *init = bn->children[1];
    if (!init || init->kind != NODE_CALL_EXPR || init->child_count < 1) return 0;
    const Node *callee = init->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1]) return 0;
    char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    char pbuf[256];
    if (alias_shadowed(cx, callee->children[0])) return 0;   /* 127.214 */
    if (!import_module_path(cx, ab, pbuf, sizeof pbuf)) return 0;
    Decl *d = tc_lookup(cx->env->names->module_scope, ab, (int)strlen(ab));
    if (d && d->def_node && d->def_node->kind != NODE_IMPORT) return 0;
    const char *ret = imported_func_ret(cx->env->names, ab, mb);
    return ret && (strcmp(ret, "str") == 0 || strcmp(ret, "$str") == 0);
}

/*
 * std_array_ret (127.230 item 5) — the ARRAY type a std/user interface
 * declares for `alias.member(..)` (a `[T]` return, e.g. `str.bytes` ->
 * `[byte]`), reached directly or through the immutable, un-annotated `let`
 * in force for identifier `n` (or a `mut` one, under std_array_mut_ret's
 * conditions, 127.315); NULL otherwise.
 *
 * stdlib returns are deliberately not typed by call_decl_ret_type (127.66),
 * so `let b=s.bytes("x"); g(b)` -- and `g(s.bytes("x"))` itself -- passed a
 * `[byte]` into a str parameter with no diagnostic, while the annotated
 * `let b:@(byte)=..` form was E4031 (C218).  Like stdlib_str_bound (127.176)
 * this is read by one check only and never stored on a node, so the emitter
 * sees exactly the rtypes it saw before.
 */
/*
 * std_array_mut_ret (127.315) -- std_array_ret through a `mut` binding.
 * `let a=mut.s.split(..); s.len(a)` passed --check and printed 1: the
 * immutable-only rule left a `mut` binding unjudged.  A `mut` binding can be
 * re-assigned, and the checker leaves it untyped, so an assignment of
 * another type is accepted (`a="x"`) and judging by the initialiser alone
 * would be a false E4031.  So a `mut` binding is judged only when
 *   - the binding is the one LEXICALLY in force at the use (tk_binder_at);
 *   - its initialiser is a std [T] (std_array_ret), and
 *   - every assignment to that same binding anywhere in the function is a
 *     std [T] identical to it (tk_type_identical) -- `a=a.append(..)`,
 *     `a=other` or a closure's store all leave it unjudged.
 * Judged, never stored, exactly as for the immutable case.
 */
static Type *std_array_ret(Ctx *cx, const Node *n, int depth);
static int mut_assigns_all_array(Ctx *cx, const Node *node, const Node *bn,
                                 const char *nb, int nlen, const Type *t, int depth) {
    if (!node) return 1;
    if (node->kind == NODE_ASSIGN_STMT && node->child_count == 2 && node->children[0]
        && node->children[0]->kind == NODE_IDENT
        && node->children[0]->tok_len == nlen
        && memcmp(cx->src + node->children[0]->tok_start, nb, (size_t)nlen) == 0
        && tk_binder_at(cx->fn_node, cx->src, node->children[0], nb, nlen, NULL) == bn) {
        Type *at = std_array_ret(cx, node->children[1], depth + 1);
        if (!at || !tk_type_identical(at, t)) return 0;
    }
    for (int i = 0; i < node->child_count; i++)
        if (!mut_assigns_all_array(cx, node->children[i], bn, nb, nlen, t, depth)) return 0;
    return 1;
}
static Type *std_array_mut_ret(Ctx *cx, const Node *bn, const Node *use,
                               const char *nb, int nlen, int depth) {
    if (tk_binder_at(cx->fn_node, cx->src, use, nb, nlen, NULL) != bn) return NULL;
    Type *t = std_array_ret(cx, bn->children[1], depth + 1);
    /* An element type the interface does not state (TY_UNKNOWN anywhere)
     * cannot anchor the check.  127.374: tk_type_has_unknown, not
     * tk_type_identical(t,t), which answers 1 for the same pointer. */
    if (!t || tk_type_has_unknown(t)) return NULL;
    return mut_assigns_all_array(cx, cx->fn_node, bn, nb, nlen, t, depth) ? t : NULL;
}

static Type *std_array_ret(Ctx *cx, const Node *n, int depth) {
    if (!n || depth > 2 || !cx->env || !cx->env->names) return NULL;
    if (n->kind == NODE_IDENT) {
        if (!cx->fn_node) return NULL;
        char nb[128]; TOKSTR(nb, cx->src, n);
        int nlen = (int)strlen(nb);
        if (!nlen || is_param_at(cx, nb, nlen, n)) return NULL;
        if (arm_bind_lookup(cx, nb, nlen, n)) return NULL;
        const Node *bn = find_binding_before(cx->fn_node, cx->src, nb, nlen, n);
        if (!bn || bn->child_count != 2) return NULL;
        if (bn->kind == NODE_MUT_BIND_STMT) return std_array_mut_ret(cx, bn, n, nb, nlen, depth);
        if (bn->kind != NODE_BIND_STMT) return NULL;
        return std_array_ret(cx, bn->children[1], depth + 1);
    }
    if (n->kind != NODE_CALL_EXPR || n->child_count < 1) return NULL;
    const Node *callee = n->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1]) return NULL;
    char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    char pbuf[256];
    if (alias_shadowed(cx, callee->children[0])) return NULL;
    if (!import_module_path(cx, ab, pbuf, sizeof pbuf)) return NULL;
    Decl *d = tc_lookup(cx->env->names->module_scope, ab, (int)strlen(ab));
    if (d && d->def_node && d->def_node->kind != NODE_IMPORT) return NULL;
    const char *ret = imported_func_ret(cx->env->names, ab, mb);
    if (!ret || ret[0] != '[' || strchr(ret, '!')) return NULL;
    Type *t = tki_compound_type(cx, ret, strlen(ret), 0);
    return (t && t->kind == TY_ARRAY) ? t : NULL;
}

/*
 * std_scalar_ret (127.232 item 1) — the scalar return type an imported
 * interface DECLARES for `alias.member(..)`: a hand-written record (not
 * `"gen":"abi"`, whose `i64` is a placeholder -- 127.220 item 5), not an
 * error union, spelled as a toke scalar.  NULL otherwise.
 */
static Type *std_scalar_ret_impl(Ctx *cx, const Node *call, int any_width);
static Type *std_scalar_ret(Ctx *cx, const Node *call) {
    return std_scalar_ret_impl(cx, call, 0);
}
static Type *std_scalar_ret_any(Ctx *cx, const Node *call) {
    return std_scalar_ret_impl(cx, call, 1);
}
static Type *std_scalar_ret_impl(Ctx *cx, const Node *call, int any_width) {
    if (!call || call->kind != NODE_CALL_EXPR || call->child_count < 1
        || !cx->env || !cx->env->names) return NULL;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1]) return NULL;
    char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    char pbuf[256];
    if (alias_shadowed(cx, callee->children[0])) return NULL;
    if (!import_module_path(cx, ab, pbuf, sizeof pbuf)) return NULL;
    Decl *d = tc_lookup(cx->env->names->module_scope, ab, (int)strlen(ab));
    if (d && d->kind != DECL_IMPORT_ALIAS) return NULL;
    const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
    if (!f || f->abi_ret || f->okret || !f->ret || strchr(f->ret, '!')) return NULL;
    Type *t = tki_scalar_type(cx->env->arena, f->ret);
    if (!t || t->kind == TY_VOID) return NULL;
    /* 138.3: only returns whose spelling says something about the
     * REPRESENTATION.  A `u64` / narrow-integer return is an i64 slot whose
     * width claim the ABI does not honour (str.len is `u64`); adopting it
     * turned `let plen=mut.s.len(x); plen=j` into E4031 in 15 corpus records
     * and added ~670 W1001s on `s.len(x) as i64`, all on working code. */
    if (!any_width && t->kind != TY_STR && t->kind != TY_BOOL && t->kind != TY_F64
        && t->kind != TY_F32 && t->kind != TY_I64) return NULL;
    return t;
}

/* 127.304: an annotated scalar `let` (str, bool, a number) bound straight
 * from a std call whose typed (not `"gen":"abi"`) record declares a RECORD
 * or a `T!E` union.  stdlib results are not adopted as binding types
 * (127.66), so `let s:str=json.at(o;"a")` (`jsonval!jsonerr`) and
 * `let s:str=json.newobj()` (`jsonval`) were clean and printed a pointer.
 * A user `T!E` call into a `T` let is already E4031; this is that rule for
 * the declared std return.  Returns the spelling to report, or NULL. */
static const char *std_nonscalar_ret(Ctx *cx, const Node *call, char *buf, size_t bsz) {
    if (!call || call->kind != NODE_CALL_EXPR || call->child_count < 1
        || !cx->env || !cx->env->names) return NULL;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || callee->children[0]->kind != NODE_IDENT
        || !callee->children[1]) return NULL;
    char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    char pbuf[256];
    if (alias_shadowed(cx, callee->children[0])) return NULL;
    const char *mpath = import_module_path(cx, ab, pbuf, sizeof pbuf);
    if (!mpath || strncmp(mpath, "std.", 4) != 0) return NULL;
    Decl *d = tc_lookup(cx->env->names->module_scope, ab, (int)strlen(ab));
    if (d && d->kind != DECL_IMPORT_ALIAS) return NULL;
    const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
    if (!f || f->abi_ret || f->internal) return NULL;
    if (f->okret && f->okret[0]) {
        snprintf(buf, bsz, "%s!%s", f->okret, f->errty ? f->errty : "?");
        return buf;
    }
    if (!f->ret || !f->ret[0]) return NULL;
    /* a std record spells its union inline: "return":"jsonval!jsonerr" */
    if (strchr(f->ret, '!')) { snprintf(buf, bsz, "%s", f->ret); return buf; }
    Type *t = tki_compound_type(cx, f->ret, strlen(f->ret), 0);
    if (!t || t->kind != TY_STRUCT || tki_arg_class(t) != 6) return NULL;
    snprintf(buf, bsz, "%s", f->ret);
    return buf;
}

/*
 * slot_union_base (127.244) -- a slot error union used as the BASE of a
 * field read or a subscript (`m.get("k").len`, `mm.get("k").get(0)`) is
 * read as the type it had before (slot_lower), so the access is typed --
 * and lowered -- exactly as it was.  Not judged yet.  Its repairs type a
 * compound value since 127.320 (`getor`, map_getor_type) and 127.322 (the
 * `$ok` binding, mt_ok_payload_type), which judging this form needed first.
 * Any other base is returned unchanged.
 */
/* MAP_LOOKUP_ERR (127.602) -- the error-type name map_get_union gives a map
 * lookup's union; compared by address, so no std `$err` record matches. */


static Type *slot_union_base(Type *t) {
    return (t && t->slot_lower) ? t->slot_lower : t;
}

/*
 * union_access_base (127.602) -- the base of a field read (`y.len`, `p.x`)
 * or a subscript (`y.get(0)`) that is an error union `T!E` -- a user `T!E`
 * call, a std `T!E` call (yaml.fromjson, json.at), a map lookup, in place
 * or through a `let` -- reads the value of a fallible result: on a failure
 * it read the zero filler, so `let y=yaml.fromjson(s); y.len` checked clean
 * and printed 0 for refused input.  E4031 (union_value_use, the 127.323
 * rule and message; no `fix`, register 1.1), then the access is typed --
 * and lowered -- on the union's value type exactly as before
 * (slot_union_base), so one root cause draws one diagnostic and the rest of
 * the expression is still checked.  `what` names the access.
 *
 * A map lookup (`m.get(k).len`, `mm.get(k).get(i)`, map_get_union) is the
 * same defect and is NOT judged here yet: its in-tree uses include the
 * canonical fixture patterns/coll-group-by/a.tk, which toke-tokenizer's
 * must-merge list is pinned to (check_mustmerge_pins.py), and re-deriving
 * that list is tokenizer work held by Epic 140.  Story 127.610 owns it; it
 * stays as 127.244 typed it (slot_union_base).
 */
static Type *union_access_base(Ctx *cx, const Node *at, Type *t,
                               const char *what) {
    if (t && t->kind == TY_ERROR_TYPE && t->name != MAP_LOOKUP_ERR) {
        union_value_use(cx, at, t, NULL, what);
        if (t->slot_lower) return t->slot_lower;
        return t->elem ? t->elem : t;
    }
    return slot_union_base(t);
}

/*
 * std_slot_union (127.319) -- the error union `T!E` a typed std record
 * declares for `alias.member(..)` (str.toint -> `i64!parseerr`, json.at ->
 * `jsonval!jsonerr`, file.read -> `str!fileerr`), or NULL.  Owner decision
 * 127.30 ("return error unions") and register 1.1 (a) 2026-11-15: these
 * report failure on the runtime's error slot, and the checker judges them as
 * it judges a user `T!E` -- a use of the result as a plain `T` is E4031.  The
 * checker left them TY_UNKNOWN (127.66), so `str.toint("x")+1` checked clean
 * and evaluated the zero filler on a failure.
 *
 * Built as the 127.244 map lookup is: its `slot_lower` (TY_UNKNOWN, what the
 * node was before) is what infer() stores as the node's rtype, so the
 * emitter lowers every accepted program exactly as it did.  T is the
 * record's spelling when tki_compound_type can read it, else unknown; it is
 * reported, and reaches a consumer only through slot_lower (`!`, an `mt`
 * payload keeps its 127.180 typing).  Same gate as std_nonscalar_ret: a std
 * module alias, not shadowed, a typed (not "gen":"abi") public record.
 */
/* std_union_of (127.319) -- the union for a record's return spelling `T!E`
 * (`rb`, cut at the '!' in place), whose slot_lower is `lower` (TY_UNKNOWN
 * when NULL).  T is read by tki_compound_type after two spellings it does
 * not take are normalised: the `$` sigil (template.tki's `$str!$tmplerr`,
 * `$tmpl!$tmplerr`) and `@(..)` for an array (file.readbytes `@(byte)`,
 * ocr's `@(ocrrun)`), read as `[..]`.  Without them T was unknown and the
 * diagnostic's machine-readable `got` read '?!$tmplerr'.  A T it still
 * cannot read (a dotted `llm.llmresp`) stays unknown and is reported '?'. */
static Type *std_union_of(Ctx *cx, char *rb, Type *lower) {
    char *bang = rb ? strchr(rb, '!') : NULL;
    if (!bang) return NULL;              /* a record, not a union */
    *bang = '\0';
    Arena *A = cx->env->arena;
    Type *u = mk_type(A, TY_ERROR_TYPE);
    if (!u) return NULL;
    char tb[192]; size_t tn = 0;
    int ap[16]; int apn = 0;             /* 1 = this '(' opened an `@(` array */
    for (const char *p = rb; *p && tn + 1 < sizeof tb; p++) {
        if (*p == '$') continue;
        if (p[0] == '@' && p[1] == '(') {
            if (apn < 16) ap[apn++] = 1;
            tb[tn++] = '['; p++; continue;
        }
        if (*p == '(') { if (apn < 16) ap[apn++] = 0; tb[tn++] = '('; continue; }
        if (*p == ')') {
            int arr = apn > 0 ? ap[--apn] : 0;
            tb[tn++] = arr ? ']' : ')'; continue;
        }
        tb[tn++] = *p;
    }
    tb[tn] = '\0';
    Type *ok = tn ? tki_compound_type(cx, tb, tn, 0) : NULL;
    u->elem = ok ? ok : mk_type(A, TY_UNKNOWN);
    u->name = ty_intern(A, bang[1] ? bang + 1 : "?");
    u->slot_lower = lower ? lower : mk_type(A, TY_UNKNOWN);
    return u;
}

static Type *std_slot_union(Ctx *cx, const Node *call) {
    char rb[192];
    /* str.substr is read from its std.tki record like any other T!E since
     * 127.493 typed it (127.475 special-cased the old gen:abi placeholder). */
    if (!std_nonscalar_ret(cx, call, rb, sizeof rb)) return NULL;
    return std_union_of(cx, rb, NULL);
}

/*
 * sc_iface_type (127.571) -- the result type of a task's call `alias.f(..)`
 * from the interface it was imported with, or NULL.
 *
 * A direct call of another module's function is often left untyped here (see
 * call_decl_ret_type) and the emitter reads its result off the callee's own
 * record.  A handle has no callee to ask: its type is all that `h()` is read
 * by, and all that E4084 knows a fallible task by.  Left unknown,
 * `let h=sc lib.f(0)` with `f():str!$e` was a handle sc():?, whose failure
 * nothing required to be read and whose result was read as an integer.  So
 * for a task -- and only there, so no direct call's typing moves -- the
 * declared spelling is read in full: scalars, collections, records, sums and
 * `T!E`.  A `"gen":"abi"` record states a toke type only when it says `str`.
 */
static const Type *recv_method_recv(Ctx *cx, const Node *call, char member[128]);
static Type *sc_iface_spelled(Ctx *cx, const char *sp, size_t len) {
    if (len == 4 && !memcmp(sp, "void", 4)) return mk_type(cx->env->arena, TY_VOID);
    Type *t = tki_compound_type(cx, sp, len, 0);
    if (t) return t;
    char nb[128];
    if (len == 0 || len >= sizeof nb) return NULL;
    memcpy(nb, sp, len); nb[len] = '\0';
    t = imported_sum_param_type(cx, nb);
    return t ? t : std_record_array_type(cx, nb, 0);
}
static Type *sc_iface_type(Ctx *cx, const Node *call) {
    if (!call || call->kind != NODE_CALL_EXPR || call->child_count < 1) return NULL;
    const Node *cal = call->children[0];
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2 || !cal->children[0]
        || cal->children[0]->kind != NODE_IDENT || !cal->children[1]
        || alias_shadowed(cx, cal->children[0])) return NULL;
    char ab[128]; TOKSTR(ab, cx->src, cal->children[0]);
    char mb[128]; TOKSTR(mb, cx->src, cal->children[1]);
    const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
    if (!f) return NULL;
    /* An abi record's i64 is any one-word value; its `str` is a C string. */
    if (f->abi_ret) return f->ret && !strcmp(f->ret, "str") ? mk_type(cx->env->arena, TY_STR) : NULL;
    const char *ok = f->okret && f->okret[0] ? f->okret : f->ret;
    if (!ok || !ok[0]) return NULL;
    const char *bang = strchr(ok, '!');
    size_t okl = bang ? (size_t)(bang - ok) : strlen(ok);
    const char *err = f->errty && f->errty[0] ? f->errty : bang ? bang + 1 : NULL;
    Type *t = sc_iface_spelled(cx, ok, okl);
    if (!err) return t;
    Type *u = mk_type(cx->env->arena, TY_ERROR_TYPE);
    if (!u) return NULL;
    u->elem = t ? t : mk_type(cx->env->arena, TY_UNKNOWN);
    u->name = ty_intern(cx->env->arena, err);
    return u;
}
/* The members recv_method_result_type leaves untyped because a direct call
 * needs no type for them: what the lowering returns, for a task's handle. */
static Type *sc_recv_type(Ctx *cx, const Node *call) {
    char m[128];
    const Type *rt = recv_method_recv(cx, call, m);
    if (!rt || (rt->kind != TY_ARRAY && rt->kind != TY_MAP && rt->kind != TY_STR)) return NULL;
    Arena *A = cx->env->arena;
    if (!strcmp(m, "contains")) return mk_type(A, TY_BOOL);
    if (!strcmp(m, "indexof") || !strcmp(m, "len")) return mk_type(A, TY_I64);
    if (!strcmp(m, "set") && rt->kind != TY_STR) return (Type *)rt;
    if (!strcmp(m, "keys") && rt->kind == TY_MAP && rt->elem) {
        Type *at = mk_type(A, TY_ARRAY);
        if (at) at->elem = rt->elem;
        return at;
    }
    return NULL;
}
/* Is every part of a task's result type that its read depends on known? */
static int sc_result_known(const Type *t) {
    if (t && t->kind == TY_ERROR_TYPE) t = t->elem;
    if (!t || t->kind == TY_UNKNOWN) return 0;
    if (t->kind == TY_ARRAY) return sc_result_known(t->elem);
    if (t->kind == TY_MAP)
        return sc_result_known(t->elem) && t->field_count > 0 && sc_result_known(t->field_types[0]);
    return 1;
}

/*
 * std_get_union (127.319) -- `args.get(i)` / `env.get(k)`: a one-argument
 * `alias.get(x)` on a std module alias parses as an index expression, not a
 * call, so std_slot_union never sees it.  The same union, from the module's
 * `get` record (args.get `str!argserr`, env.get `str!enverr`), or NULL.
 */
static Type *std_get_union(Ctx *cx, const char *alias) {
    const ImportedFunc *f = imported_func_lookup(cx->env->names, alias, "get");
    if (!f || f->abi_ret || f->internal) return NULL;
    char rb[192];
    if (f->okret && f->okret[0])
        snprintf(rb, sizeof rb, "%s!%s", f->okret, f->errty ? f->errty : "?");
    else if (f->ret && strchr(f->ret, '!')) snprintf(rb, sizeof rb, "%s", f->ret);
    else return NULL;
    return std_union_of(cx, rb, NULL);
}

/*
 * recv_slot_union (127.462) -- the receiver spelling of a fallible std
 * function, or NULL.  `t.slice(a;b)`, `t.substr(a;b)` and `t.substring(a;b)`
 * on a str value lower to tk_str_slice_w (tk_str_substr_w calls it): the
 * glue `str.slice(t;a;b)` lowers to, which reports failure on the error slot
 * (127.241) -- `mt t.slice(2;9){..}` takes the $err arm.  The module form is
 * the union `str!$sliceerr` (127.319), so the receiver form is the same
 * union and is judged in the same positions; the checker typed it a plain
 * str (127.364), so `io.println(t.slice(2;9))` checked clean and printed the
 * null filler, and rewriting `str.slice(t;a;b)` to `t.slice(a;b)` silenced
 * E4031.  Only an ESTABLISHED str receiver (recv_method_result_type answers
 * str): an array's `.slice` lowers to tk_arr_slice_w, which clamps and
 * cannot fail, and an unknown receiver stays unjudged as before.  Its
 * slot_lower is that str, the type the node had, so codegen does not move.
 * The error type is str.slice's record (`str!sliceerr`, stdlib/str.tki);
 * C1832 pins the two spellings to the same `got`.
 */
static Type *recv_slot_union(Ctx *cx, const Node *call) {
    if (!call || call->kind != NODE_CALL_EXPR || call->child_count < 1) return NULL;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[1]) return NULL;
    char mb[64]; TOKSTR(mb, cx->src, callee->children[1]);
    if (strcmp(mb, "slice") != 0 && strcmp(mb, "substr") != 0
        && strcmp(mb, "substring") != 0) return NULL;
    Type *rt = recv_method_result_type(cx, call);
    /* 127.475: and a str FIELD or array ELEMENT receiver (`p.name.slice(..)`
     * on a `name:$str` field, `xs.get(0).slice(..)` on an `@($str)`), which
     * recv_value_type does not establish but lowers to the same glue.  The
     * receiver's own type is inferred (memoised; the 127.226 block already
     * infers a field receiver) -- only for these three members, so no other
     * receiver method gains checks.  An import-alias path (`lib.c.slice`) is
     * a module member, not a value, and is left alone. */
    if (!rt) {
        const Node *recv = callee->children[0];
        if (recv && (recv->kind == NODE_FIELD_EXPR || recv->kind == NODE_INDEX_EXPR)
            && recv->child_count >= 2 && recv->children[0]) {
            const Node *b = recv->children[0];
            int is_mod = 0;
            if (b->kind == NODE_IDENT && !alias_shadowed(cx, b)) {
                char ab[128]; TOKSTR(ab, cx->src, b);
                char pb[256];
                if (import_module_path(cx, ab, pb, sizeof pb)) is_mod = 1;
            }
            if (!is_mod && b->kind != NODE_TYPE_IDENT) {
                Type *vt = recv->rtype ? recv->rtype : infer(cx, recv);
                if (vt && vt->kind == TY_STR) rt = vt;
            }
        }
    }
    if (!rt || rt->kind != TY_STR) return NULL;
    char rb[32]; snprintf(rb, sizeof rb, "str!sliceerr");
    return std_union_of(cx, rb, rt);
}

/*
 * union_value_use (127.323) -- E4031 for an error union `T!E` (a user
 * fallible call, a map lookup, a std `T!E` call) read as its value in a
 * position no other rule judges: an if/lp condition, the operand of `!`, a
 * string interpolation, a std-call argument, an assignment to a `mut`
 * binding, the operand of an `as` cast, each operand of a comparison.  Each
 * of these took the zero filler on a failure (the defect
 * 127.30 removed), or printed it.  Returns 1 when `t` is a union (reported
 * or not -- the caller treats the value as unusable).
 *
 * No `fix` (register 1.1, owner 2026-11-15): an `mt` with $ok/$err arms, a
 * `!` in a fallible function and `getor` on a map are all repairs, and the
 * value an `$err` arm should yield is the program's to choose -- a filler
 * is never offered.
 */
static int union_value_use(Ctx *cx, const Node *at, const Type *t,
                           const char *exp, const char *where) {
    if (!t || t->kind != TY_ERROR_TYPE || !at) return 0;
    if (!tc_first_report(cx, at) || !tc_can_emit(cx)) return 1;
    char msg[512], got[200], ex[200];
    snprintf(got, sizeof got, "%s", type_name(t));
    if (exp) snprintf(ex, sizeof ex, "%s", exp);
    else if (t->elem && t->elem->kind != TY_UNKNOWN)
        snprintf(ex, sizeof ex, "%s", type_name(t->elem));
    else snprintf(ex, sizeof ex, "a value");
    int q = exp || (t->elem && t->elem->kind != TY_UNKNOWN);
    snprintf(msg, sizeof msg,
             "type mismatch: expected %s%s%s, got '%s' -- %s reads the value "
             "of a fallible result; unwrap it first ('mt' with $ok/$err arms, "
             "or '!' in a fallible function)",
             q ? "'" : "", ex, q ? "'" : "", got, where);
    diag_emit(DIAG_ERROR, E4031, at->start, at->line, at->col, msg,
              "expected", ex, "got", got, (const char *)NULL);
    return 1;
}

/*
 * std_call_union_args (127.323) -- a union passed as an argument of a std
 * call: a module call (`str.fromint(g())`, `io.println(str.slice(s;0;1))`)
 * or a value-receiver method, which lowers to std glue (`xs.join(..)`).  The
 * glue reads the slot's value, so a failure passed the zero filler (or a
 * null str) on.  check_tki_arg_types judges a `str` parameter by the stored
 * rtype, which for a std or map union is its slot_lower; the types the
 * arguments were inferred with (`ats`) are the unions.  A user-module call
 * (`lib.f(x)`) is not a std call and is left to check_user_fn_args.
 * `skip` is set when another check already reported on this call.
 */
static void std_call_union_args(Ctx *cx, const Node *call, Type *const *ats,
                                int nats, int skip) {
    if (skip || !call || call->child_count < 2) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || !callee->children[1]) return;
    char what[300];
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    const Node *base = callee->children[0];
    if (base->kind == NODE_IDENT && !alias_shadowed(cx, base)) {
        char ab[128]; TOKSTR(ab, cx->src, base);
        char pbuf[256];
        const char *mpath = import_module_path(cx, ab, pbuf, sizeof pbuf);
        if (mpath && strncmp(mpath, "std.", 4) != 0) return;   /* user module */
        if (mpath) snprintf(what, sizeof what, "'%s.%s'", ab, mb);
        else snprintf(what, sizeof what, "the method '.%s'", mb);
    } else if (base->kind == NODE_TYPE_IDENT) {
        return;
    } else snprintf(what, sizeof what, "the method '.%s'", mb);
    for (int i = 1; i < call->child_count && i - 1 < nats; i++) {
        char where[400];
        snprintf(where, sizeof where, "argument %d of %s", i, what);
        union_value_use(cx, call->children[i], ats[i - 1], NULL, where);
    }
}

/* fn_node_returns_union (127.323) -- the function or closure `fn` declares
 * an error-union return (`f=k():i64!$e`): its return spec has the `!E`
 * child.  Structural, so it resolves no type and emits nothing. */
static int fn_node_returns_union(const Node *fn) {
    if (!fn) return 0;
    for (int i = 0; i < fn->child_count; i++) {
        const Node *ch = fn->children[i];
        if (ch && ch->kind == NODE_RETURN_SPEC) return ch->child_count >= 2;
    }
    return 0;
}

/*
 * union_bind_consumed (127.323) -- 1 when the `mut` binding `lb` (named
 * `nm`) is consumed as the union it may hold somewhere in the function: it
 * is an `mt` scrutinee, the operand of a postfix `!`, or the value of a `<`
 * from a function (or closure) whose return type is a union, in place or as
 * a branch or arm of it (127.756).  135.16a
 * (C067) made `let r=mut.0; r=s.toint(x); mt r{..}` match on the assigned
 * call's channel, so a union assigned into such a binding is consumed
 * soundly and the assignment is not judged.  A copy (`let z=r`, `z=r`, in
 * place or as a branch) counts when z is so consumed: z carries r's error
 * (127.725, 127.736).  Nothing else counts: a bare `r;`, an arm value, an argument or an operand read the
 * value (the filler on a failure).  Flow-insensitive.  The other reads of
 * an exempted binding are NOT judged: a read before the assignment (C067's
 * `if(q>100){q=s.toint(..)}` guard) is a plain value, so a flow-insensitive
 * read rule rejects correct programs -- an owner question (127.323).
 */
/* 127.756: does `n` yield the binding `lb`, itself or as a branch of an `if`
 * or an arm of an `mt`?  `<if(c){r}el{bad(0)}` returns r's union as `<r`
 * does. */
static int yields_binding(Ctx *cx, const Node *n, const Node *lb, const char *nm, int nl) {
    if (!n) return 0;
    if (n->kind == NODE_IDENT)
        return ident_same(n, cx->src, nm, nl)
            && tk_binder_at(cx->fn_node, cx->src, n, nm, nl, NULL) == lb;
    if (n->kind == NODE_IF_STMT)
        for (int i = 1; i < n->child_count && i < 3; i++) {
            const Node *b = n->children[i];
            if (yields_binding(cx, b && b->kind == NODE_IF_STMT ? b : if_branch_tail_expr(b),
                               lb, nm, nl)) return 1;
        }
    if (n->kind == NODE_MATCH_STMT)
        for (int i = 1; i < n->child_count; i++) {
            const Node *a = n->children[i];
            if (a && a->kind == NODE_MATCH_ARM && a->child_count > 2
                && yields_binding(cx, a->children[2], lb, nm, nl)) return 1;
        }
    return 0;
}
/* The bindings already asked about: `a=b;b=a` ends, and each is read once. */
typedef struct { const Node **b; int n, cap; } CopySeen;   /* 127.769: any number */
static int union_bind_consumed(Ctx *cx, const Node *lb, const char *nm, int nl, CopySeen *seen);
/* 127.736: `n` binds or assigns another local to what `lb` holds; that local. */
static const Node *copied_to(Ctx *cx, const Node *n, const Node *lb, const char *nm, int nl) {
    const int binds = n->kind == NODE_BIND_STMT || n->kind == NODE_MUT_BIND_STMT;
    if ((!binds && !node_assigns(n)) || n->child_count != 2 || !n->children[0]
        || n->children[0]->kind != NODE_IDENT
        || !yields_binding(cx, n->children[1], lb, nm, nl)) return NULL;
    if (binds) return n;
    char an[256]; TOKSTR(an, cx->src, n->children[0]);
    const Node *b = tk_binder_at(cx->fn_node, cx->src, n->children[0], an, (int)strlen(an), NULL);
    return b && (b->kind == NODE_BIND_STMT || b->kind == NODE_MUT_BIND_STMT) ? b : NULL;
}
static int union_bind_consumed_rec(Ctx *cx, const Node *n, const Node *lb,
                                   const char *nm, int nl, int ret_union, CopySeen *seen) {
    if (!n) return 0;
    const Node *copy = copied_to(cx, n, lb, nm, nl);
    if (copy && copy != lb) {
        char cn[256]; TOKSTR(cn, cx->src, copy->children[0]);
        if (union_bind_consumed(cx, copy, cn, (int)strlen(cn), seen)) return 1;
    }
    if (n->kind == NODE_CLOSURE) {
        /* 127.725: a closure captures the value, so it consumes no union but
         * one bound inside it */
        if (!node_contains(n, lb)) return 0;
        ret_union = fn_node_returns_union(n);
    }
    for (int i = 0; i < n->child_count; i++) {
        const Node *c = n->children[i];
        if (!c) continue;
        if (c->kind == NODE_IDENT && ident_same(c, cx->src, nm, nl)) {
            int by_union =
                   (n->kind == NODE_MATCH_STMT && i == 0)
                || (n->kind == NODE_PROPAGATE_EXPR && i == 0)
                || (n->kind == NODE_RETURN_STMT && ret_union);
            if (by_union
                && tk_binder_at(cx->fn_node, cx->src, c, nm, nl, NULL) == lb)
                return 1;
            continue;
        }
        if ((c->kind == NODE_IF_STMT || c->kind == NODE_MATCH_STMT)
            && (((n->kind == NODE_MATCH_STMT || n->kind == NODE_PROPAGATE_EXPR) && i == 0)
                || (n->kind == NODE_RETURN_STMT && ret_union))
            && yields_binding(cx, c, lb, nm, nl)) return 1;
        if (union_bind_consumed_rec(cx, c, lb, nm, nl, ret_union, seen)) return 1;
    }
    return 0;
}
static int union_bind_consumed(Ctx *cx, const Node *lb, const char *nm, int nl, CopySeen *seen) {
    for (int i = 0; i < seen->n; i++) if (seen->b[i] == lb) return 0;
    if (seen->n == seen->cap) {
        int nc = seen->cap ? seen->cap * 2 : 32;
        const Node **v = (const Node **)arena_alloc(cx->env->arena, nc * (int)sizeof *v);
        if (!v) return 0;
        if (seen->n) memcpy(v, seen->b, (size_t)seen->n * sizeof *v);
        seen->b = v; seen->cap = nc;
    }
    seen->b[seen->n++] = lb;
    return union_bind_consumed_rec(cx, cx->fn_node, lb, nm, nl,
                                   fn_node_returns_union(cx->fn_node), seen);
}

/*
 * map_get_union (127.244) -- `m.get(k)` on a map `@(K:V)` is fallible
 * (semantics.md 10.1): `V!$err`, judged like a user `T!E`; its slot_lower
 * is V, the type the lookup had before.
 */
static Type *map_get_union(Ctx *cx, Type *v) {
    Arena *A = cx->env->arena;
    Type *u = mk_type(A, TY_ERROR_TYPE);
    if (!u) return v;
    u->elem = v;
    u->name = MAP_LOOKUP_ERR;   /* 127.602: union_access_base tells it apart */
    u->slot_lower = v;
    return u;
}

static const Type *recv_value_type(Ctx *cx, const Node *recv) {
    if (!recv) return NULL;
    /* 127.358: a CALL receiver (`mk().concat(b)`, `a.concat(b).concat(d)`)
     * is judged by the type the call site already inferred for it (infer_impl
     * infers a call receiver before this runs; nothing is re-inferred here).
     * Only a proven str, array or map is returned: those are the kinds the
     * per-kind table judges, and the emitter's kind tests read this same
     * rtype.  A scalar-typed call result is NOT judged -- a stdlib handle
     * (a Vec, a json value) is declared i64 and does answer receiver methods
     * -- and an unknown one stays unjudged, as for every other receiver. */
    if (recv->kind == NODE_CALL_EXPR) {
        const Type *ct = recv->rtype;
        if (ct && (ct->kind == TY_STR || ct->kind == TY_ARRAY ||
                   ct->kind == TY_MAP)) return ct;
        return NULL;
    }
    /* 127.168: an array or map LITERAL is as proven a receiver as a string
     * literal — `@(1;2;3).replace(1;2)` passed --check and exited 139 because
     * only identifiers and string literals were judged.  The emitter's kind
     * tests read a literal's shape directly (expr_struct_type "@…" /
     * NODE_MAP_LIT), so they agree with the checker here too. */
    if (recv->kind != NODE_IDENT && recv->kind != NODE_STR_LIT &&
        recv->kind != NODE_ARRAY_LIT && recv->kind != NODE_MAP_LIT) return NULL;
    const Type *t = infer_impl(cx, recv);
    if ((!t || t->kind == TY_UNKNOWN) && stdlib_str_bound(cx, recv))
        return mk_type(cx->env->arena, TY_STR);             /* 127.176 */
    if (!t || t->kind == TY_UNKNOWN) return NULL;
    return t;
}

/*
 * recv_result_on (127.364, 127.371) — what receiver method `member` returns
 * on a receiver of the ESTABLISHED type `rt`, or NULL for a member whose
 * result is not modelled.  Each answer is the type the lowering returns
 * (llvm.c's receiver dispatch and its expr_struct_type tags):
 *   array .slice / .sort / .filter -> the receiver's own @T (tk_arr_slice_w,
 *         tk_arr_sort, tk_arr_filter copy the elements; the emitter tags the
 *         result from the receiver, 127.11);
 *   array .join -> str (tk_arr_join_w; the emitter's "$str" list);
 *   str .slice / .concat / .trim / .upper / .lower / .replace / .substr /
 *       .sub / .substring / .join -> str (std.str signatures; tk_str_sub_w is
 *       replace, substring is tk_str_substr_w; `sep.join(arr)` is
 *       tk_str_join_w; all in the emitter's "$str" list);
 *   str .split / .chars / .fields -> @str (std.str `split(..):@$str`;
 *       tk_str_chars_w / tk_str_fields_w build arrays of strings; the
 *       emitter's "@str" list).
 * `.map` needs its argument, so recv_map_result_type (127.550) answers it;
 * `.reduce` / `.fold` likewise, recv_reduce_result_type (127.551).
 */
static Type *recv_result_on(Ctx *cx, const Type *rt, const char *member) {
    if (!rt || !member) return NULL;
    Arena *A = cx->env->arena;
    if (rt->kind == TY_ARRAY) {
        if (strcmp(member, "slice") == 0 || strcmp(member, "sort") == 0
            || strcmp(member, "filter") == 0) return (Type *)rt;
        if (strcmp(member, "join") == 0) return mk_type(A, TY_STR);
        return NULL;
    }
    if (rt->kind == TY_STR) {
        static const char *const str_same[] = {
            "slice", "concat", "trim", "upper", "lower", "replace", "substr",
            "sub", "substring", "join", NULL
        };
        for (int i = 0; str_same[i]; i++)
            if (strcmp(member, str_same[i]) == 0) return mk_type(A, TY_STR);
        if (strcmp(member, "split") == 0 || strcmp(member, "chars") == 0
            || strcmp(member, "fields") == 0) {
            Type *at = mk_type(A, TY_ARRAY);
            if (!at) return NULL;
            at->elem = mk_type(A, TY_STR);
            return at->elem ? at : NULL;
        }
    }
    return NULL;
}

/*
 * recv_map_result_type (127.550) -- `xs.map(f)` on an ESTABLISHED array is an
 * array of f's RETURN type, or NULL when that is not known.
 *
 * Unmodelled, `@(1.5;2.5).map(&dbl)` with dbl:(f64):f64 had no type, and the
 * emitter's fallback tag called it @i64, so `j.enc(..)` and `"\(d0)"` on its
 * elements printed the doubles' bit patterns (4613937818241073152 for 3.0)
 * although tk_arr_map stored the right values (127.548's adapter).  The
 * function value's signature is read the way a call through it is judged:
 * `&f` of a module function (func_ref_sig), a closure literal with a declared
 * return (params_sig; one without has no stated type and stays unmodelled),
 * a local or parameter holding a function value (fnval_binding /
 * fnval_bind_sig: `let g=&f`, `p:(i64):f64`), or the argument's own rtype.
 * Only a one-parameter signature whose return is fully known, not void and
 * not an error union is modelled (a fallible callee has no element value to
 * store); anything else is left as it was.  The element is the declared
 * return itself -- tk_arr_map stores what the adapter widened from it, the
 * same slot an @T of that T holds.
 */
static Type *recv_map_fn_sig(Ctx *cx, const Node *a) {
    if (!a) return NULL;
    Type *sig = NULL;
    if (a->kind == NODE_FUNC_REF) sig = func_ref_sig(cx, a);
    else if (a->kind == NODE_CLOSURE) sig = params_sig(cx, a, 1);
    else if (a->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, a);
        sig = b ? fnval_bind_sig(cx, b, 0) : NULL;
    }
    if (!func_has_sig(sig) && func_has_sig(a->rtype)) sig = a->rtype;
    return func_has_sig(sig) ? sig : NULL;
}
static Type *recv_map_result_type(Ctx *cx, const Type *rt, const Node *call) {
    if (!rt || rt->kind != TY_ARRAY || !call || call->child_count != 2) return NULL;
    Type *sig = recv_map_fn_sig(cx, call->children[1]);
    if (!sig || sig->field_count != 1) return NULL;
    Type *ret = sig->elem;
    if (!ret || ret->kind == TY_VOID || ret->kind == TY_ERROR_TYPE
        || tk_type_has_unknown(ret)) return NULL;
    Type *at = mk_type(cx->env->arena, TY_ARRAY);
    if (!at) return NULL;
    at->elem = ret;
    return at;
}
/*
 * recv_reduce_result_type (127.551) -- `xs.reduce(init;f)` / `xs.fold(init;f)`
 * on an ESTABLISHED array is f's declared RETURN type, or NULL when that is
 * not known.
 *
 * Unmodelled, `@(1.5;2.5;0.25).reduce(0.0;&add)` with add:(f64;f64):f64 had
 * no type, and the emitter's i64 default interpolated and encoded the
 * accumulator 127.548's adapter computed as its bit pattern
 * (4616471093031469056 for 4.25).  The function value is read exactly as
 * recv_map_fn_sig reads it for `.map`; only a two-parameter (accumulator;
 * element) signature whose return is fully known, not void and not an error
 * union is modelled -- tk_arr_reduce threads the accumulator through the
 * adapter's widened slot, so the result is that return.  Anything else
 * (an untyped closure, a parameter of unknown signature) is left as it was.
 */
static Type *recv_reduce_result_type(Ctx *cx, const Type *rt, const Node *call) {
    if (!rt || rt->kind != TY_ARRAY || !call || call->child_count != 3) return NULL;
    Type *sig = recv_map_fn_sig(cx, call->children[2]);
    if (!sig || sig->field_count != 2) return NULL;
    Type *ret = sig->elem;
    if (!ret || ret->kind == TY_VOID || ret->kind == TY_ERROR_TYPE
        || tk_type_has_unknown(ret)) return NULL;
    return ret;
}

/* The established type of a receiver-method call's receiver, its member name in
 * `member`, or NULL when the call is a module call or the type is unknown. */
static const Type *recv_method_recv(Ctx *cx, const Node *call, char member[128]) {
    if (!call || call->kind != NODE_CALL_EXPR || call->child_count < 1) return NULL;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[0] || !callee->children[1]) return NULL;
    const Node *recv = callee->children[0];
    if (!cx->env || !cx->env->names) return NULL;
    char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
    memcpy(member, mb, sizeof mb);
    if (!member[0]) return NULL;
    if (recv->kind == NODE_IDENT) {
        char alias[128]; TOKSTR(alias, cx->src, recv);
        char mbuf[256];
        int shadowed = alias_shadowed(cx, recv);
        if (!shadowed && import_module_path(cx, alias, mbuf, sizeof mbuf)) return NULL;
        Decl *d = tc_lookup(cx->env->names->module_scope, alias, (int)strlen(alias));
        if (!shadowed && d && d->kind == DECL_IMPORT_ALIAS) return NULL;
        if (tki_subnamespace_member(cx->env->names, alias, member)) return NULL;
        if (!recv_ident_is_bound(cx, recv, alias)) return NULL;
    }
    const Type *rt = recv_value_type(cx, recv);
    /* 127.714: `.map` / `.reduce` answer the function's declared result, so an
     * array of another module's records serves; untyped, `lib.arr().map(f)`
     * with f:(..):f64 printed the doubles' bits. */
    if (!rt && (!strcmp(member, "map") || !strcmp(member, "reduce") || !strcmp(member, "fold")))
        rt = judged(cx, recv, NULL);
    return rt;
}
/*
 * recv_method_result_type (127.364) — the type of a receiver-method call's
 * RESULT, for the kind-preserving members only, or NULL.
 *
 * infer_impl typed every receiver-method call TY_UNKNOWN, so the next method
 * in a chain -- or one on a `let` bound to the result -- was never judged:
 * `let c=a.slice(0;2).concat(b)` on arrays passed --check and printed `2`,
 * while `a.concat(b)` is E4036.  The result is typed only where the receiver's
 * type is ESTABLISHED (recv_value_type, the same judgement 127.151 makes),
 * for members g_recv_methods lowers on that kind (check_recv_method_call
 * reports any other kind as E4036), and only to what the lowering returns --
 * recv_result_on lists the members and their results (127.364 slice and the
 * str-to-str set; 127.371 sort/filter/join/sub/substring/split/chars/fields).
 * An import-alias receiver (a module call) is not a value and is left alone,
 * exactly as check_recv_method_call leaves it.
 */
static Type *recv_method_result_type(Ctx *cx, const Node *call) {
    char member[128];
    const Type *rt = recv_method_recv(cx, call, member);
    if (!rt) return NULL;
    if (strcmp(member, "map") == 0) return recv_map_result_type(cx, rt, call);
    if (strcmp(member, "reduce") == 0 || strcmp(member, "fold") == 0)
        return recv_reduce_result_type(cx, rt, call);   /* 127.551 */
    /* 127.530: `a.append(e)` / `a.push(e)` on an ESTABLISHED array is the
     * receiver's own @T: both lower to tk_array_append_w, which returns the
     * array with e stored, and check_array_store_elem has already refused an
     * e that is not a T.  Unmodelled, `{arena g=g.append(3)}` on a
     * module-level array was not E5001 while `{arena g=@(3)}` was.  Only the
     * one-argument receiver form is typed (the module form `arr.append(a;e)`
     * returns NULL above as an import alias).  Answered here, not in
     * recv_result_on, so a `mut` binding reassigned by `x=x.append(..)`
     * stays untyped exactly as 127.371 leaves it. */
    if ((strcmp(member, "append") == 0 || strcmp(member, "push") == 0)
        && rt->kind == TY_ARRAY && call->child_count == 2)
        return (Type *)rt;
    /* 127.650: so are `a.set(i;v)` and `a.pop()` on an ESTABLISHED array,
     * and `m.set(k;v)` on an ESTABLISHED map.  tk_array_set_w returns a new
     * array with element i replaced (check_array_store_elem has refused a v
     * that is not a T), tk_array_pop_w a new array without the last element
     * -- the array, not the element -- and tk_map_set_w the map handle
     * itself.  Unmodelled, `{arena g=g.set(0;2)}` and `{arena g=g.pop()}` on
     * a module-level array were not E5001 while `{arena g=@(3)}` was.  Only
     * the receiver forms with their own arity are typed, and, as for
     * .append, here rather than in recv_result_on, so the `mut`
     * self-reassignment `x=x.set(..)` stays untyped (127.371). */
    if (strcmp(member, "set") == 0 && call->child_count == 3
        && (rt->kind == TY_ARRAY || rt->kind == TY_MAP))
        return (Type *)rt;
    if (strcmp(member, "pop") == 0 && rt->kind == TY_ARRAY && call->child_count == 1)
        return (Type *)rt;
    return recv_result_on(cx, rt, member);
}

/*
 * recv_method_mut_result_type (127.371) -- recv_method_result_type through a
 * `mut` binding: `let x=mut.a.slice(0;2); x.concat(b)` passed --check and
 * printed 2.
 *
 * 127.364 left a `mut` binding untyped under the 127.176 / 138.3 rule: its
 * initialiser does not state what later assignments store.  138.3's other
 * reason -- a std scalar's spelling is an interface claim the ABI does not
 * honour (`u64`) -- does not arise here: these results are the receiver's
 * own established type or the str / @str the lowering returns, the same
 * types a `let x=mut.a` or `let s=mut."t"` binding already carries.  So the
 * binding is typed by its initialiser only when nothing can store anything
 * else in it, as std_array_mut_ret (127.315) judges a std [T]:
 *   - the initialiser's result type is fully known (tk_type_has_unknown);
 *   - every assignment to THIS binding anywhere in the function
 *     (tk_binder_at on the target) stores a value of the identical type:
 *     a receiver method on the binding itself whose result on that type is
 *     that type (`x=x.slice(1;3)`, `s=s.trim()`), another receiver-method
 *     result of the identical type, or -- for a str -- a string literal.
 *     Any other store (`x=x.append(4)`, `x=other`, `s=s+"!"`) leaves the
 *     binding untyped, exactly as before.
 * Unlike std_array_mut_ret the answer is the binding's type, as for the
 * immutable form (127.364): judged and stored alike.
 */
static int mut_assigns_all_recv(Ctx *cx, const Node *node, const Node *bn,
                                const char *nb, int nlen, const Type *t) {
    if (!node) return 1;
    if (node->kind == NODE_ASSIGN_STMT && node->child_count == 2 && node->children[0]
        && node->children[0]->kind == NODE_IDENT
        && node->children[0]->tok_len == nlen
        && memcmp(cx->src + node->children[0]->tok_start, nb, (size_t)nlen) == 0
        && tk_binder_at(cx->fn_node, cx->src, node->children[0], nb, nlen, NULL) == bn) {
        const Node *v = node->children[1];
        Type *at = NULL;
        if (!v) return 0;
        if (v->kind == NODE_STR_LIT) {
            if (t->kind != TY_STR) return 0;
            at = (Type *)t;
        } else if (v->kind == NODE_CALL_EXPR && v->child_count >= 1 && v->children[0]
                   && v->children[0]->kind == NODE_FIELD_EXPR
                   && v->children[0]->child_count >= 2
                   && v->children[0]->children[0]
                   && v->children[0]->children[0]->kind == NODE_IDENT
                   && v->children[0]->children[1]
                   && v->children[0]->children[0]->tok_len == nlen
                   && memcmp(cx->src + v->children[0]->children[0]->tok_start, nb,
                             (size_t)nlen) == 0
                   && tk_binder_at(cx->fn_node, cx->src, v->children[0]->children[0],
                                   nb, nlen, NULL) == bn) {
            /* `x=x.m(..)`: the binding's own type, by induction */
            char mb[128]; TOKSTR(mb, cx->src, v->children[0]->children[1]);
            at = recv_result_on(cx, t, mb);
        } else {
            at = recv_method_result_type(cx, v);
        }
        if (!at || !tk_type_identical(at, t)) return 0;
    }
    for (int i = 0; i < node->child_count; i++)
        if (!mut_assigns_all_recv(cx, node->children[i], bn, nb, nlen, t)) return 0;
    return 1;
}
static Type *recv_method_mut_result_type(Ctx *cx, const Node *bn) {
    if (!bn || bn->kind != NODE_MUT_BIND_STMT || bn->child_count != 2
        || !bn->children[0] || !bn->children[1] || !cx->fn_node) return NULL;
    Type *t = recv_method_result_type(cx, bn->children[1]);
    if (!t || tk_type_has_unknown(t)) return NULL;
    char nb[128]; TOKSTR(nb, cx->src, bn->children[0]);
    int nlen = (int)strlen(nb);
    if (!nlen) return NULL;
    return mut_assigns_all_recv(cx, cx->fn_node, bn, nb, nlen, t) ? t : NULL;
}

/*
 * check_array_store_elem — `a.set(i;v)` / `a.append(v)` / `a.push(v)` on an
 * array whose element type is known must store a value of that type.
 *
 * semantics.md §1.2: an array is an "ordered, homogeneous sequence of element
 * type T".  Without this, `let box=mut.@(0;0); box=box.set(0;src)` with `src`
 * an @i64 was ACCEPTED at the store and then REJECTED at the read
 * (`box.get(0).get(0)` → "cannot index into 'i64'") — the diagnostic landed
 * two statements away from the defect.  That is test_array_inplace.tk's
 * container-escape case, broken by 127.129 (886bdb0) typing the binding.
 *
 * Flow direction: the value flows INTO the element slot, so types_compat
 * (value, elem) — u64/bool widen to i64 exactly as for any other store; no
 * int -> float promotion (ADR-0004).  Silent when either side is unknown.
 * No `fix`: the right repair is to change the value, the array's element
 * type, or the data structure, and the checker cannot know which.
 */
static void check_array_store_elem(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 2) return;
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2 ||
        !callee->children[1]) return;
    char member[32]; TOKSTR(member, cx->src, callee->children[1]);
    int vi;
    if (strcmp(member, "set") == 0) vi = 2;
    else if (strcmp(member, "append") == 0 || strcmp(member, "push") == 0) vi = 1;
    else return;
    if (call->child_count != vi + 1) return;      /* arity is E4026's business */
    const Type *rt = judged(cx, callee->children[0],                  /* 127.714 */
                            recv_value_type(cx, callee->children[0]));
    /* 127.98 (v): the INDEX of an array `.set` was never checked, so
     * `a.set("x";5)` passed --check and aborted RT003 at run time with the
     * string's address as the index.  An array index is an integer. */
    if (vi == 2 && rt && rt->kind == TY_ARRAY) {
        const Node *ixn = call->children[1];
        const Type *it = ixn ? ixn->rtype : NULL;
        if (it && it->kind != TY_UNKNOWN && !is_integer(it)) {
            if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
            char in_[64], msg[200];
            snprintf(in_, sizeof in_, "%s", type_name(it));
            snprintf(msg, sizeof msg,
                     "type mismatch: '.set' indexes an array with a '%s'; an "
                     "array index is an integer", in_);
            diag_emit(DIAG_ERROR, E4031, ixn->start, ixn->line, ixn->col, msg,
                      "expected", "an integer index", "got", in_,
                      (const char *)NULL);
            return;
        }
    }
    if (!rt || rt->kind != TY_ARRAY || !rt->elem ||
        rt->elem->kind == TY_UNKNOWN || rt->elem->kind == TY_VOID) return;
    const Node *vn = call->children[vi];
    const Type *vt = vn ? judged(cx, vn, vn->rtype) : NULL;
    if (!vt || vt->kind == TY_UNKNOWN) return;
    if (types_compat(vt, rt->elem)) return;
    if (lit_narrows(cx->src, vn, rt->elem)) return;          /* 127.230 (4) */
    if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
    char en[64], vn_[64], msg[256];
    snprintf(en, sizeof en, "%s", type_name(rt->elem));
    snprintf(vn_, sizeof vn_, "%s", type_name(vt));
    snprintf(msg, sizeof msg,
             "type mismatch: '.%s' stores a '%s' into an array whose elements "
             "are '%s'", member, vn_, en);
    diag_emit(DIAG_ERROR, E4031, vn->start, vn->line, vn->col, msg,
              "expected", en, "got", vn_, (const char *)NULL);
}

/*
 * check_map_store (127.670) -- `m.set(k;v)` on a map `@(K:V)` of established
 * type must be given a key of type K and a value of type V.  Nothing judged
 * either: `@("a":1).set("b";"x")` stored a str pointer where the readers load
 * an i64, and `.set(2;3)` on the same map handed an integer key to the str-key
 * reader (RT006 at run time).  Since 127.650 the result is typed @(K:V), so
 * the wrong value also reached typed uses.  Flow direction and rules are the
 * array store's (check_array_store_elem): types_compat, an integer literal
 * narrows, no int -> float promotion (ADR-0004); an empty `@()` value is an
 * empty array and never a map, as for `.getor`'s default.  The key is judged
 * first and one E4031 is drawn per call.  Silent where a type is unknown.
 * No `fix`: the key, the value or the map's type may be what is wrong.
 */
static int map_store_side(Ctx *cx, const Node *call, const Node *vn,
                          const Type *slot, int is_key) {
    if (!vn || !slot || slot->kind == TY_UNKNOWN || slot->kind == TY_VOID) return 0;
    const Type *vt = judged(cx, vn, vn->rtype);                       /* 127.714 */
    if (!vt || vt->kind == TY_UNKNOWN) return 0;
    if (types_compat(vt, slot) || lit_narrows(cx->src, vn, slot)) return 0;
    if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return 1;
    char en[64], gn[64], msg[256];
    snprintf(en, sizeof en, "%s", type_name(slot));
    snprintf(gn, sizeof gn, "%s", type_name(vt));
    snprintf(msg, sizeof msg, is_key
             ? "type mismatch: '.set' is given a key of type '%s', but the "
               "map's keys are '%s'"
             : "type mismatch: '.set' stores a '%s' into a map whose values "
               "are '%s'", gn, en);
    diag_emit(DIAG_ERROR, E4031, vn->start, vn->line, vn->col, msg,
              "expected", en, "got", gn, (const char *)NULL);
    return 1;
}
static void check_map_store(Ctx *cx, const Node *call) {
    if (!call || call->child_count != 3) return;   /* arity is E4026's business */
    const Node *callee = call->children[0];
    if (!callee || callee->kind != NODE_FIELD_EXPR || callee->child_count < 2
        || !callee->children[1]) return;
    char member[8]; TOKSTR(member, cx->src, callee->children[1]);
    if (strcmp(member, "set") != 0) return;
    const Type *rt = judged(cx, callee->children[0],                  /* 127.714 */
                            recv_value_type(cx, callee->children[0]));
    if (!rt || rt->kind != TY_MAP) return;
    if (map_store_side(cx, call, call->children[1], rt->elem, 1)) return;
    if (rt->field_count > 0 && rt->field_types)
        map_store_side(cx, call, call->children[2], rt->field_types[0], 0);
}

/*
 * check_map_getor_default (127.324) -- `m.getor(k;d)` on a map whose value
 * type V is known must be given a default `d` of type V.  The default is
 * what the call yields on a miss, through the same i64 slot as a stored
 * value, and nothing judged it: `@("a":1.5).getor("zz";1)` read the int's
 * bits as a double (4.94e-324), `@("a":"x").getor("zz";5)` handed 5 to the
 * str reader and exited 139, and an int default on a map of arrays or maps
 * crashed at the first `.len`/lookup.  Flow direction is the store's
 * (check_array_store_elem): types_compat(d, V), an integer literal narrows,
 * and an empty `@()` stands for an empty array (types_equal) but not for a
 * map -- the empty map is `@($k:$v)`, as for `let m:@($k:$v)=@()`
 * (semantics.md 2.1).  No int -> float promotion (ADR-0004):
 * `mf.getor(k;1)` is E4031.  Module calls (`env.getor`) are judged by their
 * interface, not here.  Silent when V or the default's type is unknown.
 * No `fix`: whether to change the default, the map's value type or the
 * data structure is the program's choice, not the checker's.
 */
static void check_map_getor_default(Ctx *cx, const Node *call) {
    if (!call || call->child_count != 3) return;
    const Node *cal = call->children[0];
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2
        || !cal->children[0] || !cal->children[1]) return;
    char mb[16]; TOKSTR(mb, cx->src, cal->children[1]);
    if (strcmp(mb, "getor") != 0) return;
    const Node *rv = cal->children[0];
    if (rv->kind == NODE_TYPE_IDENT) return;
    if (rv->kind == NODE_IDENT) {
        char ab[128]; TOKSTR(ab, cx->src, rv);
        char pb[256];
        if (!alias_shadowed(cx, rv) && import_module_path(cx, ab, pb, sizeof pb))
            return;
    }
    const Type *rt = judged(cx, rv, slot_union_base(infer(cx, rv)));   /* 127.714 */
    if (!rt || rt->kind != TY_MAP || rt->field_count < 1 || !rt->field_types)
        return;
    const Type *v = rt->field_types[0];
    if (!v || v->kind == TY_UNKNOWN || v->kind == TY_VOID) return;
    const Node *dn = call->children[2];
    if (!dn) return;
    const Type *dt = judged(cx, dn, dn->rtype ? dn->rtype : infer(cx, dn));
    if (!dt || dt->kind == TY_UNKNOWN) return;
    if (types_compat(dt, v)) return;
    if (lit_narrows(cx->src, dn, v)) return;
    if (!tc_first_report(cx, call) || !tc_can_emit(cx)) return;
    char vn[64], dn_[64], msg[256];
    snprintf(vn, sizeof vn, "%s", type_name(v));
    snprintf(dn_, sizeof dn_, "%s", type_name(dt));
    snprintf(msg, sizeof msg,
             "type mismatch: the default of '.getor' is a '%s', but the map's "
             "values are '%s'", dn_, vn);
    diag_emit(DIAG_ERROR, E4031, dn->start, dn->line, dn->col, msg,
              "expected", vn, "got", dn_, (const char *)NULL);
}

/* ── 127.572 (ADR-0017 D7): the withdrawn concurrency surface, E2038 ───────
 *
 * std.task and the `spawn` form are gone; `sc` is the one construct.  The
 * import, each `task.*` call through its alias and each `spawn X` inside an
 * `sc` block get one E2038 naming the replacement.  All are reported here
 * and in one run: whether `spawn X` has a `fix` depends on X's type.  None
 * counts against the per-function cap on type errors, so a migration sees
 * every place at once. */
static void withdrawn_import(Ctx *cx, const Node *imp) {
    if (!imp || imp->kind != NODE_IMPORT || imp->child_count < 2 || !imp->children[0]) return;
    char ab[128], pb[256]; TOKSTR(ab, cx->src, imp->children[0]);
    const char *mp = import_module_path(cx, ab, pb, sizeof pb);
    if (!mp || strcmp(mp, "std.task") != 0) return;
    cx->had_error = 1;
    diag_emit(DIAG_ERROR, E2038, imp->start, imp->line, imp->col,
              "std.task is withdrawn: `sc` is the one concurrency construct, and "
              "it needs no import -- open a block `sc{..}`, start a task with "
              "`sc f(x)`, read its result with `h()`; the block joins its tasks",
              "expected", "sc", "got", "std.task", (const char *)NULL);
}
/* 1 when `call` is `alias.f(..)` with `alias` the std.task import. */
static int is_withdrawn_call(Ctx *cx, const Node *call) {
    const Node *cal = call->child_count > 0 ? call->children[0] : NULL;
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2
        || !cal->children[0] || !cal->children[1]
        || cal->children[0]->kind != NODE_IDENT) return 0;
    char ab[128], pb[256]; TOKSTR(ab, cx->src, cal->children[0]);
    const char *mp = import_module_path(cx, ab, pb, sizeof pb);
    return mp && strcmp(mp, "std.task") == 0 && !alias_shadowed(cx, cal->children[0]);
}
/* Report such a call; 1 when `call` is one. */
static int withdrawn_call(Ctx *cx, const Node *call) {
    if (!is_withdrawn_call(cx, call)) return 0;
    const Node *cal = call->children[0];
    if (!tc_first_report(cx, call)) return 1;
    static const char *const repl[][2] = {
        { "scope",    "open a block, `sc{..}`: it needs no handle" },
        { "spawn",    "start the task inside an `sc{..}` block with a call, `sc f(x)`" },
        { "awaitall", "delete it: every way out of the `sc{..}` block joins its tasks" },
        { "result",   "call the task's handle inside its `sc{..}` block, `h()`: the result has the function's own type" },
        { "cancel",   "there is no replacement: every task started runs to its end" },
    };
    char mb[64], got[128], msg[512]; TOKSTR(mb, cx->src, cal->children[1]);
    const char *r = "use the `sc` construct";
    for (size_t i = 0; i < sizeof repl / sizeof *repl; i++)
        if (!strcmp(mb, repl[i][0])) r = repl[i][1];
    snprintf(got, sizeof got, "task.%s", mb);
    snprintf(msg, sizeof msg, "%s is withdrawn (std.task): %s", got, r);
    cx->had_error = 1;
    diag_emit(DIAG_ERROR, E2038, call->start, call->line, call->col, msg,
              "expected", "sc", "got", got, (const char *)NULL);
    return 1;
}
/* The source text of a `spawn`'s operand, less the `&` of `&name`.  The
 * operand is a whole expression: it starts after the word and ends at the
 * first delimiter outside its own brackets.  0 when it is not plainly one
 * line of code that `sc X()` can quote. */
static int spawn_operand_text(Ctx *cx, const Node *sp, char *buf, size_t sz) {
    const char *s = cx->src + sp->tok_start + sp->tok_len;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '&') { s++; while (*s == ' ' || *s == '\t') s++; }
    if (*s == '(') return 0;
    const char *p = s;
    int depth = 0;
    for (; *p; p++) {
        if (*p == '\n' || *p == '#' || (*p == '/' && p[1] == '/') || (*p == '(' && p[1] == '*')) return 0;
        if (*p == '"') {
            for (p++; *p && *p != '"'; p++) if (*p == '\\' && p[1]) p++;
            if (!*p) return 0;
        } else if (*p == '(' || *p == '{') depth++;
        else if (*p == ')' || *p == '}') { if (depth-- == 0) break; }
        else if (*p == ';' && depth == 0) break;
    }
    while (p > s && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\r')) p--;
    size_t n = (size_t)(p - s);
    if (n == 0 || n >= sz) return 0;
    memcpy(buf, s, n); buf[n] = '\0';
    return 1;
}
static int has_spawn(const Node *n, int d) {
    if (!n || d > 2000) return 0;
    if (n->kind == NODE_SPAWN_EXPR) return 1;
    for (int i = 0; i < n->child_count; i++) if (has_spawn(n->children[i], d + 1)) return 1;
    return 0;
}
/* `spawn X`.  The `fix` is `sc X()` (`sc name()` for `&name`), only where X is
 * a name, a closure literal, a call or an element, `mk(4)` or `fs.get(0)`
 * (127.713), of a function taking no parameters, and the task expression is
 * legal in the place the spawn stands (spawn_fix_legal).  Either way X is
 * evaluated on this thread and what it yields runs as the task.  A function
 * that needs arguments, or `spawn w()`, which ran w on this thread, has no
 * single rewrite; nor has a field, for `sc r.f()` calls a method. */
static int spawn_operand_kind(const Node *x) {
    if (x->kind == NODE_CALL_EXPR || x->kind == NODE_INDEX_EXPR)
        return !has_spawn(x, 0);   /* an operand holding another withdrawn form */
    return x->kind == NODE_IDENT || x->kind == NODE_FUNC_REF || x->kind == NODE_CLOSURE;
}
static int spawn_fix_legal(Ctx *cx, const Node *sp, const Node *x);
static void withdrawn_spawn(Ctx *cx, const Node *node) {
    const Node *x = node->child_count > 0 ? node->children[0] : NULL;
    const Type *t = x ? infer(cx, x) : NULL;
    if (!tc_first_report(cx, node)) return;
    cx->had_error = 1;
    char xt[256], fix[272]; fix[0] = '\0';
    if (x && func_has_sig(t) && t->field_count == 0 &&
        spawn_operand_kind(x) &&
        spawn_operand_text(cx, node, xt, sizeof xt) && spawn_fix_legal(cx, node, x))
        snprintf(fix, sizeof fix, "sc %s()", xt);
    const char *msg = "`spawn` is withdrawn: `sc` starts a task, and its operand "
                      "is the call the task makes, `sc f(x)`";
    if (fix[0])
        diag_emit(DIAG_ERROR, E2038, node->start, node->line, node->col, msg,
                  "expected", "sc", "got", "spawn", "fix", fix, (const char *)NULL);
    else
        diag_emit(DIAG_ERROR, E2038, node->start, node->line, node->col, msg,
                  "expected", "sc", "got", "spawn", (const char *)NULL);
}

/* 124.0c item 2, 127.713: the arguments of a call through a function value of
 * type `ft` -- the count (E4026) and each argument's type (E4031).  `nm` is
 * the name called, NULL for a call of an expression.  No `fix`: whether an
 * argument is missing, surplus or mistyped is not decidable from the call. */
static void check_fnval_args(Ctx *cx, const Node *node, const Type *ft, const char *nm) {
    ft = judged(cx, node->children[0], ft);                           /* 127.714 */
    int actual = node->child_count - 1;
    if (actual != ft->field_count) {
        if (tc_can_emit(cx)) {
            char msg[320], who[140], es[16], gs[16];
            if (nm) snprintf(who, sizeof who, "'%s'", nm);
            else snprintf(who, sizeof who, "the value called");
            snprintf(msg, sizeof msg,
                     "wrong number of arguments: %s is a function value "
                     "of type '%s', which takes %d, got %d",
                     who, type_name(ft), ft->field_count, actual);
            snprintf(es, sizeof es, "%d", ft->field_count);
            snprintf(gs, sizeof gs, "%d", actual);
            diag_emit(DIAG_ERROR, E4026, node->start, node->line, node->col, msg,
                      "expected", es, "got", gs, (const char *)NULL);
        }
        for (int i = 1; i < node->child_count; i++) infer(cx, node->children[i]);
        return;
    }
    for (int i = 0; i < actual; i++) {
        const Node *an = node->children[i + 1];
        const Type *at = judged(cx, an, infer(cx, an));
        const Type *pt = ft->field_types[i];
        if (at && pt && at->kind != TY_UNKNOWN && pt->kind != TY_UNKNOWN
            && ((!types_compat(at, pt) && !lit_narrows(cx->src, an, pt))
                || forged_handle_arg(cx->src, an, at, pt)))   /* 138.35 */
            emit_mm(cx, an, pt, at, NULL);
    }
}
/* 127.713: a call of a value that is not a function value.  A value of a
 * known other type is not callable; one whose type the checker does not know
 * cannot be called either, for its signature is what the call is built from,
 * and the author can state it.  No `fix`: what was meant to be called is the
 * program's to say. */
static void not_callable(Ctx *cx, const Node *node, const Type *t, const char *nm) {
    if (!tc_first_report(cx, node) || !tc_can_emit(cx)) return;
    int known = t && t->kind != TY_UNKNOWN && t->kind != TY_FUNC;
    char msg[400], who[140];
    if (nm) snprintf(who, sizeof who, "'%s'", nm);
    else snprintf(who, sizeof who, "the value called");
    if (known)
        snprintf(msg, sizeof msg,
                 "%s is a '%s', not a function value, so it cannot be called",
                 who, type_name(t));
    else
        snprintf(msg, sizeof msg,
                 "the function type of %s is not known here; bind it with its "
                 "type first, `let g:(i64):i64=...;`, and call that", who);
    diag_emit(DIAG_ERROR, E4031, node->start, node->line, node->col, msg,
              "expected", "a function value",
              "got", known ? type_name(t) : "a value of unknown type",
              (const char *)NULL);
}

/* 127.226: a type node standing where a literal element would be. */
static int map_type_node(const Node *n) {
    return n && (n->kind == NODE_TYPE_IDENT || n->kind == NODE_TYPE_EXPR ||
                 n->kind == NODE_ARRAY_TYPE || n->kind == NODE_MAP_TYPE ||
                 n->kind == NODE_FUNC_TYPE  || n->kind == NODE_PTR_TYPE ||
                 n->kind == NODE_SC_TYPE);   /* 127.570: `@(sc():i64)` */
}
/* 127.227 item 1: a type standing where a value is consumed -- the
 * initialiser of a `let`, the right side of an assignment, a returned value
 * or a call argument.  `let x=$str;` checked clean and lowered whatever a
 * type node lowers to; `h($i64)` said "expected 'i64', got 'void'".  The
 * sigil counterpart of 127.98 (i)'s bare `let x=str;` (names.c).  No fix: a
 * literal, a binding or a typed-empty `@($str)` are all plausible.  Returns
 * 1 when `n` is a type node (reported once). */
static int type_as_value(Ctx *cx, const Node *n) {
    if (!map_type_node(n)) return 0;
    if (tc_first_report(cx, n) && tc_can_emit(cx)) {
        char tb[128]; TOKSTR(tb, cx->src, n);
        const char *sig = (n->kind == NODE_TYPE_IDENT && tb[0] != '$') ? "$" : "";
        char got[140]; snprintf(got, sizeof got, "%s%s", sig, tb);
        char msg[300];
        snprintf(msg, sizeof msg, "'%s' is a type, not a value", got);
        diag_emit(DIAG_ERROR, E4033, n->start, n->line, n->col, msg,
                  "expected", "a value", "got", got, (const char *)NULL);
    }
    return 1;
}

/* 127.226: is this literal typed-EMPTY — `@($t)` (an array literal whose only
 * child is a type) or `@($k:V)` (a map literal whose only entry has a type as
 * its key and, as its value, a type or another typed-empty literal)?  Shared
 * with llvm.c, which must build these as empty collections. */
int map_lit_typed_empty(const Node *n) {
    if (!n) return 0;
    if (n->kind == NODE_ARRAY_LIT)
        return n->child_count == 1 && map_type_node(n->children[0]);
    if (n->kind != NODE_MAP_LIT || n->child_count != 1) return 0;
    const Node *e = n->children[0];
    if (!e || e->kind != NODE_MAP_ENTRY || e->child_count != 2) return 0;
    if (!map_type_node(e->children[0])) return 0;
    return map_type_node(e->children[1]) || map_lit_typed_empty(e->children[1]);
}

/*
 * ── 127.225: `!` may not re-raise a user error into a different error type ──
 *
 * `let v=inner()!$eb` inside `f=outer():i64!$eb`, with `inner` declaring
 * `i64!$ea`, cannot carry inner's error across: a `$ea` box read as a `$eb`
 * reads the wrong variant at the wrong width.  127.210 made codegen re-raise
 * it payload-less instead (tag -1, which a nested `mt e{..}` sends to its
 * LAST arm with payload 0 -- a made-up variant).  Owner decision 2026-10-01
 * §2.3: a check-time error, with a runtime trap (RT010, llvm.c) as the
 * backstop for what the checker cannot see.
 *
 * The rule is codegen's own pass-through rule (llvm.c
 * stdlib_err_passes_through): the error passes into the same type, or into a
 * record whose fields have the same types in the same order; anything else is
 * E4076.  Judged only where both types are named sums or records the checker
 * can lay out and the callee is a user function -- a local one (or a function
 * value) whose type infer() knows, or `alias.fn` from a user module's
 * interface.  A std.* callee and a map lookup's miss are judged below
 * (reraise_named_check, reraise_map_miss_check).  `!$none` keeps no payload, so
 * any error goes into it; a type the checker cannot resolve is not judged.
 *
 * No `fix`: the repair is a choice -- declare the function with the callee's
 * error type, or match the error and return a value of this function's type.
 */
/* 2 = a sum, 1 = a record, 0 = not judged.  `nm` has no leading '$'. */
static int reraise_err_shape(Ctx *cx, const char *nm) {
    if (!nm || !*nm || !cx->env->names) return 0;
    if (!strcmp(nm, "none") || !strcmp(nm, "str")) return 0;
    const Decl *d = type_decl_named(cx, nm);
    if (d) {
        const Node *td = d->def_node;
        int any = 0;
        for (int i = 1; i < td->child_count; i++) {
            const Node *ch = td->children[i];
            if (!ch) continue;
            int nf = ch->kind == NODE_FIELD ? 1
                   : ch->kind == NODE_STMT_LIST ? ch->child_count : 0;
            for (int j = 0; j < nf; j++) {
                const Node *f = ch->kind == NODE_FIELD ? ch : ch->children[j];
                if (!f || f->kind != NODE_FIELD) continue;
                any = 1;
                if (f->op == TK_DOLLAR) return 2;
            }
        }
        return any ? 1 : 0;
    }
    /* 127.631: a std error type may belong to a module only the callee's
     * interface imports (std.llmtool's llm.llmerr). */
    const ImportedType *it = interface_type_lookup(cx->env->names, nm);
    if (!it) return 0;
    return it->is_sum ? 2 : 1;
}

/* The type's name with 127.696's shapes: 3 = `$none` or a map miss, which has no
 * payload; 4 = a str; 5 = a scalar; else reraise_err_shape's answer.  A user
 * type of that name is what the name means. */
static int reraise_any_shape(Ctx *cx, const char *nm) {
    static const char *const sc[] = { "i64","u64","i32","u32","i16","u16","i8",
                                      "u8","byte","f64","f32","bool", NULL };
    int s = reraise_err_shape(cx, nm);
    if (s || !nm) return s;
    if (!strcmp(nm, "none")) return 3;
    if (!strcmp(nm, "str")) return 4;
    for (int i = 0; sc[i]; i++) if (!strcmp(nm, sc[i])) return 5;
    return 0;
}
/* 1 when two record layouts agree field by field, 0 when they differ,
 * -1 when a field type is unknown (not judged). */
static int reraise_records_agree(const Type *a, const Type *b) {
    if (!a || !b) return -1;
    if (a->field_count != b->field_count) return 0;
    if (a->field_count > 0 && (!a->field_types || !b->field_types)) return -1;
    for (int i = 0; i < a->field_count; i++) {
        const Type *x = a->field_types[i], *y = b->field_types[i];
        if (!x || !y || x->kind == TY_UNKNOWN || y->kind == TY_UNKNOWN) return -1;
        if (!types_equal(x, y)) return 0;
    }
    return 1;
}

/*
 * 127.587, 127.631 -- `!` inside a function declaring `T!$t` on a std call
 * (or on a value already bound from a fallible call) whose error type is not
 * `$t`.  Codegen passes such an error through only into the same type or
 * between two records of one layout (llvm.c stdlib_err_passes_through);
 * anything else is re-raised payload-less.  For a sum that is a box with no
 * variant (tag -1): `f=viasum(s:str):i64!$serr{let v=toml.load(s)!$serr;<1}`
 * passed --check, and a match on the re-raised value took its last arm (C083
 * once asserted that) and, since 127.581, traps RT012.  For a record it is a
 * nil: `t=$myerr{code:i64;why:$str}` over toml's {msg:str} passed --check
 * and `e.code` trapped RT005 (127.631).  A record or a str error cannot
 * become a variant of a sum or a record of another layout, nor can a variant
 * of a different sum become one of this sum's, any more than a user error
 * can (127.225): E4076, judged as the user -> user re-raise is.  So is a sum
 * into a record (`file.read(p)!$configerr`, the same nil), and a str, a scalar
 * or `$none` on either side (127.696).  The error type of a std call is
 * its interface's "error" key or the spelling after '!'; of any other operand
 * that is not a call (`let r=toml.load(s); r!$serr`), the union type the
 * checker gave it.  A record whose fields have the same types in the same
 * order passes through and is accepted; so is one the checker cannot lay
 * out.  No `fix`: as for 127.225, the repair is a choice.
 */
static void reraise_named_check(Ctx *cx, const Node *node, const char *from,
                                const Type *from_rec, const char *what) {
    const char *to = cx->fn_ret->name[0] == '$' ? cx->fn_ret->name + 1 : cx->fn_ret->name;
    if (!from || !*to) return;
    int ts = reraise_any_shape(cx, to);
    if (!ts || ts == 3) return;                  /* `!$none` keeps no payload */
    const char *dot = strrchr(from, '.');     /* std.llmtool's `llm.llmerr` */
    const char *fn = dot ? dot + 1 : from;
    if (fn[0] == '$') fn++;
    if (!*fn || !strcmp(err_name_canon(fn), err_name_canon(to))) return;
    int fs = reraise_any_shape(cx, fn);
    int bare = fs >= 4;                               /* spelled without a '$' */
    if (!fs) return;                          /* an error type not known here */
    if (fs == 1 && ts == 1) {
        if (!from_rec || from_rec->field_count < 1)
            from_rec = imported_struct_from(cx,
                interface_type_lookup(cx->env->names, fn), 0);
        if (reraise_records_agree(from_rec, cx->fn_ret) != 0) return;
    }
    if (!tc_first_report(cx, node) || !tc_can_emit(cx)) return;
    char msg[768], exp[160], got[160], why[200];
    snprintf(got, sizeof got, "%s%s", bare ? "" : "$", fn);
    snprintf(why, sizeof why, ts == 2 ? "%s cannot become a variant of the sum '$%s'"
                            : ts == 1 ? "%s cannot become the record '$%s'"
                                      : "%s cannot become the '%s'",
             fs == 3 ? "an error without a payload" : fs == 4 ? "a str"
             : fs == 5 ? (ts == 5 ? "a scalar of another type" : "a scalar")
             : fs == 2 ? (ts == 2 ? "a variant of another sum" : "a variant of a sum")
             : ts == 1 ? "a record of another layout" : "a record", to);
    /* the callee's error type is in scope only once its module is imported */
    const ImportedType *ft = bare || fs == 3 ? NULL
                           : interface_type_lookup(cx->env->names, fn);
    char imp[128] = "";
    if (ft && ft->via_module)
        snprintf(imp, sizeof imp, " (import %s for it)", ft->via_module);
    snprintf(msg, sizeof msg,
             "'!' re-raises the error of %s, of type '%s', into this "
             "function's error type '%s%s'; %s. Declare the function '!%s'%s, or "
             "match the error and return a '%s%s' value", what, got, ts >= 4 ? "" : "$",
             to, why, got, imp, ts >= 4 ? "" : "$", to);
    snprintf(exp, sizeof exp, "%s%s", ts >= 4 ? "" : "$", to);
    diag_emit(DIAG_ERROR, E4076, node->start, node->line, node->col, msg,
              "expected", exp, "got", got, (const char *)NULL);
}

/*
 * 127.631 -- `m.get(k)!$s` with `$s` a SUM.  A map lookup's miss carries no
 * payload (semantics.md 10.1), so there is no variant to re-raise: the caller
 * got the tag -1 box and its variant match trapped RT012.  E4076, no `fix`
 * (which variant a miss means is the program's choice).  Into a record the
 * miss still propagates payload-less: `m.get(k)!$e` is semantics.md 10.1's
 * documented form (C881), its caller decides on the channel, and a read of
 * one of `$e`'s fields traps RT005 (127.696).
 */
static void reraise_map_miss_check(Ctx *cx, const Node *node) {
    const char *to = cx->fn_ret->name[0] == '$' ? cx->fn_ret->name + 1 : cx->fn_ret->name;
    int ts = reraise_any_shape(cx, to);
    if (!ts || ts == 3) return;
    if (!tc_first_report(cx, node) || !tc_can_emit(cx)) return;
    char msg[640], exp[160], why[200];
    snprintf(exp, sizeof exp, "%s%s", ts >= 4 ? "" : "$", to);
    snprintf(why, sizeof why, ts == 2 ? "it is no variant of the sum '%s'"
                            : ts == 1 ? "it is no '%s' record" : "it is no '%s'", exp);
    snprintf(msg, sizeof msg,
             "'!' re-raises the miss of a map lookup into this function's "
             "error type '%s'; a miss carries no error value, so %s. Match the "
             "lookup and return a '%s' value for the miss", exp, why, exp);
    diag_emit(DIAG_ERROR, E4076, node->start, node->line, node->col, msg,
              "expected", exp, "got", "a map lookup's miss", (const char *)NULL);
}
static void check_std_reraise(Ctx *cx, const Node *node,
                              const char *ab, const char *mb) {
    const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
    if (!f) return;
    char from[128] = {0};
    if (f->errty && f->errty[0]) snprintf(from, sizeof from, "%s", f->errty);
    else {
        const char *bang = (f->ret && !f->abi_ret) ? strchr(f->ret, '!') : NULL;
        if (!bang || !bang[1]) return;
        snprintf(from, sizeof from, "%s", bang + 1);
    }
    char what[300];
    snprintf(what, sizeof what, "std call '%s.%s'", ab, mb);
    reraise_named_check(cx, node, from, NULL, what);
}

static void check_reraise_type(Ctx *cx, const Node *node, const Type *inner) {
    if (!cx->fn_ret || cx->fn_ret->kind != TY_ERROR_TYPE || !cx->fn_ret->name) return;
    if (node->child_count < 1 || !node->children[0]) return;
    const Node *call = node->children[0];
    /* 127.696 (review): infer() has no type for a plain `mut`'s union. */
    if (call->kind != NODE_CALL_EXPR && !(inner && inner->kind == TY_ERROR_TYPE))
        inner = held_union(cx, call);
    if (call->kind != NODE_CALL_EXPR) {                     /* 127.587 */
        if (inner && inner->kind == TY_ERROR_TYPE && inner->name == MAP_LOOKUP_ERR) {
            reraise_map_miss_check(cx, node);               /* 127.631 */
        } else if (inner && inner->kind == TY_ERROR_TYPE && inner->name) {
            char what[160] = "this value";
            if (call->kind == NODE_IDENT && call->tok_len > 0 && call->tok_len < 120) {
                char nb[128]; TOKSTR(nb, cx->src, call);
                snprintf(what, sizeof what, "'%s'", nb);
            }
            reraise_named_check(cx, node, inner->name, inner, what);
        }
        return;
    }
    if (call->child_count < 1 || !call->children[0]) return;
    const Node *callee = call->children[0];
    char from[128] = {0};
    const Type *from_rec = NULL;
    /* A function value read from an array, a map, a field or a call, and a
     * closure applied where it stands: its signature names the error. */
    if (callee->kind != NODE_IDENT
        && (callee->kind != NODE_FIELD_EXPR || tk_type_is_fnval(callee->rtype))) {
        if (inner && inner->kind == TY_ERROR_TYPE && inner->name)
            reraise_named_check(cx, node, inner->name, inner, "this call");
        return;
    }
    if (callee->kind == NODE_IDENT) {
        if (!inner || inner->kind != TY_ERROR_TYPE || !inner->name) return;
        snprintf(from, sizeof from, "%s", inner->name);
        from_rec = inner;
    } else if (callee->kind == NODE_FIELD_EXPR && callee->child_count >= 2
               && callee->children[0] && callee->children[0]->kind == NODE_IDENT
               && callee->children[1]) {
        if (alias_shadowed(cx, callee->children[0])) return;
        char ab[128]; TOKSTR(ab, cx->src, callee->children[0]);
        char mb[128]; TOKSTR(mb, cx->src, callee->children[1]);
        char pb[256];
        const char *mp = import_module_path(cx, ab, pb, sizeof pb);
        if (!mp) return;
        if (!strncmp(mp, "std.", 4) || !strcmp(mp, "std")) {
            check_std_reraise(cx, node, ab, mb);   /* 127.587 */
            return;
        }
        const ImportedFunc *f = imported_func_lookup(cx->env->names, ab, mb);
        if (!f || !f->errty) return;
        snprintf(from, sizeof from, "%s", f->errty);
    } else {
        return;
    }
    const char *fn = from[0] == '$' ? from + 1 : from;
    const char *to = cx->fn_ret->name[0] == '$' ? cx->fn_ret->name + 1 : cx->fn_ret->name;
    if (!*fn || !strcmp(err_name_canon(fn), err_name_canon(to))) return;
    int fs = reraise_err_shape(cx, fn), ts = reraise_err_shape(cx, to);
    if ((!fs || !ts) && reraise_any_shape(cx, fn)) {
        /* 127.696: a str, a scalar or `$none` on either side.  A str error
         * into a record arrived as a nil (RT005), a record into a str as "". */
        char what[300];
        if (callee->kind == NODE_IDENT) {
            char nb[128]; TOKSTR(nb, cx->src, callee);
            snprintf(what, sizeof what, "'%s'", nb);
        } else snprintf(what, sizeof what, "the call");
        reraise_named_check(cx, node, fn, NULL, what);
        return;
    }
    if (!fs && ts) {
        /* 127.714: a type of a module this file does not import.  Its layout
         * cannot be compared, so the payload cannot be carried: it was
         * dropped, and a read of it trapped (RT005, RT012). */
        const Type *u = nominal_leaf(cx, fn);
        const char *own = u && u->field_count == NOMINAL_NO_LAYOUT ? tid_owner(fn, NULL) : NULL;
        if (!own || !tc_first_report(cx, node) || !tc_can_emit(cx)) return;
        char um[640], ue[160], ug[160];
        snprintf(um, sizeof um,
                 "'!' re-raises an error of type '$%s' into this function's error type "
                 "'$%s', and '$%s' is a type of module '%s', which this file does not "
                 "import. Import it and declare the function with that error type, or "
                 "match the error and return a '$%s' value", fn, to, fn, own, to);
        snprintf(ue, sizeof ue, "$%s", to);
        snprintf(ug, sizeof ug, "$%s", fn);
        diag_emit(DIAG_ERROR, E4076, node->start, node->line, node->col, um,
                  "expected", ue, "got", ug, (const char *)NULL);
        return;
    }
    if (!fs || !ts) return;
    if (fs == 1 && ts == 1) {
        if (!from_rec) from_rec = imported_struct_type(cx, fn, 0);
        if (reraise_records_agree(from_rec, cx->fn_ret) != 0) return;
    }
    if (!tc_first_report(cx, node) || !tc_can_emit(cx)) return;
    char msg[512], exp[160], got[160];
    snprintf(msg, sizeof msg,
             "'!' re-raises an error of type '$%s' into this function's error "
             "type '$%s'; a %s cannot be carried across into a different %s. "
             "Declare the function '!$%s', or match the error and return a "
             "'$%s' value", fn, to, fs == 2 ? "sum" : "record",
             (fs == 1 && ts == 1) ? "record layout" : "error type", fn, to);
    snprintf(exp, sizeof exp, "$%s", to);
    snprintf(got, sizeof got, "$%s", fn);
    diag_emit(DIAG_ERROR, E4076, node->start, node->line, node->col, msg,
              "expected", exp, "got", got, (const char *)NULL);
}

/*
 * 138.20 (loke T-60) — refuse `==` / `!=` with an array operand (E4031).
 *
 * The emitter has no array equality.  Against the literal `@()` it compared
 * the array's address with a fresh allocation (`a==@()` was false for every
 * empty `a`, so loke's `h==@()` spawn-failure checks never fired); between
 * two named arrays it ran tk_str_cmp over the blocks, reading the elements'
 * bytes as a C string (`@(256)==@(512)` was true).  Owner decision
 * 2026-11-15 (register 1.2 (a)): refuse, as 138.9 T-14 does for struct and
 * sum values, rather than invent element-wise equality.
 *
 * `fix` is the rewritten comparison, `x.len==0` / `x.len!=0`, and is given
 * only when one operand is the literal `@()` and the other is an IDENTIFIER
 * whose type is an array (either order): that is the one shape where "is
 * empty" is what the comparison can have meant and where the rewrite needs
 * no source span the AST does not keep (the 127.358 `(a+b)` rule).  `.len`
 * binds tighter than any operator and the rewrite keeps the operator, so
 * it substitutes in place wherever the comparison stands.  Two named
 * arrays, a handle, a str, an unresolved operand, or an array operand that
 * is not an identifier get no `fix` (AGENTS §6).
 */
static int refuse_compound_compare(Ctx *cx, const Node *node, const Type *l, const Type *r) {
    int ord = node->op == TK_LT || node->op == TK_GT || node->op == TK_LE || node->op == TK_GE;
    if (!ord && node->op != TK_EQ && node->op != TK_NE) return 0;
    if (!ord && ((l && l->kind == TY_ARRAY) || (r && r->kind == TY_ARRAY))) return 0;   /* 138.20's */
    const Type *side[2] = { judged(cx, node->children[0], l), judged(cx, node->children[1], r) };
    for (int i = 0; i < 2; i++) {
        const Type *t = side[i];
        if (!t || !(t->kind == TY_MAP
                    || (ord && (t->kind == TY_ARRAY
                                || (t->kind == TY_STRUCT && !opaque_handle_type(t)))))) continue;
        if (!tc_first_report(cx, node) || !tc_can_emit(cx)) return 1;
        char msg[384], tn[128], op[8];
        TOKSTR(op, cx->src, node);
        snprintf(tn, sizeof tn, "%s", type_name(t));
        snprintf(msg, sizeof msg, "'%s' does not compare a value of type '%s': only numbers, bool "
                 "and str values have %s; compare its fields, elements or length",
                 op, tn, ord ? "an order" : "an equality");
        diag_emit(DIAG_ERROR, E4031, node->start, node->line, node->col, msg,
                  "expected", "a scalar or str operand", "got", tn, (const char *)NULL);
        return 1;
    }
    return 0;
}
/* `str + str`: the message and `fix` 127.140 settled (see its note below). */
static void str_plus_str(Ctx *cx, const Node *n) {
    if (!tc_can_emit(cx)) return;
    diag_emit(DIAG_ERROR, E4031, n->start, n->line, n->col,
              "'+' requires numeric operands: both sides are 'str', and toke "
              "does not overload '+' for string concatenation",
              "expected", "a numeric type", "got", "str",
              "fix",
              "`+` is numeric-only in toke. For string templates use "
              "interpolation \"\\(a)\\(b)\"; for pairwise joining use "
              "s.concat(a;b); for delimiter-joined collections use "
              "s.join(sep;arr); for dynamic accumulation use "
              "s.builder()/s.add()/s.build(). See ADR-0004.",
              (const char *)NULL);
}
/* 127.765: `t`, beside `o`, is a type the operator `op` never takes. */
static int no_operand(int op, const Type *t, const Type *o) {
    switch (t ? t->kind : TY_UNKNOWN) {
    case TY_STR: case TY_MAP: case TY_FUNC: return 1;
    /* beside an operand nothing is known of, `crc&1==1` is accepted as before */
    case TY_BOOL:   return op != TK_AND && op != TK_OR && o && o->kind != TY_UNKNOWN;
    case TY_STRUCT: return !opaque_handle_type(t);
    case TY_ARRAY:  return op != TK_PLUS || (o && o->kind != TY_UNKNOWN && o->kind != TY_ARRAY);
    default:        return 0;
    }
}
static void refuse_array_equality(Ctx *cx, const Node *node,
                                  const Type *l, const Type *r) {
    if (!l || !r) return;
    const char *op = node->op == TK_EQ ? "==" : "!=";
    const Node *ln = node->child_count > 0 ? node->children[0] : NULL;
    const Node *rn = node->child_count > 1 ? node->children[1] : NULL;
    int l_empty = ln && ln->kind == NODE_ARRAY_LIT && ln->child_count == 0;
    int r_empty = rn && rn->kind == NODE_ARRAY_LIT && rn->child_count == 0;
    const Node *xn = NULL;
    const Type *xt = NULL;
    if (r_empty && !l_empty) { xn = ln; xt = l; }
    else if (l_empty && !r_empty) { xn = rn; xt = r; }
    char fix[192];
    const char *fixp = NULL;
    char nm[128];
    /* A name TOKSTR would truncate gets no fix rather than a wrong one. */
    if (xn && xn->kind == NODE_IDENT && xt && xt->kind == TY_ARRAY
        && xn->tok_len > 0 && xn->tok_len < (int)sizeof nm) {
        TOKSTR(nm, cx->src, xn);
        snprintf(fix, sizeof fix, "%s.len%s0", nm, op);
        fixp = fix;
    }
    char ltn[96], rtn[96], msg[384];
    snprintf(ltn, sizeof ltn, "%s", type_name(l));
    snprintf(rtn, sizeof rtn, "%s", type_name(r));
    snprintf(msg, sizeof msg,
             "'%s' does not compare arrays ('%s' %s '%s'): toke has no array "
             "equality; test emptiness with .len or compare the elements",
             op, ltn, op, rtn);
    /* `got` is the array the comparison is about.  With exactly one operand
     * the literal `@()` and the other an array, that is the other operand
     * (`@()==x`, x of type @i64, reports '@(i64)', not the literal's
     * '@(?)'); otherwise it is the left operand if that is an array, else
     * the right. */
    const char *got = (xt && xt->kind == TY_ARRAY) ? (xn == ln ? ltn : rtn)
                    : l->kind == TY_ARRAY ? ltn : rtn;
    if (fixp)
        diag_emit(DIAG_ERROR, E4031, node->start, node->line, node->col, msg,
                  "expected", "a scalar or str operand", "got", got,
                  "fix", fixp, (const char *)NULL);
    else
        diag_emit(DIAG_ERROR, E4031, node->start, node->line, node->col, msg,
                  "expected", "a scalar or str operand", "got", got,
                  (const char *)NULL);
}


/* 127.725: a literal's element is read, and stored, as a value: an error union
 * there kept its filler and lost its error.  The element's type. */
static Type *union_elem(Ctx *cx, const Node *e, Type *t) {
    if (!union_value_use(cx, e, t, NULL, "an element of a literal")) return t;
    return t->slot_lower ? t->slot_lower : t->elem ? t->elem : t;
}
/* Does the name `id` refer to a local bound outside the closure it is in? */
static int captured_binding(Ctx *cx, const Node *id) {
    const Node *b = fnval_binding(cx, id), *root = cx->fn_node ? cx->fn_node : cx->root;
    const Node *use = in_tree_use(cx, id);
    if (!b || (b->kind != NODE_BIND_STMT && b->kind != NODE_MUT_BIND_STMT)) return 0;
    for (const Node *n = root; n; ) {
        const Node *in = NULL;
        for (int i = 0; i < n->child_count && !in; i++)
            if (n->children[i] && node_contains(n->children[i], use)) in = n->children[i];
        if (!in || in == use) return 0;
        if (in->kind == NODE_CLOSURE && !node_contains(in, b)) return 1;
        n = in;
    }
    return 0;
}
static Type *infer(Ctx *cx, const Node *node) {
    Type *t = infer_impl(cx, node);
    /* 127.244: a slot error union is judged as `T!E` but lowered as before. */
    if (node) ((Node *)node)->rtype = (t && t->slot_lower) ? t->slot_lower : t;
    if (node && node->kind == NODE_IDENT && t && t->kind == TY_ERROR_TYPE
        && captured_binding(cx, node)) {
        /* 127.725: a closure's environment holds the value, not the error */
        union_value_use(cx, node, t, NULL, "a closure that captures it");
        return mk_type(cx->env->arena, TY_UNKNOWN);
    }
    return t;
}
/* 127.223 item 2 — the declared return type of a call whose callee is a
 * local bound to a closure literal (`let sum=fn(x:@i64):i64{..}; sum(a)`),
 * or NULL.  The call was TY_UNKNOWN, so the emitter fell back to its own
 * name-keyed table and read a same-named MODULE function's return type:
 * with `f=sum(a:$str):$str` in the module, `"\(sum(@(1;2)))"` inside a
 * closure rendered the closure's i64 result as a string pointer (exit 139),
 * and a str-returning closure interpolated as an address.  Only the return
 * type is answered; argument checking against the closure's parameters is
 * 124.0c item 2. */
static Type *closure_local_call_ret(Ctx *cx, const Node *call) {
    if (!call || call->child_count < 1 || !call->children[0]
        || call->children[0]->kind != NODE_IDENT) return NULL;
    char nb[128]; TOKSTR(nb, cx->src, call->children[0]);
    const Node *bn = local_in_force(cx, nb, (int)strlen(nb), call);
    if (!bn || (bn->kind != NODE_BIND_STMT && bn->kind != NODE_MUT_BIND_STMT))
        return NULL;
    const Node *init = bn->child_count == 2 ? bn->children[1]
                     : bn->child_count > 2 ? bn->children[2] : NULL;
    if (!init || init->kind != NODE_CLOSURE) return NULL;
    for (int i = 0; i < init->child_count; i++) {
        const Node *ch = init->children[i];
        if (ch && ch->kind == NODE_RETURN_SPEC && ch->child_count > 0) {
            Type *rt = resolve_return_spec(cx, ch);
            return rt && rt->kind != TY_UNKNOWN ? rt : NULL;
        }
    }
    return NULL;
}

static int type_as_value(Ctx *cx, const Node *n);
static Type *infer_impl(Ctx *cx, const Node *node) {
    if (!node) return mk_type(cx->env->arena, TY_UNKNOWN);
    Arena *A = cx->env->arena;
    switch (node->kind) {

    /* ── Literals ────────────────────────────────────────────────────────
     * Each literal kind maps to exactly one primitive type.  No inference
     * is needed; the type is determined by the token kind alone.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_INT_LIT:   return mk_type(A,TY_I64);
    case NODE_FLOAT_LIT: return mk_type(A,TY_F64);
    case NODE_STR_LIT:   check_interp_composites(cx, node); return mk_type(A,TY_STR);
    case NODE_BOOL_LIT:  return mk_type(A,TY_BOOL);

    /* ── Struct literal ───────────────────────────────────────────────────
     * A struct literal uses the type name as its token (e.g. "Point{x: 1;
     * y: 2}").  resolve_type looks up the T= declaration and builds the
     * TY_STRUCT.  Each NODE_FIELD_INIT child's value expression is also
     * inferred to ensure field initialisers are type-checked.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_STRUCT_LIT: {
        Type *st = resolve_type(cx, node);
        /* 127.385: a variant literal of a SUM another user module exports
         * (`$sh{$ci:1}`) is typed by resolve_type as the sum; it was
         * unknown, so `let b:str=$sh{$ci:1}` and `l.pr($sh{$ci:1})` passed
         * --check where one module says E4031.  A std sum stays unknown. */
        /*
         * 136.29: a literal naming a field the struct does not declare was
         * accepted and WROTE somewhere it should not — struct_field_index()
         * answers 0 for "not found", so `Point{x:1;y:2;z:3}` stored 3 over
         * slot 0 and `p.x` read back 3.  With 127.89 (the read side) that
         * meant neither direction of struct field access was checked.
         *
         * Only a struct whose layout is actually established is checked; a
         * sum-type literal names a VARIANT, not a field, and its layout is
         * the 2-slot box, so it is left to the variant checks.  A zero-field
         * record (an opaque .tki handle) has no writable slot at all, which
         * the same message states correctly.
         */
        int is_sum_lit = 0;
        if (st && st->kind == TY_STRUCT && st->name) {
            const ImportedType *it = cx->env->names
                ? imported_type_lookup(cx->env->names, st->name) : NULL;
            if (it && it->is_sum) is_sum_lit = 1;
        }
        /* 127.365: a LOCAL sum type also resolves to a TY_STRUCT, whose
         * "fields" are its variants; a variant literal (`$sh{$sq:2}`,
         * `$greperr{$nopattern:0}`) names exactly one of them.  Only a
         * literal of a type known to be a record (reraise_err_shape 1:
         * local fields with no `$`, or an imported non-sum) is judged for
         * omitted or repeated fields. */
        int is_record_lit = !is_sum_lit && st && st->kind == TY_STRUCT
            && st->name && reraise_err_shape(cx, st->name) == 1;
        int lit_unknown_field = 0;      /* an E4025 in this literal (127.365) */
        /* Infer types of field init value expressions so they are type-checked. */
        for (int i=0;i<node->child_count;i++) {
            const Node *fi = node->children[i];
            if (!fi || fi->kind != NODE_FIELD_INIT) continue;
            /* 138.13 (GB): `$w{l:$internal}` -- a type standing as a field
             * VALUE.  Codegen rejects it with E4033 at build; say so at
             * --check, as bind/assign/argument already do (127.227). */
            Type *fvt = NULL;
            if (fi->child_count > 0 && !type_as_value(cx, fi->children[0]))
                fvt = infer(cx, fi->children[0]);
            if (fvt && st && st->kind == TY_STRUCT) {                 /* 127.714 */
                const Type *slot = imported_field_type(cx, st, fi);
                if (slot) check_field_value(cx, fi->children[0], fvt, slot);
            }
            if (is_sum_lit || !st || st->kind != TY_STRUCT || fi->tok_len <= 0) continue;
            char fnb[128]; TOKSTR(fnb,cx->src,fi);
            if (!fnb[0]) continue;
            int found = 0;
            for (int f=0; f<st->field_count && !found; f++)
                if (st->field_names[f] && strcmp(st->field_names[f],fnb)==0) {
                    found = 1;
                    if (fi->child_count > 0 && st->field_types) {
                        check_fnval_err_slot(cx, fi->children[0], fvt, st->field_types[f]);
                        check_field_value(cx, fi->children[0], fvt, st->field_types[f]);
                    }
                }
            if (found) continue;
            /* A struct declared with no fields at all is a shape this checker
             * cannot speak for (a forward/opaque declaration); only complain
             * when the layout names something. */
            if (st->field_count <= 0) continue;
            lit_unknown_field = 1;
            if (tc_first_report(cx, fi) && tc_can_emit(cx)) {
                char msg[256];
                snprintf(msg,sizeof(msg),"struct '%s' has no field '%s'",
                         st->name?st->name:"?",fnb);
                diag_emit(DIAG_ERROR,E4025,fi->start,fi->line,fi->col,msg,
                          "expected","a valid field name","got",fnb,
                          (const char*)NULL);   /* 127.243: no advice fix */
            }
        }
        if (is_record_lit && st->field_count > 0 && st->field_names)
            check_record_lit_fields(cx, node, st, lit_unknown_field);
        return st;
    }

    /* ── Array literal ────────────────────────────────────────────────────
     * Infers the element type from the first element.  An empty array
     * literal [] gets elem = TY_UNKNOWN, which is compatible with any
     * target type via the types_equal TY_UNKNOWN rule.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_ARRAY_LIT: {
        Type *at = mk_type(A, TY_ARRAY);
        if (!at) return mk_type(A, TY_UNKNOWN);
        /* A typed-EMPTY literal `@($f64)` carries its element type as a
         * type node, not a value.  infer() has no case for a type node and
         * its default returns TY_VOID, so `@($f64)` typed as @(void) and
         * `a=a+@(3.0)` was a false E4031 — dormant until 127.129 typed
         * un-annotated ARRAY_LIT bindings, then live (test_f64_array.tk,
         * GAM-117, the typed_empty_array fixture).  The set of type-node
         * kinds is the emitter's own (llvm.c NODE_ARRAY_LIT: "skip
         * type-annotation children"), so the two agree on what is an
         * annotation. */
        const Node *c0 = node->child_count > 0 ? node->children[0] : NULL;
        if (c0 && (c0->kind == NODE_TYPE_IDENT || c0->kind == NODE_TYPE_EXPR ||
                   c0->kind == NODE_ARRAY_TYPE || c0->kind == NODE_MAP_TYPE ||
                   c0->kind == NODE_FUNC_TYPE  || c0->kind == NODE_PTR_TYPE ||
                   c0->kind == NODE_SC_TYPE))   /* 127.570 */
            at->elem = resolve_type(cx, c0);
        else if (c0)
            at->elem = union_elem(cx, c0, infer(cx, c0));
        else
            at->elem = mk_type(A, TY_UNKNOWN);
        /* 138.9 (T-24): only the FIRST element was ever inferred, so the
         * rest were neither type-checked nor compared with it.
         * `@(st.items;e)` -- an @($entry) and an $entry, written where an
         * append was meant -- built a two-element array of mixed kinds that
         * nothing rejected; its length was 2 whatever st.items held.  Every
         * element is inferred now, and one whose established type the first
         * element's does not admit is E4031 (an integer literal narrows as
         * everywhere else; an unknown type is not judged).  No `fix`: an
         * append, a wrap or a different element are all plausible. */
        const Type *el0 = c0 ? judged(cx, c0, at->elem) : NULL;       /* 127.714 */
        if (c0 && el0 && el0->kind != TY_UNKNOWN
            && !(c0->kind == NODE_TYPE_IDENT || c0->kind == NODE_TYPE_EXPR ||
                 c0->kind == NODE_ARRAY_TYPE || c0->kind == NODE_MAP_TYPE ||
                 c0->kind == NODE_FUNC_TYPE  || c0->kind == NODE_PTR_TYPE ||
                 c0->kind == NODE_SC_TYPE)) {   /* 127.570 */
            for (int i = 1; i < node->child_count; i++) {
                const Node *ei = node->children[i];
                if (!ei) continue;
                Type *it = union_elem(cx, ei, infer(cx, ei));
                const Type *et = judged(cx, ei, it);
                if (!et || et->kind == TY_UNKNOWN) continue;
                if (types_compat(et, el0) || lit_narrows(cx->src, ei, el0))
                    continue;
                /* `@(1;x)` with x:u8 -- the literal first element adopts. */
                if (lit_narrows(cx->src, c0, et)) { at->elem = it; el0 = it; continue; }
                if (tc_first_report(cx, ei) && tc_can_emit(cx)) {
                    char msg[320], en[96], gn[96];
                    snprintf(en, sizeof en, "%s", type_name(el0));
                    snprintf(gn, sizeof gn, "%s", type_name(et));
                    snprintf(msg, sizeof msg,
                             "array literal elements must share one type: "
                             "element %d is '%s', the first is '%s'",
                             i + 1, gn, en);
                    diag_emit(DIAG_ERROR, E4031, ei->start, ei->line, ei->col, msg,
                              "expected", en, "got", gn, (const char *)NULL);
                }
                break;
            }
        } else {
            for (int i = 1; i < node->child_count; i++)
                if (node->children[i])
                    union_elem(cx, node->children[i], infer(cx, node->children[i]));
        }
        return at;
    }

    /* ── Map literal ──────────────────────────────────────────────────────
     * Infers key and value types from the first NODE_MAP_ENTRY child.
     * Subsequent entries are validated for consistency — all keys must
     * share the same type and all values must share the same type.
     * Mismatches emit E4043.  An empty map literal gets TY_UNKNOWN for
     * both key and value types.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_MAP_LIT: {
        Type *mt = mk_type(A, TY_MAP);
        if (!mt) return mk_type(A, TY_UNKNOWN);
        Type *kt = NULL, *vt = NULL; const Type *jv0 = NULL;
        /* 127.226: the typed-EMPTY map `@($str:$i64)` / `@($str:@($tok))`,
         * the map counterpart of the typed-empty array `@($f64)` (see the
         * NODE_ARRAY_LIT case above): one entry whose key is a type and whose
         * value is a type or itself a typed-empty literal.  It used to build
         * a ONE-entry map keyed by whatever a type node lowers to, typed
         * @(void:void).  The key and value nodes get their resolved types as
         * rtype so the emitter's int-key / str-value tags read them. */
        if (map_lit_typed_empty(node)) {
            Node *e0 = node->children[0];
            Node *k0 = e0->children[0], *v0 = e0->children[1];
            kt = resolve_type(cx, k0);
            k0->rtype = kt;
            if (map_type_node(v0)) { vt = resolve_type(cx, v0); v0->rtype = vt; }
            else vt = infer(cx, v0);
            mt->elem = kt ? kt : mk_type(A, TY_UNKNOWN);
            mt->field_count = 1;
            mt->field_types = (Type **)arena_alloc(A, (int)sizeof(Type *));
            if (mt->field_types) mt->field_types[0] = vt ? vt : mk_type(A, TY_UNKNOWN);
            return mt;
        }
        /* Anywhere else a type in a map entry is not a value: `@($str:1)`
         * keyed the map by an undefined value and typed the key 'void'. */
        for (int i = 0; i < node->child_count; i++) {
            const Node *entry = node->children[i];
            if (!entry || entry->kind != NODE_MAP_ENTRY) continue;
            for (int j = 0; j < entry->child_count && j < 2; j++) {
                const Node *tn = entry->children[j];
                if (!map_type_node(tn)) continue;
                if (tc_first_report(cx, tn) && tc_can_emit(cx)) {
                    char tb[128]; TOKSTR(tb, cx->src, tn);
                    char msg[320];
                    snprintf(msg, sizeof msg,
                             "'%s%s' is a type, not a value, in the %s "
                             "position of a map literal entry (an empty typed "
                             "map puts a type on both sides: @($str:$i64))",
                             tn->kind == NODE_TYPE_IDENT ? "$" : "", tb,
                             j == 0 ? "key" : "value");
                    diag_emit(DIAG_ERROR, E4033, tn->start, tn->line, tn->col,
                              msg, "expected", "a value", "got", tb,
                              (const char *)NULL);
                }
                return mk_type(A, TY_UNKNOWN);
            }
        }
        for (int i = 0; i < node->child_count; i++) {
            const Node *entry = node->children[i];
            if (!entry || entry->kind != NODE_MAP_ENTRY) continue;
            Type *ek = entry->child_count > 0 ? infer(cx, entry->children[0]) : mk_type(A, TY_UNKNOWN);
            Type *ev = entry->child_count > 1
                     ? union_elem(cx, entry->children[1], infer(cx, entry->children[1]))   /* 127.725 */
                     : mk_type(A, TY_UNKNOWN);
            const Type *jv = entry->child_count > 1                    /* 127.714 */
                           ? judged(cx, entry->children[1], ev) : ev;
            if (!kt) { kt = ek; vt = ev; jv0 = jv; }
            else {
                if (ek->kind != TY_UNKNOWN && kt->kind != TY_UNKNOWN && !types_equal(kt, ek)) {
                    if (tc_can_emit(cx)) {
                        char msg[256];
                        snprintf(msg, sizeof(msg), "inconsistent map key type: expected '%s', got '%s'", type_name(kt), type_name(ek));
                        diag_emit(DIAG_ERROR, E4043, entry->start, entry->line, entry->col, msg,
                                  "expected", type_name(kt), "got", type_name(ek),
                                  "fix", "all map keys must have the same type", (const char *)NULL);
                    }
                }
                if (jv->kind != TY_UNKNOWN && jv0->kind != TY_UNKNOWN && !types_equal(jv0, jv)) {
                    if (tc_can_emit(cx)) {
                        char msg[256];
                        snprintf(msg, sizeof(msg), "inconsistent map value type: expected '%s', got '%s'", type_name(jv0), type_name(jv));
                        diag_emit(DIAG_ERROR, E4043, entry->start, entry->line, entry->col, msg,
                                  "expected", type_name(jv0), "got", type_name(jv),
                                  "fix", "all map values must have the same type", (const char *)NULL);
                    }
                }
            }
        }
        mt->elem = kt ? kt : mk_type(A, TY_UNKNOWN);
        mt->field_count = 1;
        mt->field_types = (Type **)arena_alloc(A, (int)sizeof(Type *));
        if (mt->field_types) mt->field_types[0] = vt ? vt : mk_type(A, TY_UNKNOWN);
        return mt;
    }

    /* ── Identifier ──────────────────────────────────────────────────────
     * Resolves the identifier's type by looking up its declaration:
     *   1. Module scope (tc_lookup) — covers top-level binds and functions.
     *   2. If not found and we are inside a function, scan the function's
     *      NODE_PARAM children for a matching parameter name.
     *   3. From the declaration, extract the type from:
     *      - Explicit type annotation (child[1] of a bind/param).
     *      - Inferred from the initialiser expression (child[2] of a bind).
     *      - TY_FUNC for function declarations.
     * Returns TY_UNKNOWN if the name cannot be resolved (the name resolver
     * will have already emitted an error for truly undefined names).
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_IDENT: {
        char nb[128]; TOKSTR(nb,cx->src,node);
        int nlen=(int)strlen(nb);
        /* 127.195: an `mt` arm binding shadows everything outside its arm. */
        if (cx->armb_count>0) {
            Type *abt=arm_bind_lookup(cx,nb,nlen,node);
            if (abt) return abt;
        }
        /* 127.136 — PARAMETERS ARE LOOKED UP FIRST, before module scope.
         *
         * This lookup used to consult module scope first and fall back to the
         * parameters only when module scope had nothing, which inverts
         * lexical scoping: a parameter is in an inner scope and shadows a
         * module-level declaration of the same name. The consequence was that
         * `f=page(page:i64):i64{ <page+1 }` — a perfectly legal program, and
         * `page` is not an exotic parameter name for a document library —
         * resolved `page` in the body to the FUNCTION, inferred TY_FUNC, and
         * failed with `E4031: expected 'func', got 'i64'` plus the
         * unactionable fix "cast RHS to func using 'as'".
         *
         * Note where the defect was and was not: the NAME RESOLVER is
         * correct. resolve_func (names.c) inserts each NODE_PARAM into
         * fn_scope, whose parent is module_scope, so scope_lookup already
         * finds the parameter first. The type checker keeps its own ad-hoc
         * walk, and that walk had the two scopes the wrong way round.
         *
         * Only the PARAMETER lookup is moved ahead of module scope. Local
         * `let` bindings are deliberately left where they were: they are
         * found by find_binding_node, which searches the whole function body
         * regardless of block nesting or position, so promoting them too
         * would let a binding in a nested branch shadow a module function
         * everywhere in the function — rejecting correct programs to fix
         * incorrect ones (AGENTS.md §2; 136.36 is the case study). A local
         * `let` that shadows a module-level function is a separate defect and
         * is reported as one.
         *
         * 127.751: the function's parameter answers only where it is the
         * binding in force.  A `let`, loop variable or closure parameter of
         * its name shadows it, and was typed as the parameter: a false E4031
         * or E4036, or an i1 printed as a str (E9003). */
        const Node *inner=NULL;
        if (cx->fn_node) {
            for (int pi=0;pi<cx->fn_node->child_count;pi++) {
                const Node *pc=cx->fn_node->children[pi];
                if (!pc) continue;
                if (pc->kind==NODE_PARAM&&pc->child_count>0) {
                    char pn[128]; TOKSTR(pn,cx->src,pc->children[0]);
                    if (strcmp(pn,nb)!=0||pc->child_count<2) continue;
                    const Node *lb=tk_binder_at(cx->fn_node,cx->src,in_tree_use(cx,node),nb,nlen,NULL);
                    if (lb&&lb->kind==NODE_PARAM) pc=lb;
                    else if (lb&&lb->kind!=NODE_MATCH_ARM) { inner=lb; break; }
                    return pc->child_count>1&&pc->children[1]
                         ? resolve_type(cx,pc->children[1]) : mk_type(A,TY_UNKNOWN);
                }
            }
        }
        Decl *d=tc_lookup(cx->env->names->module_scope,nb,nlen);
        /* 127.169: a local binding in force at this use shadows a module
         * declaration of the same name, exactly as codegen resolves it
         * (local_in_force).  `f=c(p:$str):$str{let base="x";<base}` beside a
         * module `f=base(..)` typed `base` as the function: a false E4031
         * "expected str, got func" on stdlib/path.tk (a file removed later,
         * 135.14). */
        const Node *shadow=inner?inner:(d&&d->def_node)?local_in_force(cx,nb,nlen,node):NULL;
        /* 127.469: the lexical binder in force, searched from the enclosing
         * function or, outside one, from the module root.  A closure's own
         * parameter shadows the module declaration (`let ad=fn..;` then
         * `fn(ad:i64):i64{<ad*2}` typed `ad` as the function: a false
         * E4031), and so does a local or loop variable of a module-level
         * closure, which local_in_force (function bodies only) never sees. */
        if (d&&d->def_node&&!shadow) {
            const Node *lroot=cx->fn_node?cx->fn_node:cx->root;
            const Node *lb=lroot?tk_binder_at(lroot,cx->src,in_tree_use(cx,node),nb,nlen,NULL):NULL;
            if (lb&&lb->kind==NODE_PARAM)
                return lb->child_count>1&&lb->children[1]
                     ? resolve_type(cx,lb->children[1]) : mk_type(A,TY_UNKNOWN);
            if (lb&&!cx->fn_node&&closure_between(cx->root,lb)
                &&(lb->kind==NODE_BIND_STMT||lb->kind==NODE_MUT_BIND_STMT
                   ||lb->kind==NODE_LOOP_INIT))
                shadow=lb;
        }
        /* If not found at module scope, check current function's local binds. */
        if (((!d||!d->def_node)&&cx->fn_node)||shadow) {
            /* Search the function body for local bindings with type annotations. */
            const Node *bn=shadow?shadow:binding_before(cx,nb,nlen,node);
            /* 127.625: a closure parameter in force here (find_binding_before
             * hands it back) is of its declared type. */
            if (bn && bn->kind==NODE_PARAM)
                return bn->child_count>1&&bn->children[1]
                     ? resolve_type(cx,bn->children[1]) : mk_type(A,TY_UNKNOWN);
            if (bn && (bn->kind==NODE_BIND_STMT||bn->kind==NODE_MUT_BIND_STMT)) {
                /* Annotated `let x:T=init` → type at [1]. */
                if (bn->child_count>2&&bn->children[1]) return resolve_type(cx,bn->children[1]);
                /* Un-annotated `let x=init`: infer the init, but only adopt it
                 * when it is a MAP (113.B.12 — map-typed locals need their type
                 * so .get/.set resolve). For other inits keep the prior
                 * TY_UNKNOWN behaviour to avoid surfacing latent E4031s on
                 * array returns etc. (narrow blast radius). */
                if (bn->child_count>1&&bn->children[1]) {
                    /* Struct-literal / field-access inits (the B.12 chain),
                     * plus 127.40: a call's declared return type and the
                     * type of the binding an identifier init refers to. */
                    Type *it=bind_init_type(cx,bn);
                    if (it) return it;
                    return mk_type(A,TY_UNKNOWN);
                }
            }
            /* 127.178: a loop variable `lp(let v=init;..)` — LOOP_INIT is
             * [name, init].  find_binding_before has resolved it since
             * cc2ac3e, but only BIND/MUT_BIND were typed, so `v as u64` on a
             * `lp(let v=0;..)` counter lost the W1001 it had drawn (from the
             * wrong, earlier binding) before the lookup was fixed.  An
             * integer literal is i64 (the same answer infer() gives the
             * literal); any other initialiser takes the un-annotated `let`
             * rules in bind_init_type, so a loop variable is typed exactly
             * when the equivalent `let` would be. */
            if (bn && bn->kind==NODE_LOOP_INIT && bn->child_count>1 && bn->children[1]) {
                if (bn->children[1]->kind==NODE_INT_LIT) return mk_type(A,TY_I64);
                Type *it=bind_init_type(cx,bn);
                if (it) return it;
                return mk_type(A,TY_UNKNOWN);
            }
            if (shadow) return mk_type(A,TY_UNKNOWN);   /* never the module decl */
        }
        if (!d||!d->def_node) return mk_type(A,TY_UNKNOWN);
        const Node *def=d->def_node;
        if ((def->kind==NODE_BIND_STMT||def->kind==NODE_MUT_BIND_STMT)) {
            /* Annotated `let x:T=init` → [name, type, init]: type is at [1]. */
            if (def->child_count>2&&def->children[1]) return resolve_type(cx,def->children[1]);
            /* Un-annotated `let x=init`: adopt map/struct (113.B.12) and, per
             * 127.40, a user call's declared return type / an identifier
             * init's binding type. */
            if (def->child_count>1&&def->children[1]) {
                Type *it=bind_init_type(cx,def);
                if (it) return it;
                return mk_type(A,TY_UNKNOWN);
            }
        }
        if (def->kind==NODE_PARAM&&def->child_count>1&&def->children[1])
            return resolve_type(cx,def->children[1]);
        /* 127.310: a module constant is of its declared type. */
        if (def->kind==NODE_CONST_DECL&&def->child_count>2&&def->children[2])
            return resolve_type(cx,def->children[2]);
        /* 124.0c item 2: a function named bare is a value of its signature
         * (`ap(inc;5)` against a `(i64):i64` parameter). */
        if (def->kind==NODE_FUNC_DECL) return params_sig(cx,def,0);
        return mk_type(A,TY_UNKNOWN);
    }

    /* ── Unary expression ─────────────────────────────────────────────────
     * Currently only unary minus (-) is type-checked.  The operand must be
     * i64 or f64 — applying minus to bool, str, or struct types is an
     * error (E4031).  u64 is excluded because negation of an unsigned
     * value is not meaningful in Profile 1.
     *
     * The result type is the same as the operand type (i64 stays i64,
     * f64 stays f64).
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_UNARY_EXPR: {
        Type *op=node->child_count>0?infer(cx,node->children[0]):mk_type(A,TY_UNKNOWN);
        /* 127.570: nor of a unary operator. */
        if (cx->has_sc&&node->child_count>0
            &&handle_value_use(cx,node->children[0],op,
                               node->op==TK_BANG?"the operator '!'":"the operator '-'"))
            return mk_type(A,TY_UNKNOWN);
        /* 127.323: `!` on a fallible bool (`!gb()`, `!m.get(k)`) negated
         * the zero filler on a failure -- read as a value: E4031. */
        if (node->op==TK_BANG&&node->child_count>0
            &&union_value_use(cx,node->children[0],op,"bool","the operand of '!'"))
            return mk_type(A,TY_UNKNOWN);
        if (node->op==TK_MINUS&&op->kind!=TY_UNKNOWN
            &&op->kind!=TY_I64&&op->kind!=TY_F64
            &&op->kind!=TY_I8&&op->kind!=TY_I16&&op->kind!=TY_I32
            &&op->kind!=TY_F32) {
            if (tc_can_emit(cx)) {
                char msg[128];
                snprintf(msg,sizeof(msg),"type mismatch: expected 'i64' or 'f64', got '%s'",type_name(op));
                /* 127.438: no `fix` -- the prose ("unary minus requires a
                 * signed numeric type") restated the error (AGENTS §6). */
                diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                          "expected","i64 or f64","got",type_name(op),(const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        if (node->op==TK_TILDE&&op->kind!=TY_UNKNOWN&&!is_integer(op)) {
            if (tc_can_emit(cx)) {
                char msg[128];
                snprintf(msg,sizeof(msg),"type mismatch: bitwise NOT requires integer type, got '%s'",type_name(op));
                /* 127.438: no `fix` -- the prose restated the error. */
                diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                          "expected","integer","got",type_name(op),(const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        return op;
    }

    /* ── Binary expression ────────────────────────────────────────────────
     * Arithmetic operators (+, -, *, /):
     *   Both operands must be numeric AND must have matching types.
     *   Profile 1 has no implicit widening — i64 + f64 is an error.
     *   The result type is the common operand type.
     *
     * Comparison operators (<, >, ==):
     *   Both operands must have matching types (including non-numeric
     *   types like str == str).  The result type is always TY_BOOL.
     *
     * If either operand is TY_UNKNOWN, the operand-type checks after the
     * unknown-operand early-out are skipped (poison propagation, semantics
     * §3.3).  Three checks run before that early-out, and two of them can
     * fire with an unknown operand: `+` between a str and an unresolved
     * operand (111.12), and `==` / `!=` with an array operand (138.20).
     * The array refusal runs first because its verdict does not depend on
     * the other side -- an array compares with nothing -- and so it also
     * catches an operand that is genuinely untyped rather than poisoned.
     * The cost is a second E4031, with no fix, when an earlier error left
     * the other operand unknown (`a==u`, pinned by C1810).  The struct/sum
     * refusal (138.9) needs both operands known and never fires there.
     * The fix hint suggests using 'as' to cast the RHS.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_BINARY_EXPR: {
        Type *l=node->child_count>0?infer(cx,node->children[0]):mk_type(A,TY_UNKNOWN);
        Type *r=node->child_count>1?infer(cx,node->children[1]):mk_type(A,TY_UNKNOWN);
        /* 127.570: a task handle is no operand (semantics.md 7.1.4). */
        if (cx->has_sc&&node->child_count>1) {
            char ob[16]; TOKSTR(ob,cx->src,node);
            char wh[64]; snprintf(wh,sizeof wh,"the operator '%s'",ob);
            int h0=handle_value_use(cx,node->children[0],l,wh);
            int h1=handle_value_use(cx,node->children[1],r,wh);
            if (h0||h1) return mk_type(A,TY_UNKNOWN);
        }
        /* 127.323: a comparison reads each operand's value.  An error-union
         * operand (a user `T!E`, a map lookup, a std `T!E`) compared the
         * zero filler on a failure: `str.toint("x")==str.toint("y")` was
         * true, and two same-typed unions passed types_compat, so only a
         * mixed pair was ever rejected.  Each union operand is E4031, no
         * fix, before any other rule. */
        if (node->child_count>1
            &&(node->op==TK_LT||node->op==TK_GT||node->op==TK_EQ
               ||node->op==TK_LE||node->op==TK_GE||node->op==TK_NE)) {
            const char *ops=node->op==TK_LT?"<":node->op==TK_GT?">":node->op==TK_EQ?"=="
                           :node->op==TK_LE?"<=":node->op==TK_GE?">=":"!=";
            char wh[64]; snprintf(wh,sizeof wh,"a comparison '%s'",ops);
            int u0=union_value_use(cx,node->children[0],l,NULL,wh);
            int u1=union_value_use(cx,node->children[1],r,NULL,wh);
            if (u0||u1) return mk_type(A,TY_BOOL);
        }
        /* Story 111.12: catch `+` between a known $str and a TY_UNKNOWN
         * operand BEFORE the early-return below. This is the slip-through
         * that caused FIN-079-style segfaults — type-checker silently
         * returns TY_UNKNOWN, codegen sees i8*+i8* and dispatches the
         * safety-net tk_str_concat which then walks an int as a string.
         * Emit the canonical-pattern E4031 here. */
        if (node->op==TK_PLUS &&
            ((l->kind==TY_STR && r->kind==TY_UNKNOWN) ||
             (l->kind==TY_UNKNOWN && r->kind==TY_STR))) {
            /* 127.173: this went through emit_mm, which formats the two
             * OPERAND types, so the headline named the unresolved side:
             * "expected 'unknown', got 'str'" (or the mirror image) — right
             * to reject, unreadable as a diagnosis.  The mismatch is between
             * what `+` requires and the str operand, as 127.140 states it
             * for str + str; `expected`/`got` say that.  The `fix` text is
             * unchanged. */
            if (tc_can_emit(cx))
                diag_emit(DIAG_ERROR, E4031, node->start, node->line, node->col,
                          "'+' requires numeric operands: one side is a 'str' "
                          "and the other's type could not be determined; toke "
                          "does not overload '+' for string concatenation",
                          "expected", "a numeric type", "got", "str",
                          "fix",
                          "`+` operand is $str and the other has unresolved type. "
                          "If both are $str, use s.concat(a;b) or interpolation "
                          "\"\\(a)\\(b)\". If the other is numeric, convert: "
                          "s.fromint(n) / s.format(f;\"%.4f\"). See ADR-0004.",
                          (const char *)NULL);
            return mk_type(A,TY_UNKNOWN);
        }
        /* 127.698: `<` of two arrays, maps, records or sums, and `==` of maps,
         * compared addresses or bytes.  Nothing orders them. */
        if (node->child_count>1&&refuse_compound_compare(cx,node,l,r)) return mk_type(A,TY_BOOL);
        /* `==` / `!=` the emitter has no equality for (138.9 T-14, 138.20
         * T-60).  These run before the unknown-operand early-out below: the
         * array refusal holds whatever the other operand is, and the
         * struct/sum one needs both sides known, so the early-out could
         * only hide the first.
         *
         * 138.9 (T-14): `==` / `!=` on two struct or sum values.  The
         * emitter has no structural equality for them: it compares the two
         * handles (`x==$lvl{$restricted:0}` with x returned from a function
         * was never true) or runs tk_str_cmp over the boxes, reading the tag
         * word as a C string and ignoring the payload.  Both answers are
         * wrong, so the comparison is refused rather than miscompiled.  An
         * opaque .tki handle (a zero-field record) and `$none` keep their
         * handle comparison.  No `fix`: matching on the variant, comparing a
         * field, or writing an eq function are all plausible. */
        if ((node->op==TK_EQ||node->op==TK_NE)
            &&l->kind==TY_STRUCT&&r->kind==TY_STRUCT
            &&!opaque_handle_type(l)&&!opaque_handle_type(r)
            &&!(l->name&&strcmp(l->name,"none")==0)
            &&!(r->name&&strcmp(r->name,"none")==0)) {
            if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                char msg[320], tn[96];
                snprintf(tn,sizeof tn,"%s",type_name(l));
                snprintf(msg,sizeof msg,
                         "'%s' does not compare struct or sum values ('%s'): "
                         "toke has no structural equality for them; match on "
                         "the variant or compare a field",
                         node->op==TK_EQ?"==":"!=",tn);
                diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                          "expected","a scalar or str operand","got",tn,
                          (const char*)NULL);
            }
            return mk_type(A,TY_BOOL);
        }
        /* 138.20 (loke T-60): `==` / `!=` with an array operand, whatever
         * the other operand is (owner decision 2026-11-15, register 1.2 (a)).
         * See refuse_array_equality for what the emitter did instead. */
        if ((node->op==TK_EQ||node->op==TK_NE)
            &&(l->kind==TY_ARRAY||r->kind==TY_ARRAY)) {
            if (tc_first_report(cx,node)&&tc_can_emit(cx))
                refuse_array_equality(cx,node,l,r);
            return mk_type(A,TY_BOOL);
        }
        if (l->kind==TY_UNKNOWN||r->kind==TY_UNKNOWN) return mk_type(A,TY_UNKNOWN);
        int arith=(node->op==TK_PLUS||node->op==TK_MINUS||node->op==TK_STAR||node->op==TK_SLASH);
        int cmp  =(node->op==TK_LT  ||node->op==TK_GT  ||node->op==TK_EQ
                  ||node->op==TK_LE ||node->op==TK_GE ||node->op==TK_NE);
        int logic=(node->op==TK_AND  ||node->op==TK_OR);
        int bitwise=(node->op==TK_AMP||node->op==TK_PIPE||node->op==TK_CARET
                   ||node->op==TK_SHL||node->op==TK_SHR);
        int modulo=(node->op==TK_PERCENT);
        /* 127.671: `%` on an operand of no numeric type, and a bitwise
         * operator on one that is no integer (`a%2` on an array, `"x"&1`) said "expected '@(i64)', got
         * 'i64'", naming the good side as the wrong one. */
        if (bitwise?(!is_integer(l)||!is_integer(r)):(modulo&&(!is_numeric(l)||!is_numeric(r)))) {
            operand_kind_mm(cx,node,l,r,modulo?"numeric":"integer");
            return mk_type(A,TY_UNKNOWN);
        }
        if (logic) {
            if (l->kind!=TY_BOOL) {
                /* 127.436: no `fix` -- the prose restated the error. */
                emit_mm(cx,node,mk_type(A,TY_BOOL),l,NULL);
                return mk_type(A,TY_BOOL);
            }
            if (r->kind!=TY_BOOL) {
                emit_mm(cx,node,mk_type(A,TY_BOOL),r,NULL);
                return mk_type(A,TY_BOOL);
            }
            return mk_type(A,TY_BOOL);
        }
        if (bitwise) {
            /* 127.230 item 4: the literal-adoption and widening rules the
             * arithmetic path applies (`b.get(i)<<8` on a @byte, now a u8
             * since `byte` resolves -- bench CRY-041). */
            if (is_integer(l)&&is_integer(r)&&!types_equal(l,r)) {
                int l_lit=node->children[0]&&node->children[0]->kind==NODE_INT_LIT;
                int r_lit=node->children[1]&&node->children[1]->kind==NODE_INT_LIT;
                /* a literal adopts an i64/u64 operand's type; with a
                 * narrower operand the result is i64 -- `b.get(o)<<8` does
                 * not fit a u8, and every integer is an i64 slot. */
                if (l_lit^r_lit) {
                    Type *o=l_lit?r:l;
                    if (o->kind==TY_I64||o->kind==TY_U64) return o;
                    return mk_type(A,TY_I64);
                }
                if (int_operand_widens(l,r)) return r;
                if (int_operand_widens(r,l)) return l;
            }
            if (!types_equal(l,r)) {      /* both integers here (127.671) */
                /* 127.436: no `fix` -- the prose restated the error. */
                emit_mm(cx,node,l,r,NULL);
                return mk_type(A,TY_UNKNOWN);
            }
            return l;
        }
        if (modulo) {
            /* Story 114.12: `%` is modulo on matching integers (srem) OR
             * matching floats (frem / fmod). Previously grouped with bitwise
             * (integer-only): a float modulo q%1.0 type-checked as i64, so
             * codegen stored a double into an i64 slot -> invalid LLVM. */
            int l_int=is_integer(l), r_int=is_integer(r);
            int l_flt=is_numeric(l)&&!l_int, r_flt=is_numeric(r)&&!r_int;
            if (l_int&&r_int) {
                /* untyped int literal adopts the other operand's integer type */
                int l_lit=node->children[0]&&node->children[0]->kind==NODE_INT_LIT;
                int r_lit=node->children[1]&&node->children[1]->kind==NODE_INT_LIT;
                if (!types_equal(l,r)&&(l_lit^r_lit))
                    return lit_operand_wide(cx->src,node,l,r)
                         ? mk_type(A,TY_I64) : l_lit?r:l;
                if (types_equal(l,r)) return l;
            } else if (l_flt&&r_flt&&types_equal(l,r)) {
                return l;
            }
            /* 127.436: no `fix` -- the prose restated the error. */
            emit_mm(cx,node,l,r,NULL);
            return mk_type(A,TY_UNKNOWN);
        }
        if (arith||cmp) {
            /* Epic 111 / ADR-0004: + is strictly numeric. When str+str is
             * attempted, point the author at the three canonical string-
             * building patterns instead of the generic "cast RHS" message. */
            if (arith && node->op==TK_PLUS &&
                l->kind==TY_STR && r->kind==TY_STR) {
                /* 127.140 — TWO defects shipped here together in 111.2, and
                 * both survived every gate because the headline was never
                 * read and the `fix` was never executed.
                 *
                 * (1) The `fix` said `s.join(arr;sep)`. That is the REVERSED
                 *     argument order. `str.join` is declared (stdlib/str.tki)
                 *     as `str.join(str; [str])` — the receiver is the
                 *     SEPARATOR and the array is the second argument. The
                 *     reversed call passes `--check` and exits 139 at run
                 *     time (127.5). AGENTS.md §3.1 forbids an incorrect `fix`
                 *     outright, and this is the field an automated repair
                 *     loop reads: the compiler was instructing the author
                 *     into a segfault and then accepting the result.
                 *     Verified correct order: `s.join(",";arr)` prints `a,b`.
                 *
                 * (2) The headline read `type mismatch: expected 'str', got
                 *     'str'` — identical on both sides, because emit_mm
                 *     formats the two OPERAND types and for `str + str` they
                 *     are the same type. The information was carried only by
                 *     the `fix`, and that one was wrong. Story 111.2 recorded
                 *     that this "produces a clear diagnostic"; it never did —
                 *     the headline has read that way since f20bc55, the
                 *     commit that introduced it.
                 *
                 * So this no longer goes through emit_mm: the mismatch is not
                 * between two operands, it is between what `+` requires and
                 * what both operands are, and `expected`/`got` now say that.
                 * The other three patterns in the `fix` were each executed
                 * before being kept: interpolation, s.concat and
                 * s.builder/s.add/s.build all produce "xy" for "x","y". */
                str_plus_str(cx,node);
                return mk_type(A,TY_UNKNOWN);
            }
            /* Untyped integer literals adopt the other operand's integer type:
             * `x as u64 + 1`, `u64v < 10`, etc. stay well-typed rather than
             * spuriously failing E4031. An integer literal is i64 by default,
             * but in mixed integer arithmetic/comparison it coerces to the
             * non-literal operand's type (u64 here). Pervasive index-math
             * pattern (ooke build.tk; corpus). */
            if ((arith||cmp) && is_integer(l) && is_integer(r) && !types_equal(l,r)) {
                int l_lit = node->children[0] && node->children[0]->kind==NODE_INT_LIT;
                int r_lit = node->children[1] && node->children[1]->kind==NODE_INT_LIT;
                /* 127.632: only a literal that fits a narrow operand adopts
                 * its type; past that, `b.get(i)*65536` is i64 arithmetic
                 * (int_operand_widens, below). */
                if ((l_lit ^ r_lit) && !lit_operand_wide(cx->src,node,l,r))
                    return cmp?mk_type(A,TY_BOOL):(l_lit?r:l);
            }
            /* Story 114.10: array concatenation via `+` (`arr + arr`,
             * `arr + @(x)`, `acc + @(x)`). Valid when both operands are arrays
             * with compatible element types — types_equal already treats a
             * TY_UNKNOWN elem as a wildcard, covering empty/typed-empty
             * literals. Returning the concrete array type lets a declared
             * `:@T` return value or a typed `@T` parameter round-trip instead
             * of spuriously failing E4031 ("expected 'array', got 'array'").
             * Previously only untyped (TY_UNKNOWN) array operands slipped
             * through the early-out above; typed ones hit the numeric reject. */
            if (arith && node->op==TK_PLUS &&
                l->kind==TY_ARRAY && r->kind==TY_ARRAY) {
                if (types_equal(l,r)) {
                    /* prefer the side carrying a concrete element type */
                    if (l->elem && l->elem->kind!=TY_UNKNOWN) return l;
                    return r;
                }
                /* 127.230 item 4: `padded+@(128)` on a @byte -- the
                 * literal side narrows to the typed side (lit_narrows). */
                if (lit_narrows(cx->src,node->children[1],l)) return l;
                if (lit_narrows(cx->src,node->children[0],r)) return r;
                /* 127.436: no `fix`.  The prose ("array concatenation
                 * requires matching element types") is not a repair, and
                 * errors.md gives an array of another element type none. */
                emit_mm(cx,node,l,r,NULL);
                return mk_type(A,TY_UNKNOWN);
            }
            /* 127.114/127.53: mixed integer widths widen to i64 rather than
             * demanding a cast — `i<arr.len`, `p*(arr.len-1)/100`.  This is
             * the comparison/arithmetic half of the owner's coercion decision;
             * int_widens_to carries the reasoning and the direction. */
            if ((arith||cmp) && is_integer(l) && is_integer(r)
                && !types_equal(l,r)
                && (int_operand_widens(l,r)||int_operand_widens(r,l))) {
                return cmp?mk_type(A,TY_BOOL):(int_operand_widens(l,r)?r:l);
            }
            /* 127.224 item 5: an arithmetic operand that is not numeric at
             * all (`true+false`, `b+1` on a bool) went through emit_mm below,
             * which formats the two OPERAND types — "expected 'bool', got
             * 'bool'" — and offered "cast RHS to bool using 'as'", which does
             * not make `+` legal on a bool.  Same repair 127.140 made for
             * str + str: say what the operator requires and what it got.  No
             * `fix`: whether the author meant a count, a logical operator or
             * a numeric field is not decidable here. */
            if (arith && (!is_numeric(l) || !is_numeric(r))) {
                /* Story 114.19c: `@(1)+x`, an array beside a scalar, lands
                 * here too (array + array is concatenation, above).  It went
                 * through emit_mm as "expected '@(i64)', got 'i64'" (127.671).
                 * No `fix` (127.436): `@(x)` is right only when the scalar is
                 * the intended element. */
                operand_kind_mm(cx,node,l,r,"numeric");
                return mk_type(A,TY_UNKNOWN);
            }
            if ((arith&&(!is_numeric(l)||!types_equal(l,r)))||(cmp&&!types_equal(l,r))) {
                char fix[96];
                /* 127.64: toke has no implicit int->float promotion (ADR: "no
                 * implicit coercions"), so a mixed int/float pair is a genuine
                 * E4031 — but "cast RHS to i64" is the WRONG remedy for
                 * `bytes/1048576.0`: truncating the float makes it integer
                 * division and silently changes the result, and the i64 then
                 * fails the f64 parameter it feeds. Name the operand that has
                 * to widen instead. AGENTS.md §6: the `fix` field is populated
                 * only when it is correct in every case the error is emitted. */
                /* 127.230 item 4: "cast RHS to <LHS type>" was offered for
                 * every other pair -- `s=="x"` against an i64, a u8 against
                 * an i32 -- where `as` is either not a conversion at all or
                 * changes the value.  Offered now only where the cast is
                 * certain (cast_fix_certain); otherwise no fix (AGENTS §6). */
                int has_fix=1;
                if (is_numeric(l)&&is_numeric(r)&&is_integer(l)&&!is_integer(r))
                    snprintf(fix,sizeof(fix),
                             "cast LHS to %s using 'as' "
                             "(toke has no implicit int/float promotion)",
                             type_name(r));
                else if (cast_fix_certain(r,l))
                    snprintf(fix,sizeof(fix),"cast RHS to %s using 'as'",type_name(l));
                else has_fix=0;
                emit_mm(cx,node,l,r,has_fix?fix:NULL);
                return cmp?mk_type(A,TY_BOOL):mk_type(A,TY_UNKNOWN);
            }
        }
        return cmp?mk_type(A,TY_BOOL):l;
    }

    /* ── Function call ────────────────────────────────────────────────────
     * Resolves the callee by name and validates each argument against the
     * corresponding parameter type.  Steps:
     *   1. Look up the callee in module scope.
     *   2. If not found or not a NODE_FUNC_DECL, infer argument types
     *      (for side-effect checking) and return TY_UNKNOWN.
     *   3. Walk the function's NODE_PARAM children in order, matching
     *      each to the corresponding argument (child[1+i] of the call
     *      node).  Emit E4031 if the argument type does not match.
     *   4. Infer any extra arguments beyond the parameter count.
     *   5. Find the NODE_RETURN_SPEC and resolve it to get the call's
     *      result type.  If no return spec exists, default to TY_VOID.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_CALL_EXPR: {
        if (node->child_count<1) return mk_type(A,TY_UNKNOWN);
        { int tv=0;                                   /* 127.227 item 1 */
          for (int i=1;i<node->child_count;i++) tv|=type_as_value(cx,node->children[i]);
          if (tv) return mk_type(A,TY_UNKNOWN); }
        if (withdrawn_call(cx,node)) {                /* 127.572 */
            for (int i=1;i<node->child_count;i++) infer(cx,node->children[i]);
            return mk_type(A,TY_UNKNOWN);
        }
        /* 127.570 (ADR-0017 D1.4, D4.2): `h()` reads the task handle h and
         * is of the task's result type T -- the error union for a fallible
         * task, so `h()!` and `mt h(){..}` work unchanged.  A handle takes no
         * arguments: `h(x)` is E4026 (semantics.md 7.1.4), no `fix`. */
        if (cx->has_sc) {
            Type *ht=handle_callee_type(cx,node->children[0]);
            if (ht) {
                ((Node *)node->children[0])->rtype=ht;
                int actual=node->child_count-1;
                for (int i=1;i<node->child_count;i++) infer(cx,node->children[i]);
                if (actual!=0&&tc_first_report(cx,node)&&tc_can_emit(cx)) {
                    char msg[256], gs[16];
                    snprintf(msg,sizeof msg,
                             "wrong number of arguments: '%s' is a task handle, "
                             "read by calling it with no arguments, h(); got %d",
                             type_name(ht),actual);
                    snprintf(gs,sizeof gs,"%d",actual);
                    diag_emit(DIAG_ERROR,E4026,node->start,node->line,node->col,msg,
                              "expected","0","got",gs,(const char*)NULL);
                }
                return ht->elem?ht->elem:mk_type(A,TY_UNKNOWN);
            }
        }
        /* 127.230 item 3: an immediately-invoked closure, `(fn():T{..})()`.
         * Every path below infers the ARGUMENTS (children 1..n) and never
         * the callee, so the closure's body was not type-checked at all:
         * `(fn():i64{<1+true})()` was clean, while the same closure bound
         * with `let` was E4031.  The row found it inside an interpolation,
         * but the interpolation is incidental -- the hole was every IIFE.
         * Walk the closure (its body, against its own return type, via the
         * NODE_CLOSURE case) and judge the call against its signature,
         * exactly as a call through a closure-valued local is judged. */
        if (node->children[0]->kind==NODE_CLOSURE) {
            Type *ft=infer(cx,node->children[0]);
            int actual=node->child_count-1;
            if (ft&&func_has_sig(ft)&&actual!=ft->field_count) {
                if (tc_can_emit(cx)) {
                    char msg[256], es[16], gs[16];
                    snprintf(msg,sizeof msg,
                             "wrong number of arguments: the closure is a function "
                             "of type '%s', which takes %d, got %d",
                             type_name(ft),ft->field_count,actual);
                    snprintf(es,sizeof es,"%d",ft->field_count);
                    snprintf(gs,sizeof gs,"%d",actual);
                    diag_emit(DIAG_ERROR,E4026,node->start,node->line,node->col,msg,
                              "expected",es,"got",gs,(const char*)NULL);
                }
                for (int i=1;i<node->child_count;i++) infer(cx,node->children[i]);
            } else {
                for (int i=1;i<node->child_count;i++) {
                    const Node *an=node->children[i];
                    const Type *at=judged(cx,an,infer(cx,an));
                    Type *pt=(ft&&func_has_sig(ft))?ft->field_types[i-1]:NULL;
                    if (at&&pt&&at->kind!=TY_UNKNOWN&&pt->kind!=TY_UNKNOWN
                        &&((!types_compat(at,pt)&&!lit_narrows(cx->src,an,pt))
                           ||forged_handle_arg(cx->src,an,at,pt)))   /* 138.35 */
                        emit_mm(cx,an,pt,at,NULL);
                }
            }
            return (ft&&ft->elem)?ft->elem:mk_type(A,TY_UNKNOWN);
        }
        /* 138.10 (N-3): `$name(..)` with no function `name` in the module is
         * a variant constructor -- `$ok(v)`, `$err(e)`, `$circle(r)` -- and
         * a constructor carries exactly one payload.  `<$ok()`, `$none()`
         * and `$ok(1;2)` passed --check and reached clang as E9003 on an
         * undefined `@ok`.  A `$foo()` that names a declared function
         * (n3c, n3f) is a call and is judged below as one.  No `fix`: the
         * missing or surplus payload is the program's to choose. */
        if (node->children[0]->kind==NODE_TYPE_IDENT) {
            char vb[128]; TOKSTR(vb,cx->src,node->children[0]);
            Decl *vd=tc_lookup(cx->env->names->module_scope,vb,(int)strlen(vb));
            int is_fn=vd&&vd->def_node&&vd->def_node->kind==NODE_FUNC_DECL;
            int nargs=node->child_count-1;
            if (!is_fn&&nargs!=1) {
                for (int i=1;i<node->child_count;i++) infer(cx,node->children[i]);
                if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                    char msg[320], gs[16];
                    snprintf(msg,sizeof msg,
                             "wrong number of arguments: '$%s(..)' is a variant "
                             "constructor (no function '%s' is declared), and a "
                             "constructor takes exactly one payload, got %d",
                             vb,vb,nargs);
                    snprintf(gs,sizeof gs,"%d",nargs);
                    diag_emit(DIAG_ERROR,E4026,node->start,node->line,node->col,msg,
                              "expected","1","got",gs,(const char*)NULL);
                }
                return mk_type(A,TY_UNKNOWN);
            }
            /* 127.725: `<$ok(bad(n))` returned the filler as an ok value. */
            if (!is_fn) {
                char what[160]; snprintf(what,sizeof what,"the constructor '$%s'",vb);
                union_value_use(cx,node->children[1],infer(cx,node->children[1]),NULL,what);
            }
        }
        char nb[128]; TOKSTR(nb,cx->src,node->children[0]);

        /* 124.0c item 2: a call through a function VALUE — a parameter of
         * function type, or a local bound to a closure, a function
         * reference, a copy of either, or a call that returns one — is
         * checked against that value's signature: the argument count
         * (E4026) and each argument's type (E4031).  Neither diagnostic
         * carries a `fix`: whether an argument is missing, surplus or
         * mistyped is not decidable from the call.  The callee's rtype is
         * recorded, which is what the emitter keys the indirect call on. */
        if (node->children[0]->kind==NODE_IDENT) {
            const Node *fb=fnval_binding(cx,node->children[0]);
            Type *ft=fnval_bind_sig(cx,fb,0);
            if (ft) {
                ((Node *)node->children[0])->rtype=ft;
                check_fnval_args(cx,node,ft,nb);
                return ft->elem?ft->elem:mk_type(A,TY_UNKNOWN);
            }
            /* 127.713: a parameter or local of a known type that is no
             * function: `let x=3;x(2)` answered 2. */
            if (fb||local_in_force(cx,nb,(int)strlen(nb),node)) {
                Type *xt=infer(cx,node->children[0]);
                /* 127.726: nor can one whose type is not known here: the
                 * call was lowered as its argument.  After another error the
                 * type may be unknown because of it. */
                if (xt&&xt->kind!=TY_FUNC
                    &&(xt->kind!=TY_UNKNOWN||diag_error_count()==0)) {
                    for (int i=1;i<node->child_count;i++) infer(cx,node->children[i]);
                    not_callable(cx,node,xt,nb);
                    return mk_type(A,TY_UNKNOWN);
                }
            }
        }
        /* 127.713: the callee is itself an expression -- a call's result
         * `mk(2)(5)`, an element `fs.get(0)(4)`, an `if`.  Nothing here
         * inferred it: the call was neither judged nor recorded, so it built
         * as `call @(` (E9003) or, with one argument, as that argument
         * (`fs.get(0)(4)` was 4).  It is a call through a function value
         * like the one above; anything else is not callable. */
        else if (node->children[0]->kind!=NODE_TYPE_IDENT
                 &&node->children[0]->kind!=NODE_FIELD_EXPR) {
            int ec0=diag_error_count();
            Type *ft=infer(cx,node->children[0]);
            if (ft&&func_has_sig(ft)) {
                ((Node *)node->children[0])->rtype=ft;
                check_fnval_args(cx,node,ft,NULL);
                return ft->elem?ft->elem:mk_type(A,TY_UNKNOWN);
            }
            for (int i=1;i<node->child_count;i++) infer(cx,node->children[i]);
            if (diag_error_count()==ec0) not_callable(cx,node,ft,NULL);
            return mk_type(A,TY_UNKNOWN);
        }

        Decl *d=tc_lookup(cx->env->names->module_scope,nb,(int)strlen(nb));
        /* 127.169: `let sum=fn..; sum(a)` calls the local closure in codegen,
         * so the module function `sum` must not be the signature checked. */
        if (d&&d->def_node&&d->def_node->kind==NODE_FUNC_DECL
            &&node->children[0]->kind==NODE_IDENT
            &&(local_in_force(cx,nb,(int)strlen(nb),node)
               ||arm_bind_lookup(cx,nb,(int)strlen(nb),node))) {
            for (int i=1;i<node->child_count;i++) infer(cx,node->children[i]);
            Type *crt=closure_local_call_ret(cx,node);
            return crt?crt:mk_type(A,TY_UNKNOWN);
        }
        if (!d||!d->def_node||d->def_node->kind!=NODE_FUNC_DECL) {
            /* 127.323: keep the inferred argument types -- a std or map
             * union's stored rtype is its slot_lower, not the union. */
            Type *uats[32]; int nuats=0;
            for (int i=1;i<node->child_count;i++) {
                Type *at=infer(cx,node->children[i]);
                if (nuats<32) uats[nuats++]=at;
            }
            { Type *crt=closure_local_call_ret(cx,node); if (crt) return crt; }
            int uec0=diag_error_count();
            /* 127.14: a `alias.method(...)` stdlib call the checker cannot
             * resolve — enforce the declared str parameters against the
             * argument types just inferred. */
            check_std_str_args(cx,node);
            /* 136.1: and enforce the .tki the alias was imported from —
             * arity and the member's existence, nothing wider. */
            check_tki_call(cx,node);
            check_tki_arg_types(cx,node);   /* 138.3 */
            check_user_fn_args(cx,node);    /* 127.377 */
            /* 124.2f: and reject a `str` in a parameter the runtime unpacks
             * as a toke [byte] array — the shape that made every string hash
             * to the digest of the empty string, and crashed on the second
             * call. */
            check_stdlib_byte_args(cx,node);
            /* 127.201: and a str/array representation clash against the
             * parameter kinds read out of the glue. */
            check_stdlib_param_kinds(cx,node);
            /* 127.226: type a struct-FIELD receiver (`c.entries.set(k;v)`).
             * Nothing inferred the callee of a method call, so the field node
             * reached the emitter with no rtype, and recv_is_map (which reads
             * the rtype) lowered a map field's `.set` / `.contains` / `.keys()`
             * as the array or str glue: `.set` was a silent no-op until
             * 25e55f5 made an out-of-range array `.set` trap RT003, and ooke's
             * template cache never stored an entry.  A module sub-path
             * (`http.res.ok(..)`) is not a value and is left alone. */
            {
                const Node *cal=node->children[0];
                const Node *rv=(cal->kind==NODE_FIELD_EXPR&&cal->child_count>=2)
                               ?cal->children[0]:NULL;
                if (rv&&rv->kind==NODE_FIELD_EXPR&&rv->child_count>=2&&rv->children[0]) {
                    int is_mod=0;
                    if (rv->children[0]->kind==NODE_IDENT) {
                        char ab[128]; TOKSTR(ab,cx->src,rv->children[0]);
                        char mb[256];
                        if (!alias_shadowed(cx,rv->children[0])
                            &&import_module_path(cx,ab,mb,sizeof mb)) is_mod=1;
                    }
                    if (!is_mod&&rv->children[0]->kind!=NODE_TYPE_IDENT) infer(cx,rv);
                }
                /* 127.358: and a CALL receiver (`a.concat(b).concat(d)`,
                 * `f(x).trim()`).  Nothing inferred it either, so the inner
                 * call was never checked at all: not its receiver dispatch
                 * (E4036), not its arity, not its arguments -- and its
                 * result reached the outer judgement typeless, so the outer
                 * call was never judged either.  An array `.concat` chain
                 * passed --check and printed `3 262913 0 0`.  Inferring it
                 * runs every check the same call gets anywhere else, and
                 * gives recv_value_type the result type to judge. */
                Type *rvt=NULL;
                if (rv&&rv->kind==NODE_CALL_EXPR) rvt=infer(cx,rv);
                /* 127.611: an error union `T!E` as the RECEIVER of a method
                 * (`let y=g(); y.upper()`, `g().split(",")`,
                 * `str.slice(s;0;3).upper()`) reads the value of a fallible
                 * result exactly as a field read of it does (127.602): the
                 * glue was handed the zero filler on a failure.  E4031 via
                 * union_value_use, no `fix` (register 1.1).  A receiver named
                 * like an import alias is a module call, not a value, and a
                 * map lookup (`m.get(k).upper()`) stays with 127.610 as
                 * union_access_base leaves it. */
                if (rv&&rv->kind==NODE_IDENT&&!rvt) {
                    char ab[128]; TOKSTR(ab,cx->src,rv);
                    char mb[256];
                    int sh=alias_shadowed(cx,rv);
                    Decl *ad=tc_lookup(cx->env->names->module_scope,ab,(int)strlen(ab));
                    if ((sh||(!import_module_path(cx,ab,mb,sizeof mb)
                              &&!(ad&&ad->kind==DECL_IMPORT_ALIAS)))
                        &&recv_ident_is_bound(cx,rv,ab))
                        rvt=infer_impl(cx,rv);
                }
                if (rvt&&rvt->kind==TY_ERROR_TYPE&&rvt->name!=MAP_LOOKUP_ERR
                    &&cal->child_count>=2&&cal->children[1]) {
                    char mn[128]; TOKSTR(mn,cx->src,cal->children[1]);
                    char what[200];
                    snprintf(what,sizeof what,"the receiver of the method '.%s'",mn);
                    union_value_use(cx,rv,rvt,NULL,what);
                }
            }
            /* 127.1/127.96/127.115/127.128: and, for a call whose receiver is
             * a VALUE rather than a module, enforce the receiver dispatch. */
            check_recv_method_call(cx,node);
            /* and an array store must match the element type. */
            check_array_store_elem(cx,node);
            /* 127.670: and a map store its key and value types. */
            check_map_store(cx,node);
            /* 127.324: and a map's getor default must be a V. */
            check_map_getor_default(cx,node);
            /* 127.323: and a fallible result passed as a std argument,
             * unless one of the checks above reported this call. */
            std_call_union_args(cx,node,uats,nuats,diag_error_count()!=uec0);
            /* 127.224 item 7: a map from another user module, used in place
             * (`lib.mk().get("a")`) — the same answer the `let` binding gets
             * from bind_init_type.  Maps only: see call_decl_ret_type. */
            if (node->children[0]->kind==NODE_FIELD_EXPR) {
                Type *mrt=call_decl_ret_type(cx,node);
                if (mrt&&mrt->kind==TY_MAP) return mrt;
                /* 127.377: and a function value (`(i64):i64`), so a binding
                 * of it (fnval_bind_sig reads the initialiser's rtype) is
                 * called through, as a same-module `let g=getf()` is. */
                if (func_has_sig(mrt)) return mrt;
                /* 127.384: and a RECORD returned from another USER module
                 * (`l.mk()`, .tki "return": "rec"), the type the `let`
                 * binding already adopts.  Left unknown in place,
                 * `l.pi(l.mk())` passed --check and printed the record's
                 * address doubled, and `let a:str=l.mk()` was clean, while
                 * the bound form and a same-module call are E4031.
                 * 127.386: and a FIELDED std record (`time.toparts(0)`,
                 * `math.linreg(..)`), whose .tki return names a record
                 * with fields and no error type -- the type 127.66 gives
                 * the `let` binding.  Left unknown in place,
                 * `time.toparts(0).nosuch` and `time.toparts(0)+1` passed
                 * --check.
                 * 127.392: and a FIELD-LESS std handle (`s.buf()`,
                 * `vec.new()`, `svg.rect(..)`, `securemem.alloc(..)`:
                 * strbuf, vechandle, svgelem, securebuf), the type
                 * 127.66 already gives the `let` binding.  Left unknown
                 * in place, `s.buf()+1`, `qs(s.buf())` and `vec.new()+1`
                 * passed --check.  It is opaque_handle_type, so every
                 * position that takes an integer still takes it, and the
                 * only codegen reader that answers differently is json's
                 * descriptor path: `j.enc(vec.new())` is E9002 as the
                 * bound form is, where it printed the handle's address. */
                if (mrt&&mrt->kind==TY_STRUCT)
                    return mrt;
                /* 138.3: and a declared scalar return, in place too
                 * (`str.nowunix()/86400`). */
                Type *srt=std_scalar_ret(cx,node);
                if (srt) return srt;
                if (is_narrow_int(mrt)) return mrt;   /* 127.632 */
                /* 127.319: and a declared `T!E`, as the error union it is. */
                Type *su=std_slot_union(cx,node);
                if (su) return su;
                /* 127.320: `m.getor(k;d)` yields the map's value V. */
                Type *grt=map_getor_type(cx,node);
                if (grt) return grt;
                /* 127.364: a kind-preserving receiver method yields the
                 * receiver's kind. */
                /* 127.462: a fallible receiver spelling (`t.slice(a;b)`)
                 * is the union its module form is. */
                Type *ru=recv_slot_union(cx,node);
                if (ru) return ru;
                Type *rrt=recv_method_result_type(cx,node);
                if (rrt) return rrt;
            }
            return mk_type(A,TY_UNKNOWN);
        }
        const Node *fn=d->def_node; int pi=0;
        /* Count expected parameters */
        for (int i=0;i<fn->child_count;i++) {
            const Node *ch=fn->children[i];
            if (ch&&ch->kind==NODE_PARAM) pi++;
        }
        /* E4026: wrong argument count */
        int actual_args=node->child_count-1;
        if (actual_args!=pi) {
            if (tc_can_emit(cx)) {
                char msg[256];
                snprintf(msg,sizeof(msg),"wrong number of arguments: expected %d, got %d",pi,actual_args);
                char exp_str[16], got_str[16];
                snprintf(exp_str,sizeof(exp_str),"%d",pi);
                snprintf(got_str,sizeof(got_str),"%d",actual_args);
                /* 138.51: no `fix` -- "check the signature" restated the
                 * error; which argument to add or drop is not decidable. */
                diag_emit(DIAG_ERROR,E4026,node->start,node->line,node->col,msg,
                          "expected",exp_str,"got",got_str,
                          (const char*)NULL);
            }
            for (int i=1;i<node->child_count;i++) infer(cx,node->children[i]);
            /* Still resolve return type even on arg count mismatch */
            for (int i=0;i<fn->child_count;i++) {
                const Node *ch=fn->children[i];
                if (ch&&ch->kind==NODE_RETURN_SPEC&&ch->child_count>0)
                    return resolve_return_spec(cx,ch);
            }
            return mk_type(A,TY_VOID);
        }
        /* Type-check each argument against its parameter */
        int pj=0;
        for (int i=0;i<fn->child_count;i++) {
            const Node *ch=fn->children[i];
            if (!ch||ch->kind!=NODE_PARAM) continue;
            int ai=1+pj;
            if (ai<node->child_count) {
                Type *at=infer(cx,node->children[ai]);
                Type *pt=ch->child_count>1?resolve_type(cx,ch->children[1]):mk_type(A,TY_UNKNOWN);
                /* 127.230 item 5: a [T] an interface declares, reaching a
                 * str parameter untyped -- judged, never stored. */
                if (at->kind==TY_UNKNOWN&&pt->kind==TY_STR) {
                    Type *ar=std_array_ret(cx,node->children[ai],0);
                    if (ar&&tc_first_report(cx,node->children[ai]))
                        emit_mm(cx,node->children[ai],pt,ar,NULL);
                }
                at=(Type *)judged(cx,node->children[ai],at);          /* 127.714 */
                if (at->kind!=TY_UNKNOWN&&pt->kind!=TY_UNKNOWN
                    &&((!types_compat(at,pt)
                        &&!lit_narrows(cx->src,node->children[ai],pt))   /* 127.230 (4) */
                       ||forged_handle_arg(cx->src,node->children[ai],at,pt))) { /* 138.35 */
                    /* 127.220 item 4: "cast argument to str using 'as'" was
                     * offered for a [byte] (any array, map, struct) passed
                     * as str, and `as` does not convert those.  The cast is
                     * the repair only between numeric types, and not
                     * float -> integer (truncation changes the value, the
                     * 127.64 rule).  Otherwise no fix (AGENTS §6). */
                    int cast_fixes = is_numeric(at) && is_numeric(pt)
                                     && !(!is_integer(at) && is_integer(pt));
                    char fix[128];
                    snprintf(fix,sizeof(fix),"cast argument to %s using 'as'",type_name(pt));
                    emit_mm(cx,node->children[ai],pt,at,cast_fixes?fix:NULL);
                }
            }
            pj++;
        }
        for (int i=1+pj;i<node->child_count;i++) infer(cx,node->children[i]);
        for (int i=0;i<fn->child_count;i++) {
            const Node *ch=fn->children[i];
            if (ch&&ch->kind==NODE_RETURN_SPEC&&ch->child_count>0)
                return resolve_return_spec(cx,ch);
        }
        return mk_type(A,TY_VOID);
    }

    /* ── Cast expression (as) ────────────────────────────────────────────
     * The 'as' keyword is the only coercion mechanism in Profile 1.
     * The checker infers the source expression type (for side-effect
     * validation) but trusts the target type unconditionally — no
     * compile-time check is performed on cast validity.  The result
     * type is the declared target type.
     *
     * child[0] = source expression, child[1] = target type annotation.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_CAST_EXPR: {
        if (node->child_count>1) {
            Type *src_t=infer(cx,node->children[0]);
            Type *dst_t=resolve_type(cx,node->children[1]);
            /* 127.570: `as` does not read a task handle either. */
            if (cx->has_sc&&handle_value_use(cx,node->children[0],src_t,"an 'as' cast"))
                return dst_t?dst_t:mk_type(A,TY_UNKNOWN);
            /* 127.319: `as` does not unwrap an error union -- it converts
             * whatever the slot holds, the zero filler on a failure, so
             * `str.toint("x") as i64` checked clean and was 0.  The operand
             * of a cast is read as a value: E4031, no fix, for a user
             * `T!E`, a map lookup and a std `T!E` alike. */
            if (union_value_use(cx,node->children[0],src_t,NULL,"an 'as' cast"))
                return dst_t;
            /* 127.362: `x as str` reinterprets the value's word as a C string.
             * For a composite (a record, an array, a map) that word is a
             * pointer to slots or to an array block, never to text: the cast
             * printed the record's bytes up to the first zero byte, and read
             * past the allocation when no slot held one.  Refused as
             * interpolation refuses a composite (E4032), under its own code
             * because this is a cast, not an interpolation.  No `fix`: which
             * field or rendering was meant is not decidable. */
            if (dst_t->kind==TY_STR&&(src_t->kind==TY_STRUCT||src_t->kind==TY_ARRAY
                                      ||src_t->kind==TY_MAP)) {
                if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                    char msg[256];
                    snprintf(msg,sizeof(msg),"cannot cast a composite value ('%s') to str; "
                             "'as str' does not convert a record, array or map to text",
                             type_name(src_t));
                    diag_emit(DIAG_ERROR,E4079,node->start,node->line,node->col,msg,
                              "expected","a str or a scalar","got",type_name(src_t),
                              (const char*)NULL);
                }
                return mk_type(A,TY_UNKNOWN);
            }
            /* W1001: warn on potentially lossy casts between numeric types */
            if (src_t->kind!=TY_UNKNOWN&&dst_t->kind!=TY_UNKNOWN) {
                int lossy=0;
                if (src_t->kind==TY_F64&&(dst_t->kind==TY_I64||dst_t->kind==TY_U64)) lossy=1;
                if (src_t->kind==TY_I64&&dst_t->kind==TY_U64
                    &&!cast_src_nonneg(cx,node->children[0])) lossy=1;
                if (src_t->kind==TY_U64&&dst_t->kind==TY_I64) lossy=1;
                /* 127.129: bind_init_type() now re-enters a cast initialiser
                 * on every reference to the binding, and infer() has no memo,
                 * so this warning would be emitted once per reference.  Same
                 * guard, same reason, as 136.36. */
                if (lossy && tc_first_report(cx,node)) {
                    char msg[256];
                    snprintf(msg,sizeof(msg),"lossy cast from '%s' to '%s'",
                             type_name(src_t),type_name(dst_t));
                    diag_emit(DIAG_WARNING,W1001,node->start,node->line,node->col,
                              msg,"expected",type_name(dst_t),"got",type_name(src_t),
                              /* 127.223 item 4: no fix — "ensure the value
                               * fits" is guidance, not a repair, and
                               * errors.md specifies the field absent */
                              (const char*)NULL);
                }
            }
            return dst_t;
        }
        return mk_type(A,TY_UNKNOWN);
    }

    /* ── Error propagation (!) ───────────────────────────────────────────
     * The ! operator unwraps an error-union value T!Err, returning the
     * success type T.  If the value is the error variant, the error is
     * propagated to the enclosing function's caller (which must itself
     * return T!Err).
     *
     * Validation (E3020):
     *   - The enclosing function must have an error-union return type.
     *   - The operand must itself be a TY_ERROR_TYPE.
     * If valid, the result type is the success type (inner->elem).
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_PROPAGATE_EXPR: {
        Type *inner=node->child_count>0?infer(cx,node->children[0]):mk_type(A,TY_UNKNOWN);
        /* 127.570: `h!` propagates from a handle, not from its result:
         * the handle is read as a value (E4031, no fix), not E3020. */
        if (cx->has_sc&&node->child_count>0
            &&handle_value_use(cx,node->children[0],inner,"the operand of '!'"))
            return mk_type(A,TY_UNKNOWN);
        if (!cx->fn_ret||cx->fn_ret->kind!=TY_ERROR_TYPE||
            (inner->kind!=TY_UNKNOWN&&inner->kind!=TY_ERROR_TYPE)) {
            if (tc_can_emit(cx)) {
                diag_emit(DIAG_ERROR,E3020,node->start,node->line,node->col,
                    "! applied to a non-error-union value; function must return T!Err",
                    "expected","error-union (T!Err)","got",type_name(inner),
                    "fix","use ! only on error-union values inside a function that returns T!Err",
                    (const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        check_reraise_type(cx,node,inner);                  /* 127.225 */
        /* 127.632: a call of another module yields the payload type a match
         * on the same call binds (`$ok:v`). */
        if (node->child_count>0&&(inner->kind==TY_UNKNOWN
            ||(inner->slot_lower&&inner->slot_lower->kind==TY_UNKNOWN))) {
            Type *pt=mt_ok_payload_type(cx,node->children[0],0);
            if (pt) return pt;
        }
        /* 127.244: a slot union yields the type its node had before. */
        if (inner->slot_lower) return inner->slot_lower;
        return (inner->kind==TY_ERROR_TYPE&&inner->elem)?inner->elem:mk_type(A,TY_UNKNOWN);
    }

    /* ── Index expression (a[i]) ────────────────────────────────────────
     * Validates two things:
     *   1. The base expression must be an array (TY_ARRAY).  Indexing
     *      into a non-array type is an error (E4031).
     *   2. The index expression must be an integer type (i64 or u64).
     *      Floating-point or string indices are rejected (E4031).
     *
     * If the base is a valid array, the result type is the array's
     * element type (base->elem).  Otherwise TY_UNKNOWN is returned to
     * suppress cascading diagnostics.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_INDEX_EXPR: {
        /* 138.13 (GB) / 138.3: `alias.get(x)` on a std MODULE alias parses as
         * an index expression, so check_tki_call never saw its arity:
         * `http.get(url)` passed --check and failed the build with E4026
         * (http.get is the 2-argument route registration).  Same judgement,
         * same text as the emitter's, at --check.  No fix. */
        if (node->child_count==2&&node->children[0]&&node->children[0]->kind==NODE_IDENT
            &&!alias_shadowed(cx,node->children[0])) {
            char ab[128]; TOKSTR(ab,cx->src,node->children[0]);
            char mb[256];
            const char *mp=import_module_path(cx,ab,mb,sizeof mb);
            Decl *ad=mp?tc_lookup(cx->env->names->module_scope,ab,(int)strlen(ab)):NULL;
            int shadow=ad&&(ad->kind==DECL_FUNC||ad->kind==DECL_CONST||ad->kind==DECL_LET
                            ||ad->kind==DECL_MUT||ad->kind==DECL_PARAM);
            if (mp&&!shadow&&strncmp(mp,"std.",4)==0) {
                const char *gsym=NULL;
                int ga=tki_glue_arity_for(mp,"get",&gsym);
                infer(cx,node->children[1]);
                if (ga>=0&&ga!=1&&tc_first_report(cx,node)&&tc_can_emit(cx)) {
                    char amsg[320];
                    snprintf(amsg,sizeof amsg,"%s.get takes %d argument%s, got 1%s",ab,ga,
                             ga==1?"":"s",
                             strcmp(mp,"std.http")==0
                               ?" (http.get registers a route: path; handler — "
                                "a client GET of a URL is http.geturl(url))":"");
                    char es[16]; snprintf(es,sizeof es,"%d",ga);
                    diag_emit(DIAG_ERROR,E4026,node->start,node->line,node->col,amsg,
                              "expected",es,"got","1",(const char*)NULL);
                    return mk_type(A,TY_UNKNOWN);
                }
                /* 127.319: and a fallible `get` record is its union. */
                { Type *gu=std_get_union(cx,ab); if (gu) return gu; }
                return mk_type(A,TY_UNKNOWN);
            }
        }
        Type *base=node->child_count>0?infer(cx,node->children[0]):mk_type(A,TY_UNKNOWN);
        base=union_access_base(cx,node,base,"the subscript");   /* 127.602 */
        Type *idx=node->child_count>1?infer(cx,node->children[1]):mk_type(A,TY_UNKNOWN);
        /* 113.B.12: indexing a map (incl. a map stored in a struct field) by
         * key — `m.get(k)` desugars to NODE_INDEX_EXPR. The index is the KEY
         * (type ->elem), the result is the VALUE (->field_types[0]). Handle
         * this BEFORE the array-only rejection below. */
        if (base->kind==TY_MAP) {
            Type *kt=base->elem;
            if (kt&&kt->kind!=TY_UNKNOWN&&idx->kind!=TY_UNKNOWN&&!types_equal(kt,idx)) {
                /* 127.152: guarded because bind_init_type() re-enters an index
                 * initialiser on every reference (136.36's reason). */
                if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                    char msg[256];
                    snprintf(msg,sizeof(msg),"type mismatch: map key must be '%s', got '%s'",type_name(kt),type_name(idx));
                    /* 127.438: no `fix` -- the prose ("map key must match
                     * the map's key type") restated the error. */
                    diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                              "expected",type_name(kt),"got",type_name(idx),(const char*)NULL);
                }
                return mk_type(A,TY_UNKNOWN);
            }
            /* 127.244: the lookup is fallible -- `V!$err` (map_get_union). */
            return map_get_union(cx,(base->field_count>0&&base->field_types&&base->field_types[0])?base->field_types[0]:mk_type(A,TY_UNKNOWN));
        }
        /*
         * 136.36 narrowing: `v.get(i)` on a value whose type came from a .tki
         * record is a declared METHOD spelled as a subscript — `.get` parses
         * as NODE_INDEX_EXPR, which is the same spelling 127.80 had to route
         * specially.  Keying imported_func_ret on the call spelling made those
         * returns typed for the first time, and this check, which had only
         * ever seen locally declared structs, started rejecting working
         * `std.vec` code as "cannot index into 'Vec'".  A false diagnostic on
         * a correct program is worse than the missing type (AGENTS.md §2), so
         * an imported record stays permissive here and codegen routes it.
         */
        if (base->kind==TY_STRUCT&&base->name&&cx->env->names&&
            imported_type_lookup(cx->env->names,base->name))
            return mk_type(A,TY_UNKNOWN);
        if (base->kind!=TY_UNKNOWN&&base->kind!=TY_ARRAY) {
            if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                char msg[256];
                snprintf(msg,sizeof(msg),"type mismatch: cannot index into '%s'; expected array type",type_name(base));
                /* 127.438: no `fix` -- the prose ("indexing with []
                 * requires an array type") restated the error. */
                diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                          "expected","array","got",type_name(base),(const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        /* 113.B.20: base type is unresolved (e.g. `item.meta` where item came
         * from an array element / chained access). We cannot tell array from
         * map here, so do NOT enforce an integer index — a string key may be a
         * valid map access. Stay permissive (codegen routes it correctly). */
        if (base->kind==TY_UNKNOWN) {
            Type *et=narrow_elem_type(cx,node->children[0],0,0);   /* 127.632 */
            return et?et:mk_type(A,TY_UNKNOWN);
        }
        if (idx->kind!=TY_UNKNOWN&&idx->kind!=TY_I64&&idx->kind!=TY_U64
            &&idx->kind!=TY_I8&&idx->kind!=TY_I16&&idx->kind!=TY_I32
            &&idx->kind!=TY_U8&&idx->kind!=TY_U16&&idx->kind!=TY_U32) {
            /* 127.319: an error union used as an index is E4031 with no
             * fix.  The cast `fix` (1.17 (a), 127.438) would be wrong in
             * every case: `a.get(u as i64)` reads the union's value -- the
             * zero filler on a failure -- and an `as` cast of a union is
             * itself E4031 (NODE_CAST_EXPR). */
            if (idx->kind==TY_ERROR_TYPE) {
                if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                    char msg[320];
                    snprintf(msg,sizeof(msg),"type mismatch: array index must be integer, got '%s' "
                             "-- unwrap the fallible result first ('mt' with $ok/$err arms, or '!' "
                             "in a fallible function)",type_name(idx));
                    diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                              "expected","integer","got",type_name(idx),(const char*)NULL);
                }
                return mk_type(A,TY_UNKNOWN);
            }
            if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                char msg[256];
                snprintf(msg,sizeof(msg),"type mismatch: array index must be integer, got '%s'",type_name(idx));
                diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                          "expected","integer","got",type_name(idx),
                          "fix","cast index to i64 or u64 using 'as'",(const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        if (base->kind==TY_ARRAY&&base->elem) return base->elem;
        return mk_type(A,TY_UNKNOWN);
    }

    /* ── Field access expression (a.field) ──────────────────────────────
     * Handles the dot operator for struct field access and the built-in
     * .len property on arrays and maps.
     *
     * Built-in property:
     *   .len on TY_ARRAY or TY_MAP returns TY_U64 (the collection's
     *   element/entry count).
     *
     * Struct field access:
     *   Scans the struct's field_names[] array for a matching field.
     *   If found, returns the corresponding field type.  If not found,
     *   emits E4025 ("struct 'X' has no field 'Y'").
     *
     * A map (E4035), a scalar's `.len`/`.keys` (E4036) and any name other
     * than `.len` on a str (E4034, 127.430) are refused here.  Any other
     * non-struct base returns TY_UNKNOWN silently.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_FIELD_EXPR: {
        Type *base=node->child_count>0?infer(cx,node->children[0]):mk_type(A,TY_UNKNOWN);
        if (node->child_count<2||!node->children[1])
            return mk_type(A,TY_UNKNOWN);
        char fname[128]; TOKSTR(fname,cx->src,node->children[1]);
        {   /* 127.602 */
            char what[200];
            snprintf(what,sizeof what,"the field read '.%s'",fname);
            base=union_access_base(cx,node,base,what);
        }
        /*
         * 127.90: `Point.x` names the TYPE, not an instance.  There is no
         * value to take a field of, so the expression has no meaning — yet it
         * type-checked clean and codegen lowered it to a GEP off a null base,
         * i.e. it produced a plausible-looking 0.  The base parses as a
         * NODE_TYPE_IDENT (a module alias is a plain NODE_IDENT), so the two
         * spellings are distinguishable here.  Gated on the name actually
         * resolving to a struct layout: an unknown `$X.y` is somebody else's
         * diagnostic, and firing here too would double-report it.
         */
        if (node->children[0] && node->children[0]->kind == NODE_TYPE_IDENT) {
            char tnb[128]; TOKSTR(tnb,cx->src,node->children[0]);
            Type *named = resolve_type(cx, node->children[0]);
            if (named && named->kind == TY_STRUCT) {
                if (tc_first_report(cx, node) && tc_can_emit(cx)) {
                    char msg[256];
                    snprintf(msg,sizeof(msg),
                             "'%s' is a type name, not a value: '%s.%s' has no meaning",
                             tnb,tnb,fname);
                    diag_emit(DIAG_ERROR,E4033,node->start,node->line,node->col,msg,
                              "expected","a value of that type","got",tnb,
                              "fix","bind an instance first and take the field of that",
                              (const char*)NULL);
                }
                return mk_type(A,TY_UNKNOWN);
            }
        }
        /* 127.53: `.len` is u64 on every receiver that answers it — arrays,
         * maps AND strings.  str was held back because typing it surfaced a
         * corpus-wide u64-vs-i64 migration; the 127.114 widening rule above
         * removes that cost, so the property is now typed globally and the
         * one at check_std_str_args is a fallback for receivers the checker
         * still cannot type, not the only place `.len` is known. */
        if ((base->kind==TY_ARRAY||base->kind==TY_MAP||base->kind==TY_STR)
            && strcmp(fname,"len")==0)
            return mk_type(A,TY_U64);
        /* 127.12: `m.keys` (property form, per the syntax card) is an array of
         * the map's key type — what `m.keys()` yields at runtime (tk_map_keys_w). */
        if (base->kind==TY_MAP && strcmp(fname,"keys")==0) {
            Type *at=mk_type(A,TY_ARRAY);
            if (!at) return mk_type(A,TY_UNKNOWN);
            at->elem=base->elem?base->elem:mk_type(A,TY_UNKNOWN);
            return at;
        }
        /*
         * 127.106: a map has exactly the two property spellings handled above.
         * Every other name used to fall through to the TY_STRUCT test, return
         * TY_UNKNOWN, and type-check clean — after which codegen took the
         * struct-field path with no layout established, `fidx` took its 0
         * fallback, and the program printed word 0 of the TkMapImpl as a
         * decimal at exit 0.  `m.values` is the spelling that was reported,
         * but `m.size`, `m.count`, `m.entries`, `m.items` and any misspelling
         * were the same undefined read.
         *
         * The struct-layout work (127.86/127.89/136.28) added the equivalent
         * diagnostic in llvm.c and then exempted map receivers from it, on the
         * reasoning that map properties are lowered elsewhere.  That holds for
         * `len` and `keys`; nothing lowers the rest.  Refusing here rather
         * than there also makes `tkc --check` see it, which a codegen-only
         * diagnostic would not.
         *
         * No `fix`: there is no deterministic repair.  `values` has no method
         * form and no glue either, so "add parentheses" would be wrong (the
         * 131.78 lesson), and a did-you-mean for an arbitrary misspelling is a
         * guess.  AGENTS.md 3.1: when unsure, omit.  The two names that do
         * exist go in `expected`, which is a statement of fact, not an
         * instruction to the repair loop.
         */
        if (base->kind==TY_MAP) {
            if (tc_first_report(cx,node) && tc_can_emit(cx)) {
                char msg[256];
                snprintf(msg,sizeof(msg),
                         "a map has no property '%s'",fname);
                diag_emit(DIAG_ERROR,E4035,node->start,node->line,node->col,msg,
                          "expected","one of the map properties 'len' or 'keys'",
                          "got",fname,
                          (const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        /* 127.229 item 1: a scalar (an integer, float or bool) has no
         * properties.  `let x=5; x.len` passed --check and lowered the i64 as
         * a pointer to a length word (garbage or SIGBUS).  Judged only on a
         * type the checker established -- an untyped handle such as
         * `j.parse(..)`'s result stays TY_UNKNOWN and is not judged, because
         * at run time it may well be an array or a str.  E4036, the receiver
         * code, as for a method the receiver's kind does not answer.  No
         * `fix`: whether the receiver or the member is wrong is not
         * decidable here.
         *
         * Only the collection properties (`len`, `keys`).  Any other name
         * on an i64 is the "bare i64 handle" shape the struct-layout work
         * owns (127.86/127.89): codegen answers it with E4034 naming the
         * struct offsets that disagree, or no struct declaring the field
         * (T003), which says more than "a scalar has no members" would. */
        if ((is_numeric(base)||base->kind==TY_BOOL)
            &&(strcmp(fname,"len")==0||strcmp(fname,"keys")==0)) {
            if (tc_first_report(cx,node) && tc_can_emit(cx)) {
                char msg[256], got[160];
                snprintf(msg,sizeof(msg),
                         "a '%s' has no property '%s': a scalar value has no "
                         "members",type_name(base),fname);
                snprintf(got,sizeof(got),"%s.%s",type_name(base),fname);
                diag_emit(DIAG_ERROR,E4036,node->start,node->line,node->col,msg,
                          "expected","a str, array, map or struct receiver",
                          "got",got,(const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        /* 127.430: a str has one property, `len` (typed above), and no
         * fields.  Any other name fell through to the TY_STRUCT test below
         * and returned TY_UNKNOWN in silence, so `let s="hey"; s.nosuch`
         * passed --check and the build then stopped with codegen's E4034
         * (no struct declares the field) -- or, when some struct in scope
         * happens to declare a field of that name, codegen's 136.28
         * fallback took that struct's slot and the program read a struct
         * field out of the string's bytes (SIGSEGV at run time).  The same
         * held for `ss.get(0).nosuch` and the typed `$ok:v v.nosuch` over a
         * `[str]` lookup (127.428).
         *
         * E4034, the code the build reports for this read: a str has no
         * struct layout, so there is no layout to resolve the field against.
         * Unlike an integer (the "bare i64 handle" shape the 127.229 note
         * leaves to codegen), a str is never a struct handle, so the
         * established TY_STR is enough to judge it.  Method calls are not
         * field reads -- `s.split(",")`, `s.len()` reach the receiver-call
         * path, not this case -- and an untyped receiver stays unjudged.
         * No `fix`: whether the receiver or the name is wrong is not
         * decidable here. */
        if (base->kind==TY_STR) {
            if (tc_first_report(cx,node) && tc_can_emit(cx)) {
                char msg[256];
                snprintf(msg,sizeof(msg),
                         "a str has no field '%s': its only property is 'len'",
                         fname);
                diag_emit(DIAG_ERROR,E4034,node->start,node->line,node->col,msg,
                          "expected","a value of an established struct type",
                          "got",fname,(const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        /* 127.377: a function-typed field of a record another user module
         * returns, read in place (`let c=l.mk().cb`).  infer() adopts an
         * in-place imported return only for a map, so the base is untyped
         * here, and `c(4)` was no function value: it lowered as its
         * argument.  The declared record (call_decl_ret_type, the 127.66
         * rule) answers the FIELD's type when that is a function signature;
         * the base stays as it was and every other field stays unknown. */
        if (base->kind==TY_UNKNOWN&&node->children[0]
            &&node->children[0]->kind==NODE_CALL_EXPR) {
            Type *drt=call_decl_ret_type(cx,node->children[0]);
            for (int i=0;drt&&drt->kind==TY_STRUCT&&i<drt->field_count;i++)
                if (drt->field_names[i]&&strcmp(drt->field_names[i],fname)==0)
                    return func_has_sig(drt->field_types[i])
                           ?drt->field_types[i]:mk_type(A,TY_UNKNOWN);
        }
        /* 138.40: a record another user module returns, whose module this
         * file does not import -- codegen cannot establish its layout and
         * answers E4034; --check now says the same.  No `fix`: which import
         * provides the record is not decidable from this file. */
        if (base->kind==TY_UNKNOWN&&node->children[0]) {
            char rn[128], cn[260];
            if (unimported_user_ret(cx,node->children[0],rn,sizeof rn,cn,sizeof cn)) {
                if (tc_first_report(cx,node) && tc_can_emit(cx)) {
                    char msg[600], got[160];
                    snprintf(msg,sizeof(msg),
                             "no struct in scope declares a field '%s', and the type "
                             "of this value is not established: '%s' returns '$%s', "
                             "a type of a module this file does not import",
                             fname,cn,rn);
                    snprintf(got,sizeof(got),"$%s",rn);
                    diag_emit(DIAG_ERROR,E4034,node->start,node->line,node->col,msg,
                              "expected","a value of an established struct type",
                              "got",got,(const char*)NULL);
                }
                return mk_type(A,TY_UNKNOWN);
            }
            /* 138.58: the same record reached through an array or map
             * element, a T!E or sum payload, or an imported record's field. */
            if (unimported_decl_rec(cx,node->children[0],rn,sizeof rn,cn,sizeof cn)) {
                if (tc_first_report(cx,node) && tc_can_emit(cx)) {
                    char msg[700], got[160];
                    snprintf(msg,sizeof(msg),
                             "field '%s' is read on a value whose type is not "
                             "established: it is '$%s' (from %s), a type of a module "
                             "this file does not import",
                             fname,rn,cn);
                    snprintf(got,sizeof(got),"$%s",rn);
                    diag_emit(DIAG_ERROR,E4034,node->start,node->line,node->col,msg,
                              "expected","a value of an established struct type",
                              "got",got,(const char*)NULL);
                }
                return mk_type(A,TY_UNKNOWN);
            }
        }
        /* 127.714: a record infer() left untyped.  The emitter finds the slot
         * by the field's name, among the records it knows: a name that is no
         * field of this one was read from another's. */
        int by_name=0;
        if (base->kind==TY_UNKNOWN&&node->children[0]) {
            const Type *jb=judged(cx,node->children[0],base);
            if (jb&&jb->kind==TY_STRUCT&&jb->field_count>0) { base=(Type *)jb; by_name=1; }
        }
        if (base->kind!=TY_STRUCT) return mk_type(A,TY_UNKNOWN);
        /* 138.65: a field of an `"opaque": true` std type ($csvreader,
         * $csvwriter, $dataframe, $router, $jsonstream, ...).  Its .tki
         * fields describe no layout toke can read: the value is a C object
         * (or, since 138.63, a registry token), and codegen loaded slot
         * <index> of it -- `w.sep` on a csv.writer(44) printed 0,
         * `d.ncols` on a frame printed the column array's address, and
         * `r.pos` on a $csvreader died with SIGSEGV.  A std record whose
         * fields ARE its C layout (checked by `make check-tki-layout`) is
         * not marked opaque.  A type this module declares is its own.  No
         * `fix`: which module function the program meant is not decidable. */
        if (base->name && cx->env->names) {
            const ImportedType *oit = imported_type_lookup(cx->env->names, base->name);
            if (oit && oit->is_std && oit->is_opaque
                && !type_decl_named(cx, base->name)) {
                if (tc_first_report(cx,node) && tc_can_emit(cx)) {
                    char msg[512], got[192];
                    snprintf(msg,sizeof(msg),
                             "'$%s' is an opaque std type: field '%s' is not "
                             "readable from toke; use the module's functions",
                             base->name,fname);
                    snprintf(got,sizeof(got),"$%s.%s",base->name,fname);
                    diag_emit(DIAG_ERROR,E4034,node->start,node->line,node->col,msg,
                              "expected","a record whose fields toke can read",
                              "got",got,(const char*)NULL);
                }
                return mk_type(A,TY_UNKNOWN);
            }
        }
        for (int i=0;i<base->field_count;i++)
            if (base->field_names[i]&&strcmp(base->field_names[i],fname)==0)
                return by_name?mk_type(A,TY_UNKNOWN):base->field_types[i];
        /* 127.117: guarded, like the E4033 and E4035 checks a few lines up.
         * infer() has no memo and bind_init_type() re-enters a binding's
         * initialiser to recover its type, so `let q=p.zz` followed by any
         * USE of q reported this field error twice, as two diagnostic records
         * with different ids and identical content.  That inflates the
         * diagnostic counts that feed published figures, and it invites the
         * repair loop to apply the same fix twice. */
        if (tc_first_report(cx,node) && tc_can_emit(cx)) {
            char msg[512];
            snprintf(msg,sizeof(msg),"struct '%s' has no field '%s'",
                     base->name?base->name:"?",fname);
            /* 127.259: `v.len` on a std.vec handle.  The spec gives `.len` to
             * arrays and maps only and sends every other receiver to field
             * lookup (semantics.md 9.1), so this stays E4025 -- but when an
             * imported module exports `<alias>.<fname>` taking exactly this
             * record, that function is what the program meant: name it. */
            const char *falias = NULL;
            if (base->name && cx->env->names) {
                const NameEnv *ne = cx->env->names;
                for (int k = 0; k < ne->ifunc_count && !falias; k++) {
                    const ImportedFunc *f = &ne->ifuncs[k];
                    if (f->internal || f->param_count != 1 || !f->param_types
                        || !f->param_types[0] || !f->member || !f->alias) continue;
                    if (strcmp(f->member, fname) != 0) continue;
                    if (strcmp(f->param_types[0], base->name) != 0) continue;
                    falias = f->alias;
                }
            }
            if (falias) {
                const Node *rn = node->children[0];
                char recv[128] = "";
                if (rn && rn->kind == NODE_IDENT) TOKSTR(recv,cx->src,rn);
                size_t ml = strlen(msg);
                snprintf(msg+ml,sizeof(msg)-ml,
                         ": '%s' is a function of the module, not a field -- "
                         "call %s.%s(%s)",
                         fname,falias,fname,recv[0]?recv:"...");
            }
            diag_emit(DIAG_ERROR,E4025,node->start,node->line,node->col,msg,
                      "expected","a valid field name","got",fname,
                      (const char*)NULL);   /* 127.243: no advice fix */
        }
        return mk_type(A,TY_UNKNOWN);
    }

    /* ── Bind / mutable-bind statement (let / let mut) ─────────────────
     * Validates that the explicit type annotation (child[1]), if present,
     * matches the inferred type of the initialiser expression (child[2]).
     *
     * If both are present and neither is TY_UNKNOWN, types_equal() is
     * used to compare them.  A mismatch emits E4031 with a fix hint
     * suggesting an 'as' cast.
     *
     * If only the annotation is present (no initialiser), or only the
     * initialiser (no annotation), no check is needed — the binding's
     * type is simply the one that is present.
     *
     * Returns TY_VOID (bindings are statements, not expressions).
     * ──────────────────────────────────────────────────────────────────── */
    /* 127.310: a module constant `name=literal:Type;` -- its literal must be
     * of its declared type, by the rule an annotated `let` applies (an
     * integer literal narrows to a smaller integer type when it fits).  No
     * `fix`: the grammar admits only a literal there, so the `as` cast the
     * `let` mismatch offers would not parse. */
    case NODE_CONST_DECL: {
        if (node->child_count < 3 || !node->children[1] || !node->children[2])
            return mk_type(A,TY_VOID);
        Type *ann = resolve_type(cx, node->children[2]);
        Type *lit = infer(cx, node->children[1]);
        if (ann&&lit&&ann->kind!=TY_UNKNOWN&&lit->kind!=TY_UNKNOWN
            &&!types_compat(lit,ann)&&!lit_narrows(cx->src,node->children[1],ann))
            emit_mm(cx,node->children[1],ann,lit,NULL);
        return mk_type(A,TY_VOID);
    }
    case NODE_BIND_STMT: case NODE_MUT_BIND_STMT: {
        /* Stage 2 (type-flow): correctly distinguish annotated (3 children:
         * ident, type, init) from un-annotated (2 children: ident, init). The
         * old code always treated children[1] as the annotation and only
         * inferred the init when annotated — so un-annotated `let x=expr` inits
         * were never type-checked (no diagnostics, no rtype). Infer the init in
         * BOTH cases so node->rtype is populated and latent type errors surface. */
        int has_ann = (node->child_count >= 3 && node->children[2]);
        Type *ann = has_ann ? resolve_type(cx, node->children[1]) : NULL;
        const Node *initN = has_ann ? node->children[2]
                          : (node->child_count >= 2 ? node->children[1] : NULL);
        if (type_as_value(cx, initN)) {              /* 127.227 item 1 */
            ((Node *)initN)->rtype = mk_type(A, TY_UNKNOWN);
            return mk_type(A,TY_VOID);
        }
        Type *init = initN ? infer(cx, initN) : NULL;
        /* 127.232 item 1: an annotated `let` from an imported call whose
         * interface DECLARES a scalar return (a hand-written record, not a
         * `"gen":"abi"` placeholder).  stdlib returns are not typed here
         * (127.66), so `let x:bool=math.floor(3.9)` was clean while
         * `let x:bool=1.5` was E4031 -- yet the emitter lowers that very
         * declaration (`math.floor` -> double), and `let y:str=math.floor(..)`
         * failed the build with E9003.  Judged at this statement only; the
         * declared type is not stored, so no other inference moves. */
        if (ann&&ann->kind!=TY_UNKNOWN&&init&&init->kind==TY_UNKNOWN
            &&initN&&initN->kind==NODE_CALL_EXPR) {
            Type *dt=std_scalar_ret(cx,initN);
            if (dt&&!types_compat(dt,ann)) {
                char fix[128]; snprintf(fix,sizeof(fix),"cast RHS to %s using 'as'",type_name(ann));
                emit_mm(cx,node,ann,dt,cast_fix_certain(dt,ann)?fix:NULL);
            }
        }
        /* 127.304: the declared std return is a record or a `T!E` union and
         * the annotation a scalar -- no fix (an `mt`, a `!`, a field read or
         * a different callee are all possible repairs). */
        if (ann&&init&&init->kind==TY_UNKNOWN&&initN&&initN->kind==NODE_CALL_EXPR
            &&(ann->kind==TY_STR||ann->kind==TY_BOOL||kind_is_scalar(ann->kind))) {
            char rb[160];
            const char *rs=std_nonscalar_ret(cx,initN,rb,sizeof rb);
            if (rs&&tc_first_report(cx,node)&&tc_can_emit(cx)) {
                char msg[384], en[96];
                snprintf(en,sizeof en,"%s",type_name(ann));
                snprintf(msg,sizeof msg,
                         "type mismatch: expected '%s', got '%s' (the declared "
                         "return of this std call)",en,rs);
                diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                          "expected",en,"got",rs,(const char*)NULL);
            }
        }
        if (initN&&!cx->fn_node) module_union_store(cx,node,initN,init);
        if (ann&&init) init=(Type *)judged(cx,initN,init);           /* 127.714 */
        if (ann&&init&&ann->kind!=TY_UNKNOWN&&init->kind!=TY_UNKNOWN&&!types_compat(init,ann)
            &&!lit_narrows(cx->src,initN,ann)) {                 /* 127.230 (4) */
            char fix[128]; snprintf(fix,sizeof(fix),"cast RHS to %s using 'as'",type_name(ann));
            emit_mm(cx,node,ann,init,cast_fix_certain(init,ann)?fix:NULL);
        }
        /* Record the scope depth at which this binding was created so that
         * escape analysis (E5001) can detect returns from deeper scopes. */
        if (node->child_count>0&&node->children[0]) {
            record_bind_depth(cx, cx->src+node->children[0]->tok_start,
                              node->children[0]->tok_len, cx->scope_depth);
        }
        return mk_type(A,TY_VOID);
    }

    /* ── Assignment statement (x = expr) ───────────────────────────────
     * Validates that the RHS type matches the LHS type.  The LHS type
     * is inferred from the target expression (typically an identifier
     * whose type was established at its binding site).
     *
     * If both sides are known and do not match, emits E4031 with a fix
     * hint.  TY_UNKNOWN on either side suppresses the check (poison
     * propagation).
     *
     * Returns TY_VOID (assignments are statements).
     *
     * 127.289: a bare `lp(i=e;..)` init is checked here too.  It assigns
     * the binding of `i` in force at the loop, as `i=e;` does (owner
     * decision 2026-10-01 §2.18 (a)); only `lp(let i=e;..)` declares a
     * loop variable, and that form keeps the default walk below.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_LOOP_INIT:
        if (node->op == TK_KW_LET) {
            Type *last=mk_type(A,TY_VOID);
            for (int i=0;i<node->child_count;i++) last=infer(cx,node->children[i]);
            return last;
        }
        /* fall through */
    case NODE_ASSIGN_STMT: {
        int lp_init = node->kind == NODE_LOOP_INIT;   /* 127.289 */
        /* ── Mutability check ─────────────────────────────────────────
         * If the LHS is a simple identifier, find its binding in the
         * enclosing function AST.  If the binding is NODE_BIND_STMT
         * (immutable let) or NODE_PARAM, emit E4070.
         * NODE_MUT_BIND_STMT and an `lp(let ..)` NODE_LOOP_INIT are
         * mutable; a bare `lp(i=..)` init binds nothing (127.289). */
        /* 127.469: a module-level closure (`let k=fn(){g=7;..};`) has no
         * enclosing function; its binders are searched from the module
         * root, where an earlier module-level `let` is found lexically. */
        const Node *asc=cx->fn_node?cx->fn_node:cx->root;
        int arena_global=0;   /* 127.526: target is a module-level `mut`, inside {arena} */
        if (node->child_count>0&&node->children[0]->kind==NODE_IDENT&&asc) {
            char nb[256]; TOKSTR(nb,cx->src,node->children[0]);
            int nlen=(int)strlen(nb);
            int immutable=0;
            /* 127.196: the binding assigned is the one in force LEXICALLY
             * at the assignment — not any same-named binding anywhere in
             * the function.  The flat search let `let x=1;if(c){let
             * x=mut.0;};x=2` through (a `mut` in a closed block made the
             * outer immutable `x` assignable, and the store went to it),
             * and rejected an assignment to a module-level `mut` global
             * after a block that held an immutable `let` of that name.
             * No local binder means a module-level name.
             *
             * 127.281: a parameter is immutable whether it belongs to the
             * function or to a closure inside it, and so is an `mt` arm
             * binding -- semantics.md §2.9: an assignment's binding "must
             * have been declared with `let x=mut.`"; §4.2: a parameter is
             * not mutable.  Until 127.281 only the function's own
             * parameters were checked, so `fn(a:i64):i64{a=a+1;<a}` and
             * `mt r{$ok:v if(c){v=v+1;v}el{v};..}` compiled. */
            const Node *lb=tk_binder_at(asc,cx->src,node->children[0],nb,nlen,NULL);
            if (lb&&(lb->kind==NODE_BIND_STMT||lb->kind==NODE_PARAM
                     ||lb->kind==NODE_MATCH_ARM)) immutable=1;
            /* 127.310: no local binder, and the module-level name is a
             * constant (semantics.md §4.2: DECL_CONST is not mutable).  No
             * `fix`: a constant has no `mut` spelling to rewrite it to. */
            if (!lb) {
                Decl *md=tc_lookup(cx->env->names->module_scope,nb,nlen);
                if (md&&md->kind==DECL_CONST) {
                    if (tc_can_emit(cx)) {
                        char msg[256];
                        snprintf(msg,sizeof(msg),
                            "cannot assign to module constant '%s'; a constant cannot be assigned",nb);
                        diag_emit(DIAG_ERROR,E4070,node->start,node->line,node->col,msg,
                            "expected","mutable binding","got","constant",
                            (const char*)NULL);
                    }
                    return mk_type(A,TY_VOID);
                }
                /* 127.289, 127.465: a module-level immutable `let` or an
                 * import alias (semantics.md §4.2: DECL_LET and
                 * DECL_IMPORT_ALIAS are not mutable), assigned by `g=e;` or
                 * by a bare `lp(g=e;..)` init.  Until 127.465 the `let` was
                 * assigned silently, and the alias passed --check and failed
                 * in codegen (E9003, at the function).
                 *
                 * The `fix` is the local `let` one: `let g=mut.` is a valid
                 * module-level binding for every initialiser `let g=` takes.
                 * Not on a bare init, nor on the step of a loop whose bare
                 * init assigns `g` (bare_init_step): there `let g=mut.` and
                 * `lp(let g=..` run differently.  An alias has no mutable
                 * spelling, so it never has one (AGENTS §6). */
                if (md&&(md->kind==DECL_LET||md->kind==DECL_IMPORT_ALIAS)) {
                    if (tc_can_emit(cx)) {
                        int alias=md->kind==DECL_IMPORT_ALIAS;
                        char msg[384];
                        if (alias&&lp_init)
                            snprintf(msg,sizeof(msg),
                                "cannot assign to import alias '%s'; a bare 'lp' init assigns the binding in force, "
                                "and an import alias cannot be assigned: write 'lp(let %s=' for a new loop variable",nb,nb);
                        else if (alias)
                            snprintf(msg,sizeof(msg),
                                "cannot assign to import alias '%s'; an import alias names a module and cannot be assigned",nb);
                        else if (lp_init)
                            snprintf(msg,sizeof(msg),
                                "cannot assign to immutable binding '%s'; a bare 'lp' init assigns the binding in force: "
                                "write 'lp(let %s=' for a new loop variable, or declare it 'let %s=mut.'",nb,nb,nb);
                        else
                            snprintf(msg,sizeof(msg),
                                "cannot assign to immutable binding '%s'; declare with 'mut' to make mutable",nb);
                        /* 127.468 (1): worded from the declaration's spelling,
                         * and absent for a name declared more than once at
                         * module level (the assignment's binding is then not
                         * the one a fix on the first would rewrite). */
                        char fix[512];
                        int mdecls=0;
                        for (int ri=0;cx->root&&ri<cx->root->child_count;ri++) {
                            const Node *rd=cx->root->children[ri];
                            if (rd&&(rd->kind==NODE_BIND_STMT||rd->kind==NODE_MUT_BIND_STMT)
                                &&rd->child_count>0&&ident_same(rd->children[0],cx->src,nb,nlen))
                                mdecls++;
                        }
                        int has_fix=!alias&&mdecls==1&&md->def_node
                            &&let_mut_fix(cx->src,md->def_node,fix,sizeof fix);
                        if (has_fix&&!lp_init&&!bare_init_step(asc,cx->src,node))
                            diag_emit(DIAG_ERROR,E4070,node->start,node->line,node->col,msg,
                                "expected","mutable binding","got","immutable binding",
                                "fix",fix,(const char*)NULL);
                        else
                            diag_emit(DIAG_ERROR,E4070,node->start,node->line,node->col,msg,
                                "expected","mutable binding","got",alias?"import alias":"immutable binding",
                                (const char*)NULL);
                    }
                    return mk_type(A,TY_VOID);
                }
                if (md&&md->kind==DECL_MUT&&cx->env->arena_depth>0) arena_global=1;
            }
            if (immutable) {
                if (tc_can_emit(cx)) {
                    /* The `fix` rewrites a `let`; a parameter or an `mt`
                     * arm binding has no `let` to rewrite and no `mut` form (AGENTS §6: a fix
                     * only where it is correct in every case), so only an
                     * immutable `let` carries one. */
                    int is_let=lb->kind==NODE_BIND_STMT;
                    char msg[384];
                    if (lp_init&&is_let)
                        /* 127.289: two repairs are plausible -- `let i=mut.`
                         * on the binding (the loop then assigns it) or
                         * `lp(let i=..` (a fresh loop variable, the outer
                         * binding untouched) -- and they run differently, so
                         * neither is a `fix` (AGENTS §6). */
                        snprintf(msg,sizeof(msg),
                            "cannot assign to immutable binding '%s'; a bare 'lp' init assigns the binding in force: "
                            "write 'lp(let %s=' for a new loop variable, or declare it 'let %s=mut.'",nb,nb,nb);
                    else if (lp_init)
                        snprintf(msg,sizeof(msg),
                            "cannot assign to immutable binding '%s'; a bare 'lp' init assigns the binding in force, "
                            "and a %s cannot be assigned: write 'lp(let %s=' for a new loop variable",
                            nb,lb->kind==NODE_MATCH_ARM?"match-arm binding":"parameter",nb);
                    else if (is_let)
                        snprintf(msg,sizeof(msg),
                            "cannot assign to immutable binding '%s'; declare with 'mut' to make mutable",nb);
                    else
                        snprintf(msg,sizeof(msg),
                            "cannot assign to immutable binding '%s'; a %s cannot be assigned, copy it into a 'let %s=mut.' first",
                            nb,lb->kind==NODE_MATCH_ARM?"match-arm binding":"parameter",nb);
                    char fix[512];
                    /* 127.289: nor on the step of a loop whose bare init
                     * assigns the same binding (bare_init_step).  127.468:
                     * worded from the declaration (let_mut_fix). */
                    if (is_let&&!lp_init&&!bare_init_step(asc,cx->src,node)
                        &&let_mut_fix(cx->src,lb,fix,sizeof fix))
                        diag_emit(DIAG_ERROR,E4070,node->start,node->line,node->col,msg,
                            "expected","mutable binding","got","immutable binding",
                            "fix",fix,(const char*)NULL);
                    else
                        diag_emit(DIAG_ERROR,E4070,node->start,node->line,node->col,msg,
                            "expected","mutable binding","got","immutable binding",
                            (const char*)NULL);
                }
                return mk_type(A,TY_VOID);
            }
        }
        if (node->child_count>1&&type_as_value(cx,node->children[1]))  /* 127.227 */
            return mk_type(A,TY_VOID);
        Type *lhs=node->child_count>0?infer(cx,node->children[0]):mk_type(A,TY_UNKNOWN);
        Type *rhs=node->child_count>1?infer(cx,node->children[1]):mk_type(A,TY_UNKNOWN);
        /* 127.323: a fallible result assigned to an untyped `mut` binding
         * (`let y=mut.0; y=g()`) that is never consumed as a union (C067's
         * `mt r` after `r=s.toint(..)`, union_bind_consumed_rec) is read
         * as its value: E4031.  A typed target is judged below. */
        if (lhs->kind==TY_UNKNOWN&&rhs->kind==TY_ERROR_TYPE
            &&node->children[0]->kind==NODE_IDENT&&cx->fn_node) {
            char an[256]; TOKSTR(an,cx->src,node->children[0]);
            int al=(int)strlen(an);
            const Node *alb=tk_binder_at(cx->fn_node,cx->src,node->children[0],an,al,NULL);
            CopySeen seen; seen.b=NULL; seen.n=seen.cap=0;
            if (alb&&(alb->kind==NODE_MUT_BIND_STMT||alb->kind==NODE_LOOP_INIT)
                &&!union_bind_consumed(cx,alb,an,al,&seen)) {
                char wh[320];
                snprintf(wh,sizeof wh,"the assignment to '%s' (a 'mut' binding that is never "
                         "matched, propagated with '!' or returned as a union)",an);
                union_value_use(cx,node->children[1],rhs,NULL,wh);
                return mk_type(A,TY_VOID);
            }
        }
        if (node->child_count>1&&node->children[0]->kind==NODE_IDENT)
            module_union_store(cx,node->children[0],node->children[1],rhs);
        const Type *jl=lhs, *jr=rhs;                                  /* 127.714 */
        if (node->child_count>1) {
            jl=judged(cx,node->children[0],lhs);
            jr=judged(cx,node->children[1],rhs);
            if (lhs->kind==TY_UNKNOWN&&node->children[0]->kind==NODE_IDENT
                &&names_a_type(jr,0)) {
                const Node *ab=fnval_binding(cx,node->children[0]);
                if (ab&&ab->kind==NODE_MUT_BIND_STMT) nom_store_add(cx,ab,jr);
            }
            /* 127.702: a fallible value in place of one with another error
             * type: the `$err` arm would read it as the first's. */
            const Type *ul=union_held(cx,node->children[0],lhs,0);
            if (!ul&&held_union(cx,node->children[1])) {   /* what an assignment above gave it */
                HeldSeen seen; seen.n=0; seen.when=HELD_ABOVE;
                ul=held_union_rec(cx,node->children[0],&seen);
            }
            const Type *ur=ul?union_other_than(cx,node->children[1],ul):NULL;
            if (ur) { jl=ul; jr=ur; }
            /* 127.759: an un-annotated `mut` begun with a number or bool. */
            if (jl->kind==TY_UNKNOWN) jl=begun_scalar(cx,node->children[0],jr,jl);
            else if (lhs->kind==TY_UNKNOWN&&jr->kind==TY_ERROR_TYPE&&jl->kind!=TY_ERROR_TYPE
                     &&holds_unions_of(cx,node->children[0],jr->elem)) jl=lhs;
        }
        if (jl->kind!=TY_UNKNOWN&&jr->kind!=TY_UNKNOWN&&!types_compat(jr,jl)
            &&!lit_narrows(cx->src,node->children[1],jl)) {        /* 127.230 (4) */
            char fix[128]; snprintf(fix,sizeof(fix),"cast RHS to %s using 'as'",type_name(jl));
            emit_mm(cx,node,jl,jr,cast_fix_certain(jr,jl)?fix:NULL);
        }
        /* 127.526: E5001 (memory-model.md §2.4).  Inside an {arena} block,
         * at any depth, a value of a heap type (str, array, map, struct or
         * sum, closure, or an error union whose value is one) assigned to a
         * module-level `mut` binding outlives the block.  A scalar is
         * never allocated, so assigning one is not an escape, and a store
         * to an outer local is not checked: which of those the {arena} ADR
         * (127.525) rejects or copies out is its open question.  No `fix`:
         * the repair (a local, a copy, or moving the store out of the
         * block) depends on the program. */
        else if (arena_global&&tc_region_bound(rhs)&&tc_can_emit(cx)) {
            char nb[256]; TOKSTR(nb,cx->src,node->children[0]);
            char msg[384];
            snprintf(msg,sizeof msg,
                "value escapes arena scope: a %s assigned inside an {arena} block to module-level '%s' outlives the block",
                type_name(rhs),nb);
            diag_emit(DIAG_ERROR,E5001,node->start,node->line,node->col,msg,
                "expected","a scalar, or a binding declared inside the block","got",type_name(rhs),
                (const char*)NULL);
        }
        return mk_type(A,TY_VOID);
    }

    /* ── Return statement ──────────────────────────────────────────────
     * Validates the returned value against the enclosing function's
     * declared return type (cx->fn_ret).
     *
     * Three cases are checked:
     *   1. Void function returning a value: emits E4031 with fix hint
     *      "remove the return value".
     *   2. Non-void function returning the wrong type: emits E4031
     *      with fix hint suggesting an 'as' cast.
     *   3. Error-union function (T!Err): the return value may be either
     *      the success type T (checked via types_equal on fn_ret->elem)
     *      or the error struct Err (checked via struct name comparison).
     *      Both are accepted without error.
     *
     * Returns TY_VOID (the return statement itself produces no value
     * in the enclosing statement context).
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_RETURN_STMT: {
        if (node->child_count>0&&type_as_value(cx,node->children[0]))  /* 127.227 */
            return mk_type(A,TY_VOID);
        Type *val=node->child_count>0?infer(cx,node->children[0]):mk_type(A,TY_VOID);
        if (node->child_count>0&&cx->fn_ret&&cx->fn_ret->kind!=TY_VOID)
        {
            val=(Type *)judged(cx,node->children[0],val);              /* 127.714 */
            /* `<alias.f(..)`: a union returned whole carries its error, which
             * must be of this function's error type. */
            if (cx->fn_ret->kind==TY_ERROR_TYPE&&val->kind!=TY_ERROR_TYPE) {
                const Type *du=union_other_than(cx,node->children[0],cx->fn_ret);
                if (du) val=(Type *)du;
            }
        }
        check_variant_ctor_return(cx,node);   /* 127.59 */
        /* 127.725: `fn(k:i64){<bad(k)}` has no type to return an error in. */
        if (node->child_count>0&&cx->fn_ret&&cx->fn_ret->kind==TY_UNKNOWN)
            union_value_use(cx,node->children[0],val,NULL,"a closure with no return type");
        if (cx->fn_ret&&cx->fn_ret->kind==TY_VOID&&node->child_count>0
            &&val->kind!=TY_UNKNOWN&&val->kind!=TY_VOID) {
            if (tc_can_emit(cx)) {
                diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,
                    "void function cannot return a value",
                    "expected","void","got",type_name(val),
                    "fix","remove the return value",(const char*)NULL);
            }
        } else if (cx->fn_ret&&cx->fn_ret->kind!=TY_UNKNOWN&&val->kind!=TY_UNKNOWN
            &&!types_compat(val,cx->fn_ret)
            &&!lit_narrows(cx->src,node->children[0],cx->fn_ret)) {   /* 127.230 (4) */
            /* In error-union functions (T!Err), allow returning either
             * the success type T or the error type Err. */
            int ok=0;
            if (cx->fn_ret->kind==TY_ERROR_TYPE) {
                if (cx->fn_ret->elem&&(types_compat(val,cx->fn_ret->elem)
                    ||lit_narrows(cx->src,node->children[0],cx->fn_ret->elem))) ok=1;
                if (val->kind==TY_STRUCT&&cx->fn_ret->name&&val->name
                    &&strcmp(cx->fn_ret->name,val->name)==0) ok=1;
                if (raises_err_binding(cx,node->children[0],val)) ok=1;   /* 127.702 */
            }
            if (!ok) {
                /* AGENTS.md §6: the `fix` is populated only when it is
                 * correct in every case.  "cast return value to T using
                 * 'as'" was emitted for EVERY mismatch — including
                 * `@(pt)` vs `@(void)` (ooke, 886bdb0), where no `as` cast
                 * exists and the real defect was the checker's.  It now
                 * fires only for a cast that compiles and cannot change the
                 * value: any integer into i64, or f32 into f64.  Every
                 * other mismatch gets no fix — narrowing, int<->float
                 * (127.64) and non-scalars have no certain repair. */
                int certain = cast_fix_certain(val,cx->fn_ret);
                char fix[128]; snprintf(fix,sizeof(fix),"cast return value to %s using 'as'",type_name(cx->fn_ret));
                emit_mm(cx,node,cx->fn_ret,val,certain?fix:NULL);
            }
        }
        /* ── Escape analysis (W5001) ─────────────────────────────────────
         * Check whether the returned expression references a binding from
         * a deeper scope (if/lp/arena block).  Literals and parameters
         * are always safe.  A local binding is safe only if it was created
         * at scope_depth 0 (function body level).  Bindings from deeper
         * scopes may reference arena-allocated values that are freed when
         * the block exits.
         *
         * Bug 110.7: returns of heap-allocated values (strings, arrays,
         * structs) are also safe — those types are passed by pointer and
         * the runtime owns the memory.  Only stack/arena-local primitives
         * actually escape on a `<binding` return.  Skip the warning when
         * the value's type is one of the heap-allocated kinds.
         * ──────────────────────────────────────────────────────────────── */
        if (node->child_count>0&&node->children[0]&&
            node->children[0]->kind==NODE_IDENT) {
            char rnb[128]; TOKSTR(rnb,cx->src,node->children[0]);
            int rlen=(int)strlen(rnb);
            /* Parameters are safe — caller owns them */
            if (!is_param(cx,rnb,rlen)) {
                int bd=lookup_bind_depth(cx,rnb,rlen);
                /* Bug 110.7: skip the warning for heap-allocated types
                 * (strings, arrays, structs) which are passed by pointer
                 * and outlive the block.  Also skip for TY_UNKNOWN — the
                 * inferred type for bindings in nested blocks is often
                 * not resolvable here, and W5001 should err on the side
                 * of NOT firing rather than spamming false positives. */
                int is_safe_kind = !val ||
                                   val->kind == TY_STR ||
                                   val->kind == TY_ARRAY ||
                                   val->kind == TY_STRUCT ||
                                   val->kind == TY_UNKNOWN;
                if (bd>0 && !is_safe_kind) {
                    char msg[256];
                    snprintf(msg,sizeof(msg),
                        "value '%s' escapes its scope: bound in a nested block (depth %d)",
                        rnb,bd);
                    diag_emit(DIAG_WARNING,5001,node->start,node->line,node->col,
                        msg,"fix","move the binding to the function body or return a copy",
                        (const char*)NULL);
                }
            }
        }
        return mk_type(A,TY_VOID);
    }

    /* ── Match statement ──────────────────────────────────────────────
     * Type-checks a match statement, which pattern-matches on a
     * scrutinee value.  The checker performs three validations:
     *
     *   1. Arm body type consistency (E4011): all match arms must
     *      produce values of the same type.  The first arm's type is
     *      used as the reference; subsequent arms are compared against
     *      it.  TY_UNKNOWN arms are tolerated (poison propagation).
     *
     *   2. Boolean exhaustiveness (E4010): when the scrutinee is
     *      TY_BOOL, both 'true' and 'false' arms must be present.
     *      Missing arms emit separate E4010 diagnostics.
     *
     *   3. Arm body inference: each arm's body expression is recursively
     *      inferred so that nested expressions are also type-checked.
     *
     * Returns the common arm type, or TY_VOID if no arms exist.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_MATCH_STMT: {
        if (node->child_count<1) return mk_type(A,TY_VOID);
        Type *scr=infer(cx,node->children[0]),*arm_type=NULL; int has_t=0,has_f=0;
        /* 138.3: a std call's adopted scalar return (std_scalar_ret) is not
         * the scrutinee's type for a match: `mt file.exists(p) {$ok:v v;
         * $err:e false}` is lowered as a RESULT match on the status channel
         * (C087, 127.202), and a bool-typed scrutinee drew a false E4010 for
         * missing true/false arms.  The scrutinee is judged as before the
         * adoption -- unknown. */
        if (node->children[0]&&node->children[0]->kind==NODE_CALL_EXPR
            &&scr&&scr->kind!=TY_UNKNOWN&&std_scalar_ret(cx,node->children[0]))
            scr=mk_type(A,TY_UNKNOWN);
        int discarded=(cx->mt_discard==node);
        const Node *arm_body=NULL;   /* 127.195: the arm that set arm_type */
        Type *untyped=NULL;          /* 127.724: an untyped_value before any typed arm */
        int has_result_arm=0;   /* 127.202 */
        /* Collect match arm variant names for sum type exhaustiveness check */
        const char *arm_tags[64]; int arm_tag_count=0;
        for (int i=1;i<node->child_count;i++) {
            const Node *arm=node->children[i];
            if (!arm||arm->kind!=NODE_MATCH_ARM) continue;
            if (scr->kind==TY_BOOL&&arm->child_count>0&&arm->children[0]&&arm->children[0]->kind==NODE_BOOL_LIT) {
                char pb[8]; TOKSTR(pb,cx->src,arm->children[0]);
                if (strcmp(pb,"true")==0) has_t=1; else has_f=1;
            }
            /* Record variant tag from arm pattern (children[0] = NODE_TYPE_IDENT) */
            if (arm->child_count>0&&arm->children[0]&&arm->children[0]->kind==NODE_TYPE_IDENT) {
                char tb[128]; TOKSTR(tb,cx->src,arm->children[0]);
                if (arm_tag_count<64) arm_tags[arm_tag_count++]=ty_intern(A,tb);
                if (!strcmp(tb,"ok")||!strcmp(tb,"Ok")||!strcmp(tb,"err")||!strcmp(tb,"Err"))
                    has_result_arm=1;
            }
            /* 127.195: the arm's BODY is children[2]; children[1] is the
             * binding name.  Until this was fixed only the binding was
             * inferred, so no arm body was ever type-checked and E4011
             * compared binding types.  The binding is in force while the
             * body is inferred (arm_bind_type), shadowing any parameter,
             * local or module name it collides with, as codegen binds it. */
            if (arm->child_count<3||!arm->children[2]) continue;
            const Node *body=arm->children[2];
            int pushed=0;
            if (arm->children[1]&&arm->children[1]->kind==NODE_IDENT
                &&cx->armb_count<TKC_MAX_ARM_BINDS) {
                int k=cx->armb_count++;
                cx->armb[k].name=cx->src+arm->children[1]->tok_start;
                cx->armb[k].len=arm->children[1]->tok_len;
                cx->armb[k].ty=arm_bind_type(cx,node,arm);
                /* 127.484: a sum variant's payload. */
                if (cx->armb[k].ty->kind==TY_UNKNOWN) {
                    Type *vt=sum_variant_payload_type(cx,scr,arm);
                    if (vt) cx->armb[k].ty=vt;
                }
                cx->armb[k].body=body;
                pushed=1;
            }
            /* An arm body of a discarded match is itself discarded. */
            if (discarded&&body->kind==NODE_MATCH_STMT) cx->mt_discard=body;
            /* 127.252 residue: so is an expression-if that is the arm body --
             * its branches' tails are statements, as for a statement `if`.
             * It was taken for a used value: a one-sided match in its branch
             * tail drew E4010 "the match's value is used" although the
             * whole outer match was discarded. */
            if (discarded&&body->kind==NODE_IF_STMT) cx->if_discard=body;
            Type *at=infer(cx,body);
            Type *st=!discarded&&at&&at->kind==TY_UNKNOWN&&body->kind!=NODE_RETURN_STMT
                    ?untyped_value(cx,body,0):NULL;     /* 127.724: while its name is in force */
            if (pushed) cx->armb_count--;
            /* An early-return arm leaves the function; it yields no value
             * (codegen skips it for the same reason, 114.47).  An arm whose
             * type is unresolved is tolerated, as before. */
            if (body->kind==NODE_RETURN_STMT||!at) continue;
            /* 127.724: a value untyped to infer() (`s.len(e)`, a `.getor`) is
             * still no str and no f64 when its call says so.  It is compared,
             * and never types the match.  Any integer beside another is fine. */
            if (st&&st->kind!=TY_VOID&&!null_filler(cx,body)) {
                Type *w=arm_type?arm_type:untyped;
                if (!w) { untyped=st; continue; }
                if (!(is_integer(w)&&is_integer(st))) { arm_type=w; at=st; }
            }
            if (at->kind==TY_UNKNOWN) continue;
            if (!arm_type&&untyped&&!(is_integer(untyped)&&is_integer(at))
                &&!null_filler(cx,body)&&!arm_raises(cx,node,body,at)) arm_type=untyped;
            /* 127.724: a call in an `$err` arm (`$err:e failret(e.msg)`) was
             * taken for one made for its effect and not compared; beside a str
             * arm its integer was used as a pointer (exit 139).  A match that
             * stands as a statement still discards both. */
            /* 127.340: a match RETURNED from a `T!E` function may yield the
             * function's error value from an arm -- `<mt s.toint(x) {$ok:v
             * v+100;$err:e $e{$bad:1}}` returns that path as an error
             * (127.245, C401).  Such an arm leaves as the error side, as a
             * `<` arm does, so it is not compared with the ok value. */
            if (!discarded&&arm_raises(cx,node,body,at)) continue;
            if (!arm_type) { arm_type=at; arm_body=body; continue; }
            /* The null filler: a literal `0` or `false` arm beside an arm of
             * a pointer type (str, array, map, struct) is the idiom
             * `let cfg=mt r {$ok:v v;$err:e 0}` — codegen stores a null
             * pointer, which is what was written (toke-ooke's tests use it,
             * guarded by an earlier ok/err check).  Tolerated, and the
             * pointer type becomes the one later arms are compared with. */
            if (ptr_kind(arm_type)&&null_filler(cx,body)) continue;
            /* 127.702: but not a filler in the `$ok` arm beside the error's
             * own value: the match is typed from its `$ok` arm, so the
             * pointer came back as an integer. */
            if (ptr_kind(at)&&null_filler(cx,arm_body)
                &&!names_err_binding(cx,body)) { arm_type=at; arm_body=body; continue; }
            /* E4011 only where the match's value is used.  A match standing
             * as a statement discards its value, and its arms are free to be
             * a void call in one arm and a value in another. */
            if (discarded||types_equal(arm_type,at)) continue;
            /* u64 beside i64 (`$ok:v v.len; $err:e 0`) is the widening
             * types_compat already grants a value flow; bool is not. */
            if ((at->kind==TY_U64&&arm_type->kind==TY_I64)
                ||(at->kind==TY_I64&&arm_type->kind==TY_U64)) continue;
            /* 127.632: an integer literal arm adopts its siblings' narrow
             * width when it fits, as a literal does in every other slot
             * (lit_narrows) and as the tails of an expression-`if` do
             * (if_tails_agree).  When every arm so far was a literal, the
             * later typed arm's width is the match's, and each of those
             * literals must fit it.  Only a literal: `0-1` is i64
             * arithmetic here as in `let a:i32=0-1`; the literal is `-1`. */
            if (lit_narrows(cx->src,body,arm_type)) continue;
            if (mt_lit_arms_narrow(cx->src,node,i,at)) { arm_type=at; arm_body=body; continue; }
            if (tc_first_report(cx,arm)&&tc_can_emit(cx)) {
                char msg[256];
                snprintf(msg,sizeof(msg),"match arms have inconsistent types: '%s' vs '%s'",type_name(arm_type),type_name(at));
                /* No `fix`: which arm is wrong is not decidable (errors.md
                 * E4011: fix field absent). */
                diag_emit(DIAG_ERROR,E4011,body->start,body->line,body->col,msg,
                          "expected",type_name(arm_type),"got",type_name(at),
                          (const char*)NULL);
                if (arm_type==untyped) arm_type=at;       /* the match is what infer() knows */
            }
        }
        if (!discarded) {
            arms_agree_nominal(cx,node);   /* 127.714 */
            branches_one_error(cx,node,"match arms");
        }
        check_mt_layout(cx,node);   /* 139.15 */
        /* 127.202: a result match over a known non-union scalar. */
        if (has_result_arm) {
            const char *st=mt_nonunion_scalar(cx,node->children[0],0);
            if (st&&tc_first_report(cx,node->children[0])&&tc_can_emit(cx)) {
                const Node *sn=node->children[0];
                char msg[384];
                snprintf(msg,sizeof(msg),
                    "type mismatch: expected an error union 'T!E', got '%s' — a "
                    "'$ok'/'$err' match tests the value against 0, so a plain '%s' "
                    "takes '$err' whenever it is 0",st,st);
                diag_emit(DIAG_ERROR,E4031,sn->start,sn->line,sn->col,msg,
                          "expected","T!E","got",st,(const char*)NULL);
            }
        }
        /* 138.37 (loke T-66): variant arms on a KNOWN non-union scalar.
         * `f=h(e:i64):$r{<mt e {$notfound:v ..;$permission:v ..;$io:v ..}}`
         * passed --check and the build stopped with E9005 ("the sum type of
         * the matched value is not established"): an integer has no variants
         * for a label to select.  Judged only where mt_nonunion_scalar is
         * certain of the scalar; a result match is 127.202's (above), and a
         * label naming a primitive, an option side or a declared type is left
         * to the type-named lowering.  No `fix`: whether a sum-typed value was
         * meant, or integer-literal arms, is not decidable. */
        if (!has_result_arm&&arm_tag_count>0) {
            const char *st=mt_nonunion_scalar(cx,node->children[0],0);
            const Node *vl=NULL;
            static const char *const tl[]={"some","none","str","i64","i32","i16",
                "i8","u64","u32","u16","u8","f64","f32","bool","byte","void",NULL};
            for (int i=1;st&&i<node->child_count&&!vl;i++) {
                const Node *arm=node->children[i];
                if (!arm||arm->kind!=NODE_MATCH_ARM||arm->child_count<1||!arm->children[0]
                    ||arm->children[0]->kind!=NODE_TYPE_IDENT) continue;
                char tb[128]; TOKSTR(tb,cx->src,arm->children[0]);
                int named_type=0;
                for (int q=0;tl[q]&&!named_type;q++) if (!strcmp(tb,tl[q])) named_type=1;
                if (!named_type&&cx->env->names) {
                    if (type_decl_named(cx,tb)) named_type=1;
                    for (int q=0;q<cx->env->names->itype_count&&!named_type;q++)
                        if (tid_label_is(tb,cx->env->names->itypes[q].name)) named_type=1;
                }
                if (!named_type) vl=arm->children[0];
            }
            if (vl&&tc_first_report(cx,node)&&tc_can_emit(cx)) {
                char tb[128]; TOKSTR(tb,cx->src,vl);
                char msg[384];
                snprintf(msg,sizeof(msg),
                    "type mismatch: expected a sum type, got '%s' -- '$%s' names a "
                    "variant, and type '%s' has no variants, so no arm can be selected",
                    st,tb,st);
                diag_emit(DIAG_ERROR,E4031,vl->start,vl->line,vl->col,msg,
                          "expected","a sum type","got",st,(const char*)NULL);
            }
        }
        /* 127.249 (2): a result match whose VALUE is used must have both
         * sides.  `let a=mt g() {$ok:v v}` was accepted and the missing
         * side lowered as the zero value of the result type (138.2's empty
         * side), so a failure read as 0 or "" -- a silent wrong value.  A
         * match standing as a statement is left alone: there an `$err` arm
         * alone runs only on failure and an `$ok` arm alone only on success
         * (C400 case 7), which is complete.  Any label other than ok counts
         * as the error side (`$err`, or a variant of a flat error sum).
         * No `fix`: the arm's body is not decidable here. */
        if (has_result_arm&&!discarded) {
            int has_ok=0,has_other=0;
            for (int ai=0;ai<arm_tag_count;ai++) {
                if (!strcmp(arm_tags[ai],"ok")||!strcmp(arm_tags[ai],"Ok")) has_ok=1;
                else has_other=1;
            }
            if (has_ok!=has_other&&tc_first_report(cx,node)&&tc_can_emit(cx)) {
                char msg[256];
                snprintf(msg,sizeof(msg),
                    "non-exhaustive match: missing arm for '%s' -- the match's value "
                    "is used, and without that arm it is the zero value when %s",
                    has_ok?"$err":"$ok",has_ok?"the call fails":"the call succeeds");
                diag_emit(DIAG_ERROR,E4010,node->start,node->line,node->col,msg,
                    "expected",has_ok?"an '$err' arm":"an '$ok' arm","got","missing",
                    (const char*)NULL);
            }
        }
        /* 127.721: the same for a match that names error variants only, or the
         * ok value's variants: `mt t(5){$a:a "a";$b:b "err"}` over an i64!$sum
         * passed --check and failed the build (E9003).  Every arm is on the
         * error side (or on neither), so nothing handles success.  The
         * type-named spelling `{$i64:v ..;$rec:e ..}` has its ok arm. */
        if (!has_result_arm&&arm_tag_count>0&&node->children[0]) {
            const Node *ul=union_leaf(cx,node->children[0],0);
            const Type *ut=ul?union_of_node(cx,ul):NULL;
            const char *en=ut?(ut->name==MAP_LOOKUP_ERR?"none":ut->name[0]=='$'?ut->name+1:ut->name):NULL;
            char on[160]="";
            if (ut&&ut->elem&&ut->elem->kind!=TY_UNKNOWN) snprintf(on,sizeof on,"%s",type_name(ut->elem));
            int has_ok=!ut||(!on[0]&&arm_tag_count>1);
            for (int ai=0;ai<arm_tag_count&&!has_ok;ai++)
                if (!strcmp(arm_tags[ai],"some")||!strcmp(arm_tags[ai],on[0]=='$'?on+1:on)
                    ||(on[0]&&tid_label_is(arm_tags[ai],on))) has_ok=1;
            if (ut&&has_ok&&!on[0]) {     /* T not known here: are they all E's? */
                Type *es=cov_err_sum(cx,node->children[0],0);
                int all=es&&es->field_names&&es->field_count>0;
                for (int ai=0;ai<arm_tag_count&&all;ai++) {
                    int hit=!strcmp(arm_tags[ai],en);
                    for (int vi=0;vi<es->field_count&&!hit;vi++) {
                        const char *vn=es->field_names[vi];
                        if (vn&&vn[0]=='$') vn++;
                        if (vn&&!strcmp(vn,arm_tags[ai])) hit=1;
                    }
                    all=hit;
                }
                has_ok=!all;
            }
            if (!has_ok&&tc_first_report(cx,node)&&tc_can_emit(cx))
                diag_emit(DIAG_ERROR,E4010,node->start,node->line,node->col,
                    "non-exhaustive match: missing arm for '$ok' -- the matched value is a "
                    "fallible result, and no arm handles its success",
                    "expected","an '$ok' arm","got","missing",(const char*)NULL);
        }
        /* Bool exhaustiveness check.  127.586: no `fix` -- errors.md gives
         * E4010 none, and "add a match arm for 'true'" was advice, not a
         * repair: what the arm's body should be is not decidable (AGENTS
         * §6; 127.581 dropped the same prose fix from the sum path). */
        if (scr->kind==TY_BOOL&&!has_t) {
            if (tc_can_emit(cx))
                diag_emit(DIAG_ERROR,E4010,node->start,node->line,node->col,
                    "non-exhaustive match: missing arm for 'true'",
                    "expected","true arm","got","missing",(const char*)NULL);
        }
        if (scr->kind==TY_BOOL&&!has_f) {
            if (tc_can_emit(cx))
                diag_emit(DIAG_ERROR,E4010,node->start,node->line,node->col,
                    "non-exhaustive match: missing arm for 'false'",
                    "expected","false arm","got","missing",(const char*)NULL);
        }
        /* 127.367: a match on a RECORD value whose arms name variants.  A
         * record has fields, not variants, so `$a:n` cannot select anything;
         * when the arm names happened to equal the field names the
         * exhaustiveness check below found them all, --check passed, and the
         * build failed at each arm (E4031 from codegen).  A result match
         * (`$ok`/`$err`, whose scrutinee may be typed by its ok record) is
         * not judged here.  No `fix`: whether a sum was meant, or a field
         * read, is not decidable. */
        int rec_scr=0;
        /* 127.380: legacy (--legacy) sum variants are uppercase field names
         * with no `$`, indistinguishable from record fields; the default
         * alphabet has no uppercase, so an uppercase field name marks a legacy
         * declaration, where record-vs-sum is not decidable: not judged. */
        int legacy_decl=scr->kind==TY_STRUCT&&scr->field_count>0&&scr->field_names
            &&scr->field_names[0]&&scr->field_names[0][0]>='A'
            &&scr->field_names[0][0]<='Z';
        if (scr->kind==TY_STRUCT&&scr->name&&arm_tag_count>0&&!has_result_arm
            &&!legacy_decl&&reraise_err_shape(cx,scr->name)==1) {
            rec_scr=1;
            const Node *fa=NULL;
            for (int i=1;i<node->child_count&&!fa;i++) {
                const Node *arm=node->children[i];
                if (arm&&arm->kind==NODE_MATCH_ARM&&arm->child_count>0
                    &&arm->children[0]&&arm->children[0]->kind==NODE_TYPE_IDENT)
                    fa=arm->children[0];
            }
            if (!fa) fa=node;
            if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                char msg[384];
                snprintf(msg,sizeof(msg),
                    "match on a record: '$%s' is a record, not a sum type, so it has "
                    "no variants for '$%s' to name -- match a sum value, or read a field",
                    scr->name,arm_tags[0]);
                diag_emit(DIAG_ERROR,E4080,fa->start,fa->line,fa->col,msg,
                    "expected","a sum type","got",type_name(scr),(const char*)NULL);
            }
        }
        /* Sum type exhaustiveness check: if scrutinee is a struct (sum type)
         * with variant fields, verify every variant is covered by a match arm. */
        /* 127.424: an imported record is a product -- imported_struct_type
         * never hands the checker a sum (those stay unknown) -- so its
         * fields are not variants.  A result match over one (`mt
         * rows.get(0) {$ok:r r;$err:e $csvrow{..}}`, once db.many /
         * csv.parse bind their typed arrays) drew "missing variant(s)
         * 'fields'". */
        int imported_product=0;
        if (has_result_arm&&scr->kind==TY_STRUCT&&scr->name&&cx->env->names) {
            const ImportedType *it=imported_type_lookup(cx->env->names,scr->name);
            if (it&&!it->is_sum) imported_product=1;
            /* 127.426: so is a local default-syntax record.  `t=$pt{x:i64}`
             * with `mt ps.get(0) {$ok:r r;$err:e $pt{x:0}}` drew "missing
             * variant(s) 'x'".  Only a declaration that settles the question
             * is judged a product (local_record_decl); a sum, or a --legacy
             * declaration where record and sum share a spelling (G012, G045,
             * 127.380), keeps the check. */
            if (!imported_product&&local_record_decl(cx,scr->name))
                imported_product=1;
            /* 127.633: and a sum read out of an array.  `mt a.get(0)
             * {$ok:e mt e{..};$err:q 0}` on an @($s) tests the lookup, not
             * the element's variants, and drew "missing variant(s) 'a',
             * 'b'" for the outer match. */
            if (!imported_product&&mt_sum_elem_lookup(cx,node->children[0],scr,arm_tags,arm_tag_count))
                imported_product=1;
        }
        /* 127.581: the sum a scrutinee whose type is not a sum is known to
         * hold (cov_scr_sum) -- an `$err:e` binding of a fallible call whose
         * error is a std, user-module or local sum, or a parameter annotated
         * with an imported sum -- is judged here exactly as a user sum is. */
        const Type *cov=scr;
        if (!(scr->kind==TY_STRUCT&&scr->field_count>0&&scr->field_names)
            &&arm_tag_count>0&&!has_result_arm) {
            Type *cs=cov_scr_sum(cx,node->children[0],0);
            if (cs&&cs->field_count>0&&cs->field_names) cov=cs;
        }
        /* 127.581: a FLAT result match -- `mt f(){$ok:v ..;$notfound:m ..}`,
         * whose other arms name variants of the call's error sum (127.231)
         * -- is judged over that sum too: the lowering's tag chain sent an
         * unlisted variant to the last arm.  Only when every non-ok arm
         * names one of the sum's variants (an `$err` arm, or a type-named
         * arm, is not the flat form and is left as before). */
        int cov_flat=0;
        if (has_result_arm&&arm_tag_count>1) {
            int okn=0,othern=0,errn=0;
            for (int ai=0;ai<arm_tag_count;ai++) {
                if (!strcmp(arm_tags[ai],"ok")||!strcmp(arm_tags[ai],"Ok")) okn++;
                else if (!strcmp(arm_tags[ai],"err")||!strcmp(arm_tags[ai],"Err")) errn++;
                else othern++;
            }
            Type *es=(okn==1&&errn==0&&othern>0)?cov_err_sum(cx,node->children[0],0):NULL;
            if (es&&es->field_count>0&&es->field_names) {
                int allv=1;
                for (int ai=0;ai<arm_tag_count&&allv;ai++) {
                    if (!strcmp(arm_tags[ai],"ok")||!strcmp(arm_tags[ai],"Ok")) continue;
                    int hit=0;
                    for (int vi=0;vi<es->field_count&&!hit;vi++) {
                        const char *vn=es->field_names[vi];
                        if (vn&&vn[0]=='$') vn++;
                        if (vn&&!strcmp(vn,arm_tags[ai])) hit=1;
                    }
                    if (!hit) allv=0;
                }
                if (allv) { cov=es; cov_flat=1; }
            }
        }
        if ((cov_flat||(!rec_scr&&!imported_product))&&cov->kind==TY_STRUCT&&cov->field_count>0&&cov->field_names) {
            char missing[512]; missing[0]='\0'; int miss_count=0;
            for (int vi=0;vi<cov->field_count;vi++) {
                const char *vn=cov->field_names[vi];
                if (!vn) continue;
                if (vn[0]=='$') vn++;   /* a .tki spells its variants `$notfound` */
                int found=0;
                for (int ai=0;ai<arm_tag_count;ai++) {
                    if (strcmp(vn,arm_tags[ai])==0) { found=1; break; }
                }
                if (!found) {
                    if (miss_count>0) { size_t cur_len=strlen(missing);
                        snprintf(missing+cur_len,sizeof(missing)-cur_len,", "); }
                    size_t cur_len=strlen(missing);
                    snprintf(missing+cur_len,sizeof(missing)-cur_len,"'%s'",vn);
                    miss_count++;
                }
            }
            if (miss_count>0) {
                if (tc_can_emit(cx)) {
                    char msg[768];
                    snprintf(msg,sizeof(msg),"non-exhaustive match: missing variant(s) %s",missing);
                    /* Non-exhaustive match is E4010 (errors.md), not E5001
                     * (which is arena-escape only).  127.581: no `fix` --
                     * errors.md gives E4010 none, and what each missing
                     * arm's body should be is not decidable (AGENTS §6). */
                    diag_emit(DIAG_ERROR,E4010,node->start,node->line,node->col,msg,
                        "expected","an arm for every variant","got","missing",
                        (const char*)NULL);
                }
            }
        }
        /* 127.195: no arm yielded a known type (every arm unresolved or an
         * early return) — the match's type is unknown, not void. */
        if (!arm_type) return mk_type(A,node->child_count>1?TY_UNKNOWN:TY_VOID);
        return arm_type;
    }

    /* ── Arena statement ──────────────────────────────────────────────
     * The 'arena { ... }' block introduces a scoped allocation region.
     * Values allocated inside an arena block must not escape to outer
     * scopes — assigning an arena-local value to a module-scope variable
     * is a compile-time error (E5001).
     *
     * Tracking is done via cx->env->arena_depth, which is incremented
     * on entry and decremented on exit.  Inside the block, at any depth,
     * a NODE_ASSIGN_STMT whose LHS resolves to a module-level `mut`
     * binding and whose value has a heap type triggers E5001
     * (memory-model.md §2.4; see NODE_ASSIGN_STMT, 127.526).
     *
     * All child statements are recursively inferred for normal type
     * checking.  Returns TY_VOID.
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_ARENA_STMT: {
        int saved_bc=cx->bind_count;   /* 137.6: see NODE_IF_STMT */
        cx->env->arena_depth++;
        cx->scope_depth++;
        /* 127.526: the block's one child is its NODE_STMT_LIST.  The old
         * loop looked for assignments among the children themselves, so it
         * never saw one and E5001 was never emitted; the check now sits in
         * NODE_ASSIGN_STMT, which sees every statement of the body at any
         * depth while arena_depth > 0. */
        for (int i=0;i<node->child_count;i++) infer(cx,node->children[i]);
        cx->scope_depth--;
        cx->env->arena_depth--;
        cx->bind_count=saved_bc;
        return mk_type(A,TY_VOID);
    }

    /* ── Function declaration ────────────────────────────────────────────
     * Processes a function definition in two phases:
     *
     * Phase 1 — Resolve return type and validate pointer usage (E2010):
     *   Scans children for NODE_RETURN_SPEC to determine the function's
     *   return type.  If a NODE_STMT_LIST child is present, the function
     *   has a body (i.e. is not extern).  Non-extern functions must not
     *   use pointer types (*T) in parameters or return type — pointer
     *   types are FFI-only in Profile 1.
     *
     * Phase 2 — Type-check the function body:
     *   Saves and restores cx->fn_ret and cx->fn_node (supporting nested
     *   function declarations, though Profile 1 does not currently allow
     *   them).  Then recursively infers all child nodes, which includes
     *   the function body's statements and any return statements that
     *   will be validated against the saved fn_ret.
     *
     * Returns TY_VOID (a function declaration is a statement).
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_FUNC_DECL: {
        Type *ret=mk_type(A,TY_VOID);
        int has_body=0;
        for (int i=0;i<node->child_count;i++) {
            const Node *ch=node->children[i];
            if (ch&&ch->kind==NODE_RETURN_SPEC&&ch->child_count>0)
                ret=resolve_return_spec(cx,ch);
            if (ch&&ch->kind==NODE_STMT_LIST) has_body=1;
        }
        /* E2010: pointer types are only allowed in extern (bodyless) functions */
        if (has_body) {
            for (int i=0;i<node->child_count;i++) {
                const Node *ch=node->children[i];
                if (ch&&ch->kind==NODE_PARAM&&ch->child_count>1) {
                    Type *pt=resolve_type(cx,ch->children[1]);
                    if (contains_ptr(pt)) {
                        if (tc_can_emit(cx))
                            diag_emit(DIAG_ERROR,E2010,ch->start,ch->line,ch->col,
                                "pointer type *T used outside extern function","fix",(const char*)NULL);
                    }
                }
            }
            if (contains_ptr(ret)) {
                if (tc_can_emit(cx))
                    diag_emit(DIAG_ERROR,E2010,node->start,node->line,node->col,
                        "pointer type *T used outside extern function","fix",(const char*)NULL);
            }
        }
        Type *saved=cx->fn_ret; cx->fn_ret=ret;
        const Node *saved_fn=cx->fn_node; cx->fn_node=node;
        /* Save and reset escape-analysis state for this function */
        int saved_depth=cx->scope_depth; cx->scope_depth=0;
        int saved_bc=cx->bind_count; cx->bind_count=0;
        /* Reset per-function error counter (story 84.1.9) */
        int saved_fec=cx->fn_error_count; cx->fn_error_count=0;
        for (int i=0;i<node->child_count;i++) infer(cx,node->children[i]);
        /* 127.762: not when the body already has an error (E4071 on the tail) */
        if (has_body && !cx->fn_error_count) check_body_returns(cx,node,ret);
        cx->fn_error_count=saved_fec;
        cx->bind_count=saved_bc; cx->scope_depth=saved_depth;
        cx->fn_node=saved_fn; cx->fn_ret=saved;
        return mk_type(A,TY_VOID);
    }

    /* ── Closure (127.224 item 3, 127.223 item 1) ────────────────────────
     * A closure is walked like any other expression — its captures resolve
     * against the enclosing function, so cx->fn_node stays put — but a `<`
     * in its body returns from the CLOSURE.  With no case here the body was
     * checked against the enclosing function's return type:
     * `fn(s:str):str{<"x"}` inside `main():i64` was a false E4031, and after
     * a nested closure the outer closure's `<` was judged the same way.
     * A closure with no return spec has no declared type to check against,
     * so its returns are left unjudged (TY_UNKNOWN).  The result is what the
     * generic walk returned before, so the closure's own type is unchanged. */
    case NODE_FUNC_REF: {                   /* 124.0c item 2 */
        char mp[256];
        char al[128],pb[256]; TOKSTR(al,cx->src,node);
        const char *std=node->child_count>0?import_module_path(cx,al,pb,sizeof pb):NULL;
        if (std&&!strncmp(std,"std.",4)) {       /* runtime glue: no toke function to refer to */
            if (tc_first_report(cx,node)&&tc_can_emit(cx)) {
                char fb[128],msg[512]; TOKSTR(fb,cx->src,node->children[0]);
                snprintf(msg,sizeof msg,"'&%s.%s': a function of a standard module cannot be referred to; "
                         "pass a closure that calls it",al,fb);
                diag_emit(DIAG_ERROR,E4031,node->start,node->line,node->col,msg,
                          "expected","a function of a toke module","got",fb,(const char*)NULL);
            }
            return mk_type(A,TY_UNKNOWN);
        }
        if (node->child_count>0&&!func_ref_import(cx,node,mp,sizeof mp)&&mp[0]
            &&tc_first_report(cx,node)&&tc_can_emit(cx)) {     /* 127.729 */
            char ab[128],fb[128],msg[512];
            TOKSTR(ab,cx->src,node); TOKSTR(fb,cx->src,node->children[0]);
            snprintf(msg,sizeof msg,"module '%s' has no exported member '%s'",mp,fb);
            name_closest_member(cx,ab,fb,msg,sizeof msg);
            diag_emit(DIAG_ERROR,E4027,node->start,node->line,node->col,msg,
                      "got",fb,(const char*)NULL);
        }
        Type *ft=func_ref_sig(cx,node);
        return ft?ft:mk_type(A,TY_UNKNOWN);
    }
    case NODE_CLOSURE: {
        Type *ret=mk_type(A,TY_UNKNOWN);
        for (int i=0;i<node->child_count;i++) {
            const Node *ch=node->children[i];
            if (ch&&ch->kind==NODE_RETURN_SPEC&&ch->child_count>0)
                ret=resolve_return_spec(cx,ch);
        }
        Type *saved=cx->fn_ret; cx->fn_ret=ret;
        for (int i=0;i<node->child_count;i++) infer(cx,node->children[i]);
        cx->fn_ret=saved;
        /* 124.0c item 2: a closure's value is a function of its declared
         * signature (it was the type of the body's last statement). */
        return params_sig(cx,node,1);
    }

    /* ── Statement list ──────────────────────────────────────────────────
     * Walk children in order.  If a NODE_RETURN_STMT is encountered and
     * there are subsequent statements, emit E5002 (unreachable code).
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_STMT_LIST: {
        Type *last=mk_type(A,TY_VOID);
        const Node *tail=NULL;
        int saw_return=0;
        /* 127.252 (2): this list is a branch of an expression-if, so its
         * last statement is the if's value, not a discarded statement. */
        int valued=(cx->valued_block==node);
        if (valued) cx->valued_block=NULL;
        int last_i=-1;
        for (int i=0;i<node->child_count;i++) if (node->children[i]) last_i=i;
        for (int i=0;i<node->child_count;i++) {
            const Node *ch=node->children[i];
            if (!ch) continue;
            if (saw_return) {
                if (tc_can_emit(cx))
                    diag_emit(DIAG_ERROR,E5002,ch->start,ch->line,ch->col,
                        "unreachable code after return statement","fix",(const char*)NULL);
                break; /* stop checking after first unreachable */
            }
            /* 127.195: a match standing as a statement discards its value,
             * so E4011 (arm agreement) does not apply to it. */
            /* 127.252 (2): an `if` standing as a statement discards its
             * value too, so its branches' tails are statements.  Neither
             * holds for the tail of an expression-if's branch: that match
             * or if IS the value, so E4010/E4011 apply to it. */
            if (!(valued&&i==last_i)) {
                const Node *ms=ch;
                if (ms->kind==NODE_EXPR_STMT&&ms->child_count>0) ms=ms->children[0];
                if (ms&&ms->kind==NODE_MATCH_STMT) cx->mt_discard=ms;
                if (ms&&ms->kind==NODE_IF_STMT) cx->if_discard=ms;
            }
            last=infer(cx,ch);
            tail=ch;
            if (ch->kind==NODE_RETURN_STMT) saw_return=1;
            /* 137.14 / 138.10 (loke T-26): a comparison standing as a
             * statement computes a bool and drops it.  `x.a==9;` (meant as
             * the assignment `x.a=9`) compiled as a silent no-op, and `<` being
             * both return and less-than makes `g()<$ok(1)` a comparison too.
             * The LAST statement of a list is left alone: it may be the value
             * of an expression-if or arm, and a function body's tail is
             * E4071's.  No `fix`: `=` for `==` is the likely repair for `==`
             * alone, and not for the other five operators. */
            if (i<node->child_count-1&&ch->kind==NODE_EXPR_STMT&&ch->child_count>0
                &&ch->children[0]&&ch->children[0]->kind==NODE_BINARY_EXPR) {
                const Node *be=ch->children[0];
                int op=be->op;
                if ((op==TK_EQ||op==TK_NE||op==TK_LT||op==TK_GT||op==TK_LE||op==TK_GE)
                    &&tc_first_report(cx,ch)&&tc_can_emit(cx)) {
                    diag_emit(DIAG_ERROR,E4074,be->start,be->line,be->col,
                              "a comparison stands as a statement: its result is "
                              "computed and discarded, so the statement does nothing",
                              "expected","an assignment, a call or a return",
                              "got","a discarded comparison",(const char*)NULL);
                }
            }
        }
        if (!saw_return && tail && is_fn_body(cx,node))
            check_tail_expr(cx,tail,last);
        return last;
    }

    /* ── If statement ─────────────────────────────────────────────────────
     * Increments scope_depth for the then/else branch bodies so that
     * bindings created inside are tracked at a deeper scope level.
     * Escape analysis (E5001) uses this to detect returns of values
     * bound inside a conditional block.
     *
     * NODE_IF_STMT children:
     *   children[0] = condition expression (inferred at current depth)
     *   children[1] = NODE_STMT_LIST — then-branch body (deeper scope)
     *   children[2] = NODE_STMT_LIST — else-branch body (deeper scope, optional)
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_IF_STMT: {
        /* Infer condition at current depth.  127.323: a fallible bool
         * (`if(gb()){..}`) took the zero filler on a failure -- E4031. */
        if (node->child_count>0) {
            Type *ct=infer(cx,node->children[0]);
            union_value_use(cx,node->children[0],ct,"bool","an 'if' condition");
        }
        /* Infer then/else branches at increased depth.
         * 137.6: the bind side-table is popped with the scope.  Nothing used
         * to pop it, so a `let x` inside the branch left a depth-1 entry
         * behind, and lookup_bind_depth — which searches BACKWARDS so the
         * most recent wins — answered "depth 1" for the OUTER x afterwards.
         * W5001 then told the reader that a function-body binding "escapes
         * its scope: bound in a nested block", naming the wrong binding for
         * a program that has no escape at all. */
        int saved_bc=cx->bind_count;
        cx->scope_depth++;
        Type *then_ty=mk_type(A,TY_VOID);
        /* 127.252 (2): an `if` not standing as a statement is an expression
         * whose value is its branches' tails; an `el if` inherits the
         * statement-ness of the if it continues. */
        int if_discarded=(cx->if_discard==node);
        if (if_discarded) cx->if_discard=NULL;
        Type *br_ty[3]={NULL,NULL,NULL};
        for (int i=1;i<node->child_count;i++) {
            const Node *br=node->children[i];
            if (br&&br->kind==NODE_STMT_LIST&&!if_discarded) cx->valued_block=br;
            if (br&&br->kind==NODE_IF_STMT&&if_discarded) cx->if_discard=br;
            Type *bt=infer(cx,node->children[i]);
            cx->valued_block=NULL;
            if (i<3) br_ty[i]=bt;
            if (i==1) then_ty=bt;   /* A1: expression-if yields the then-branch tail type */
        }
        cx->scope_depth--;
        cx->bind_count=saved_bc;
        if (!if_discarded&&node->child_count>=3) {
            if_tails_agree(cx,node,br_ty[1],br_ty[2]);
            branches_one_error(cx,node,"if branches");
        }
        /* As an expression, the if yields its then-branch tail value's type.
         * Statement-position `if` callers discard the returned type. */
        return then_ty;
    }

    /* ── Loop statement ───────────────────────────────────────────────────
     * Increments scope_depth for the loop body so that bindings created
     * inside are tracked at a deeper scope level.
     *
     * NODE_LOOP_STMT children:
     *   children[0] = NODE_LOOP_INIT (optional init — deeper scope)
     *   children[1] = condition expression
     *   children[2] = step expression
     *   children[3] = NODE_STMT_LIST body (deeper scope)
     * ──────────────────────────────────────────────────────────────────── */
    case NODE_LOOP_STMT: {
        int saved_bc=cx->bind_count;   /* 137.6: see NODE_IF_STMT */
        cx->scope_depth++;
        /* 127.323: the condition is children[1] after a NODE_LOOP_INIT,
         * else children[0] (`lp(cond){..}`); the last child is the body.
         * A fallible bool there took the zero filler on a failure. */
        int lci=(node->child_count>0&&node->children[0]
                 &&node->children[0]->kind==NODE_LOOP_INIT)?1:0;
        for (int i=0;i<node->child_count;i++) {
            Type *lt=infer(cx,node->children[i]);
            if (i==lci&&i<node->child_count-1)
                union_value_use(cx,node->children[i],lt,"bool","a 'lp' condition");
        }
        cx->scope_depth--;
        cx->bind_count=saved_bc;
        return mk_type(A,TY_VOID);
    }

    /* ── Default fallthrough ─────────────────────────────────────────────
     * Handles all node kinds not explicitly matched above (e.g.
     * NODE_TYPE_DECL).
     * These nodes do not have specific type rules — the checker simply
     * recurses into all children so that any nested expressions and
     * statements are still validated.
     *
     * Returns the type of the last child (useful for expression-position
     * blocks where the block's value is the final expression).
     * ──────────────────────────────────────────────────────────────────── */
    /* sc { ... } — structured concurrency block (story 76.1.1b) */
    case NODE_SCOPE_STMT: {
        for (int i=0;i<node->child_count;i++) infer(cx,node->children[i]);
        return mk_type(A,TY_VOID);
    }
    /* 127.570 (ADR-0017 D4.2): `sc E` is a task handle sc():T, T the type
     * the call E has (an error union included).  The operand is inferred
     * whatever it is, so it is checked as an ordinary expression; that it
     * must be a call (E4085), where the task may stand (E4082, E5003), where
     * its handle may go (E4083) and that a fallible one is read (E4084) are
     * sc_rules', which run after this walk, because infer() is re-entered
     * from a binding's uses and has no reliable view of the context. */
    case NODE_SC_TASK_EXPR: {
        Type *ht=mk_type(A,TY_TASK);
        Type *et=node->child_count>0?infer(cx,node->children[0]):mk_type(A,TY_UNKNOWN);
        if (!ht) return mk_type(A,TY_UNKNOWN);
        if (!sc_result_known(et)) {                    /* 127.571 */
            Type *it=node->child_count>0?sc_iface_type(cx,node->children[0]):NULL;
            if (!it&&node->child_count>0) it=sc_recv_type(cx,node->children[0]);
            if (it) et=it;
        }
        ht->elem=et?et:mk_type(A,TY_UNKNOWN);
        return ht;
    }
    /* 127.570: a handle type standing where a value is read is a type, not
     * a value (E4033 via type_as_value where that is judged). */
    case NODE_SC_TYPE:
        return mk_type(A,TY_UNKNOWN);
    case NODE_SPAWN_EXPR:                                 /* 127.572 */
        withdrawn_spawn(cx,node);
        return mk_type(A,TY_UNKNOWN);
    default: {
        Type *last=mk_type(A,TY_VOID);
        for (int i=0;i<node->child_count;i++) last=infer(cx,node->children[i]);
        return last;
    }
    }
}

/*
 * type_check — public entry point for the type checker pass.
 *
 * Called by the compiler driver after lexing, parsing, and name resolution.
 * Initialises a TypeEnv and a Ctx, then walks every top-level AST node
 * through infer(), which recursively validates all expressions and
 * statements.
 *
 * Parameters:
 *   ast   — the root AST node (NODE_PROGRAM) produced by the parser.
 *   src   — the original source text (used by TOKSTR to extract names).
 *   names — the NameEnv populated by the name resolver (names.c).
 *   arena — the memory arena for allocating Type nodes.
 *   out   — the TypeEnv to populate (caller-allocated, zeroed).
 *
 * Returns:
 *    0  — all type checks passed, no diagnostics emitted.
 *   -1  — one or more type errors were detected (diagnostics already
 *          emitted via diag_emit).
 *   -1  — also returned immediately if any input pointer is NULL
 *          (defensive guard).
 */
/*
 * ══ 127.570: the ADR-0017 `sc` task rules (stage S3) ══════════════════════
 *
 * infer() types the forms (NODE_SC_TASK_EXPR is `sc():T`, a read `h()` is T,
 * resolve_type reads `sc():T`).  The rules that depend on WHERE a form stands
 * run here, in one walk after inference, because infer() is re-entered from
 * every use of a binding and has no reliable view of the context:
 *
 *   E4085  the operand of `sc` is not a call               (semantics 7.1.3 (1))
 *   E4082  `sc E` not inside an sc block of its own function body   (7.1.3 (4))
 *   E5003  `sc E` inside an {arena} block whose sc block is outside it (7.1.9)
 *   E4083  a handle escapes the sc block that started its task        (7.1.6)
 *   E4084  a fallible task's result is not read on every path         (7.1.7 (2))
 *
 * None carries a `fix`: each has several plausible repairs (ADR-0017 D4.4).
 * The walk runs only when the program holds an `sc` form, so a program
 * without one is checked exactly as before.  E4084 uses the path analysis
 * below (fp_run), written so that 127.575 (error-union consumption on every
 * path) can reuse it unchanged.
 */

/* ── Path analysis over toke's structured control flow ────────────────────
 *
 * INTERFACE (127.570; to be reused by 127.575):
 *
 *     FlowPath fp = { nbits, ud, enter, visit, exit };
 *     fp_run(&fp, arena, region);
 *
 * `region` is the statement list being analysed (an sc block's body for
 * E4084; a function body for union consumption).  fp_run walks it in
 * evaluation order and carries a set of `nbits` obligations, the "open"
 * bits of an FpState (fp_set / fp_clear / fp_test).  The client callbacks,
 * any of which may be NULL:
 *
 *   enter(ud, n, st)        before n's operands are evaluated;
 *   visit(ud, n, st)        after them (post-order, in evaluation order).
 *                           Either may open or discharge bits.  A node inside
 *                           a loop is entered and visited once per fixpoint
 *                           round, so a client must be idempotent there.
 *   exit(ud, n, st, kind)   on every edge that leaves the region, with the
 *                           state on that edge: FP_EXIT_END (falling off the
 *                           region's end; n = the region), FP_EXIT_RETURN (a
 *                           `<` / `rt`, after its value is evaluated, so a
 *                           value that discharges counts), FP_EXIT_PROPAGATE
 *                           (a `!`, after its operand), FP_EXIT_BREAK (a `br`
 *                           whose loop encloses the region).  A bit still set
 *                           there is an obligation not met on that path.  An
 *                           exit inside a loop may be reported once per round.
 *
 * Control flow (semantics.md 3.4-3.6, 5.2): `if` with and without `el`; `mt`
 * (each arm is a path; exhaustiveness is E4010's business); the right
 * operand of `&&` / `||`; `lp` -- its init, its condition at least once, then
 * body, step and condition zero or more times, iterated to a fixpoint, with
 * `br` going to the loop's exit; `<` and `br` end their path, `!` forks one
 * edge out and continues.  A closure is a function body of its own: only
 * the closure node is visited, none of its statements.  Unreachable
 * statements (after `<` / `br`) are not walked.
 *
 * JOIN IS UNION: after an `if`, an `mt` or a loop a bit is open when it is
 * open on ANY incoming path.  The analysis therefore answers "discharged on
 * EVERY path", which is what E4084 (owner resolution 5) and design.md's
 * "every error path is handled explicitly" (127.575) ask.
 */
typedef enum { FP_EXIT_END, FP_EXIT_RETURN, FP_EXIT_PROPAGATE, FP_EXIT_BREAK } FpExit;
typedef struct { unsigned long long *w; int live; } FpState;
typedef struct FlowPath {
    int nbits;
    void *ud;
    void (*enter)(void *ud, const Node *n, FpState *st);
    void (*visit)(void *ud, const Node *n, FpState *st);
    void (*exit)(void *ud, const Node *n, const FpState *st, FpExit kind);
} FlowPath;

static int  fp_test(const FpState *s, int b) { return (int)((s->w[b >> 6] >> (b & 63)) & 1ULL); }
static void fp_set(FpState *s, int b)   { s->w[b >> 6] |=  (1ULL << (b & 63)); }
static void fp_clear(FpState *s, int b) { s->w[b >> 6] &= ~(1ULL << (b & 63)); }

typedef struct FpLoop { const Node *loop; FpState brk; struct FpLoop *outer; } FpLoop;
typedef struct {
    const FlowPath *fp; Arena *A; int nw;
    FpLoop *loops;            /* loops entered inside the region, innermost first */
    int oom;
} FpRun;

static int fp_alloc(FpRun *r, FpState *s, int live) {
    s->w = (unsigned long long *)arena_alloc(r->A, (size_t)r->nw * sizeof(unsigned long long));
    if (!s->w) { r->oom = 1; s->live = 0; return 0; }
    memset(s->w, 0, (size_t)r->nw * sizeof(unsigned long long));
    s->live = live;
    return 1;
}
static void fp_copy(FpRun *r, FpState *d, const FpState *s) {
    memcpy(d->w, s->w, (size_t)r->nw * sizeof(unsigned long long)); d->live = s->live;
}
static void fp_join(FpRun *r, FpState *d, const FpState *s) {   /* d |= s */
    if (!s->live) return;
    if (!d->live) { fp_copy(r, d, s); return; }
    for (int i = 0; i < r->nw; i++) d->w[i] |= s->w[i];
}
static int fp_same(FpRun *r, const FpState *a, const FpState *b) {
    if (a->live != b->live) return 0;
    return memcmp(a->w, b->w, (size_t)r->nw * sizeof(unsigned long long)) == 0;
}
static int fp_is_type_node(const Node *n) {
    switch (n->kind) {
    case NODE_TYPE_IDENT: case NODE_TYPE_EXPR: case NODE_ARRAY_TYPE: case NODE_MAP_TYPE:
    case NODE_FUNC_TYPE: case NODE_PTR_TYPE: case NODE_SC_TYPE: case NODE_RETURN_SPEC:
        return 1;
    default: return 0;
    }
}

static void fp_eval(FpRun *r, const Node *n, FpState *st, int depth);
static void fp_seq(FpRun *r, const Node *n, int from, FpState *st, int depth) {
    for (int i = from; i < n->child_count && st->live && !r->oom; i++)
        if (n->children[i]) fp_eval(r, n->children[i], st, depth + 1);
}
static void fp_eval(FpRun *r, const Node *n, FpState *st, int depth) {
    const FlowPath *fp = r->fp;
    if (!n || !st->live || r->oom || depth > 2000) return;
    if (fp_is_type_node(n) || n->kind == NODE_FUNC_REF) return;
    if (fp->enter) fp->enter(fp->ud, n, st);
    switch (n->kind) {
    case NODE_CLOSURE: case NODE_FUNC_DECL:
        break;                                      /* a body of its own */
    case NODE_IF_STMT: {
        if (n->child_count > 0) fp_eval(r, n->children[0], st, depth + 1);
        if (!st->live) break;
        FpState el;
        if (!fp_alloc(r, &el, 1)) return;
        fp_copy(r, &el, st);
        if (n->child_count > 1) fp_eval(r, n->children[1], st, depth + 1);
        if (n->child_count > 2) fp_eval(r, n->children[2], &el, depth + 1);
        fp_join(r, st, &el);
        break;
    }
    case NODE_MATCH_STMT: {
        if (n->child_count > 0) fp_eval(r, n->children[0], st, depth + 1);
        if (!st->live || n->child_count < 2) break;
        FpState in, out;
        if (!fp_alloc(r, &in, 1) || !fp_alloc(r, &out, 0)) return;
        fp_copy(r, &in, st);
        for (int i = 1; i < n->child_count; i++) {
            const Node *arm = n->children[i];
            if (!arm) continue;
            fp_copy(r, st, &in);
            if (arm->kind == NODE_MATCH_ARM) {
                if (fp->enter) fp->enter(fp->ud, arm, st);
                fp_seq(r, arm, 2, st, depth);       /* [pattern, binding, value] */
                if (st->live && fp->visit) fp->visit(fp->ud, arm, st);
            } else fp_eval(r, arm, st, depth + 1);
            fp_join(r, &out, st);
        }
        fp_copy(r, st, &out);
        break;
    }
    case NODE_BINARY_EXPR:
        if ((n->op == TK_AND || n->op == TK_OR) && n->child_count == 2) {
            fp_eval(r, n->children[0], st, depth + 1);
            if (!st->live) break;
            FpState rs;
            if (!fp_alloc(r, &rs, 1)) return;
            fp_copy(r, &rs, st);
            fp_eval(r, n->children[1], &rs, depth + 1);   /* some paths only */
            fp_join(r, st, &rs);
            break;
        }
        fp_seq(r, n, 0, st, depth);
        break;
    case NODE_LOOP_STMT: {
        /* [init, cond, step, body] or [cond, body] */
        const Node *init = NULL, *cond = NULL, *step = NULL, *body = NULL;
        if (n->child_count >= 4) { init = n->children[0]; cond = n->children[1];
                                   step = n->children[2]; body = n->children[3]; }
        else if (n->child_count >= 2) { cond = n->children[0]; body = n->children[n->child_count - 1]; }
        else if (n->child_count == 1) body = n->children[0];
        if (init) fp_eval(r, init, st, depth + 1);
        if (cond && st->live) fp_eval(r, cond, st, depth + 1);
        if (!st->live) break;
        FpLoop lp; lp.loop = n; lp.outer = r->loops;
        FpState head, it;
        if (!fp_alloc(r, &lp.brk, 0) || !fp_alloc(r, &head, 1) || !fp_alloc(r, &it, 1)) return;
        fp_copy(r, &head, st);
        /* 127.718: lp does not outlive this frame's hold on r->loops -- the
         * loop below has no return, and lp.outer is put back right after it.
         * cppcheck does not follow the restore. */
        /* cppcheck-suppress autoVariables */
        r->loops = &lp;
        for (int round = 0; round < 64 && !r->oom; round++) {
            fp_copy(r, &it, &head);
            if (body) fp_eval(r, body, &it, depth + 1);
            if (step && it.live) fp_eval(r, step, &it, depth + 1);
            if (cond && it.live) fp_eval(r, cond, &it, depth + 1);
            FpState prev; if (!fp_alloc(r, &prev, 1)) break;
            fp_copy(r, &prev, &head);
            fp_join(r, &head, &it);
            if (fp_same(r, &prev, &head)) break;
        }
        r->loops = lp.outer;
        fp_copy(r, st, &head);                      /* the condition said no */
        fp_join(r, st, &lp.brk);                    /* or a `br` left */
        break;
    }
    case NODE_BREAK_STMT:
        if (fp->visit) fp->visit(fp->ud, n, st);
        if (r->loops) fp_join(r, &r->loops->brk, st);
        else if (fp->exit) fp->exit(fp->ud, n, st, FP_EXIT_BREAK);
        st->live = 0;
        return;
    case NODE_RETURN_STMT:
        fp_seq(r, n, 0, st, depth);
        if (!st->live) return;
        if (fp->visit) fp->visit(fp->ud, n, st);
        if (fp->exit) fp->exit(fp->ud, n, st, FP_EXIT_RETURN);
        st->live = 0;
        return;
    case NODE_PROPAGATE_EXPR:
        if (n->child_count > 0) fp_eval(r, n->children[0], st, depth + 1);
        if (!st->live) return;
        if (fp->exit) fp->exit(fp->ud, n, st, FP_EXIT_PROPAGATE);
        break;
    default:
        fp_seq(r, n, 0, st, depth);
        break;
    }
    if (st->live && fp->visit) fp->visit(fp->ud, n, st);
}
/* Returns 0, or -1 when the arena is exhausted (the analysis is then void,
 * and the caller reports nothing rather than something wrong). */
static int fp_run(const FlowPath *fp, Arena *A, const Node *region) {
    if (!fp || !A || !region || fp->nbits <= 0) return 0;
    FpRun r; r.fp = fp; r.A = A; r.nw = (fp->nbits + 63) / 64; r.loops = NULL; r.oom = 0;
    FpState st;
    if (!fp_alloc(&r, &st, 1)) return -1;
    fp_eval(&r, region, &st, 0);
    if (r.oom) return -1;
    if (st.live && fp->exit) fp->exit(fp->ud, region, &st, FP_EXIT_END);
    return r.oom ? -1 : 0;
}

/* ── The sc rules proper ─────────────────────────────────────────────────── */

/* A pointer-keyed map from each node to its parent, built once per program
 * that holds an sc form (the AST has no parent links). */
typedef struct { const Node **k; const Node **v; unsigned cap; } ScParents;
static unsigned sc_hash(const Node *p, unsigned cap) {
    unsigned long long x = (unsigned long long)(size_t)p;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
    return (unsigned)(x & (cap - 1));
}
static int sc_count(const Node *n, int d) {
    if (!n || d > 4000) return 0;
    int c = 1;
    for (int i = 0; i < n->child_count; i++) c += sc_count(n->children[i], d + 1);
    return c;
}
static void sc_par_put(ScParents *pm, const Node *n, const Node *p) {
    unsigned h = sc_hash(n, pm->cap);
    while (pm->k[h] && pm->k[h] != n) h = (h + 1) & (pm->cap - 1);
    pm->k[h] = n; pm->v[h] = p;
}
static void sc_par_fill(ScParents *pm, const Node *n, int d) {
    if (!n || d > 4000) return;
    for (int i = 0; i < n->child_count; i++)
        if (n->children[i]) { sc_par_put(pm, n->children[i], n); sc_par_fill(pm, n->children[i], d + 1); }
}

typedef struct {
    Ctx *cx; const Node *root; ScParents par;
    /* binding -> home sc block memo (sc_bind_home) */
    const Node **mb; const Node **mh; signed char *ms; int mn, mcap;
    /* tasks already given an E4084 */
    const Node **rep; int rn, rcap;
} ScRules;

static const Node *sc_parent(const ScRules *sr, const Node *n) {
    if (!n || !sr->par.cap) return NULL;
    unsigned h = sc_hash(n, sr->par.cap);
    while (sr->par.k[h]) {
        if (sr->par.k[h] == n) return sr->par.v[h];
        h = (h + 1) & (sr->par.cap - 1);
    }
    return NULL;
}
static int sc_child_index(const Node *p, const Node *c) {
    for (int i = 0; p && i < p->child_count; i++) if (p->children[i] == c) return i;
    return -1;
}
static int ty_has_task(const Type *t, int d) {
    if (!t || d > 8) return 0;
    if (t->kind == TY_TASK) return 1;
    if ((t->kind == TY_ARRAY || t->kind == TY_ERROR_TYPE) && ty_has_task(t->elem, d + 1)) return 1;
    if (t->kind == TY_MAP) {
        if (ty_has_task(t->elem, d + 1)) return 1;
        if (t->field_count > 0 && t->field_types && ty_has_task(t->field_types[0], d + 1)) return 1;
    }
    return 0;
}
/* infer() as the main walk ran it at `e`: inside its function, whose
 * declaration answers a local name (cx->fn_node), and with e's own rtype
 * left as the main walk set it. */
static const Node *sc_fn_decl(const ScRules *sr, const Node *n);
static const Node *sc_binder(ScRules *sr, const Node *id);
/* The question is asked silently: whatever the inference would report was
 * reported (or not) by the main walk, and must not be said twice or count
 * against the program here. */
static const Type *sc_infer(ScRules *sr, const Node *e) {
    Ctx *cx = sr->cx;
    const Node *sf = cx->fn_node; Type *sret = cx->fn_ret; Type *saved = e->rtype;
    int herr = cx->had_error, fec = cx->fn_error_count, rc = cx->reported_count;
    int sup = diag_suppressed();
    cx->fn_node = sc_fn_decl(sr, e); cx->fn_ret = NULL;
    diag_suppress(1);
    const Type *t = infer(cx, e);
    diag_suppress(sup);
    cx->fn_node = sf; cx->fn_ret = sret; ((Node *)e)->rtype = saved;
    cx->had_error = herr; cx->fn_error_count = fec; cx->reported_count = rc;
    return t;
}
/* The type of a value node: its memoised rtype when that is known, or a
 * fresh inference (an operand the main walk did not reach, or reached
 * without a type). */
static const Type *sc_type_of(ScRules *sr, const Node *e) {
    if (!e || fp_is_type_node(e)) return NULL;
    if (e->rtype && e->rtype->kind != TY_UNKNOWN) return e->rtype;
    if (e->kind == NODE_IDENT && !sc_binder(sr, e)) return e->rtype;
    const Type *t = sc_infer(sr, e);
    return t ? t : e->rtype;
}
static const Node *sc_binder(ScRules *sr, const Node *id) {
    if (!id || id->kind != NODE_IDENT) return NULL;
    return tk_binder_at(sr->root, sr->cx->src, id, sr->cx->src + id->tok_start, id->tok_len, NULL);
}
/* The innermost sc block a task belongs to, or NULL (E4082).  *in_arena is
 * set when an {arena} block lies between the task and that sc block. */
static const Node *sc_task_block(const ScRules *sr, const Node *task, int *in_arena) {
    int ar = 0;
    for (const Node *p = sc_parent(sr, task); p; p = sc_parent(sr, p)) {
        if (p->kind == NODE_SCOPE_STMT) { if (in_arena) *in_arena = ar; return p; }
        if (p->kind == NODE_ARENA_STMT) ar = 1;
        if (p->kind == NODE_CLOSURE || p->kind == NODE_FUNC_DECL) break;
    }
    if (in_arena) *in_arena = 0;
    return NULL;
}
static int sc_block_depth(const ScRules *sr, const Node *blk) {
    int d = 0;
    for (const Node *p = blk; p; p = sc_parent(sr, p)) {
        if (p->kind == NODE_SCOPE_STMT) d++;
        if (p->kind == NODE_CLOSURE || p->kind == NODE_FUNC_DECL) break;
    }
    return d;
}
static const Node *sc_fn_root(const ScRules *sr, const Node *n) {
    for (const Node *p = n; p; p = sc_parent(sr, p))
        if (p->kind == NODE_CLOSURE || p->kind == NODE_FUNC_DECL) return p;
    return sr->root;
}
static const Node *sc_fn_decl(const ScRules *sr, const Node *n) {
    for (const Node *p = n; p; p = sc_parent(sr, p))
        if (p->kind == NODE_FUNC_DECL) return p;
    return NULL;
}
/* `R.m(..)` on an array or map receiver: a collection method, whose
 * arguments are elements, not arguments in the sense of D4.3. */
static int sc_coll_method(ScRules *sr, const Node *call) {
    if (!call || call->kind != NODE_CALL_EXPR || call->child_count < 1) return 0;
    const Node *cal = call->children[0];
    if (!cal || cal->kind != NODE_FIELD_EXPR || cal->child_count < 2) return 0;
    const Node *rv = cal->children[0];
    if (!rv || rv->kind == NODE_TYPE_IDENT) return 0;
    const Type *rt = sc_type_of(sr, rv);
    return rt && (rt->kind == TY_ARRAY || rt->kind == TY_MAP);
}

static int sc_first_e4084(ScRules *sr, const Node *task) {
    for (int i = 0; i < sr->rn; i++) if (sr->rep[i] == task) return 0;
    if (sr->rn == sr->rcap) {
        int nc = sr->rcap ? sr->rcap * 2 : 16;
        const Node **nr = (const Node **)arena_alloc(sr->cx->env->arena, (size_t)nc * sizeof(Node *));
        if (!nr) return 1;
        if (sr->rn) memcpy(nr, sr->rep, (size_t)sr->rn * sizeof(Node *));
        sr->rep = nr; sr->rcap = nc;
    }
    sr->rep[sr->rn++] = task;
    return 1;
}

static void sc_e4083(ScRules *sr, const Node *at, const char *route, const char *got) {
    Ctx *cx = sr->cx;
    if (!at || !tc_first_report(cx, at) || !tc_can_emit(cx)) return;
    char msg[512];
    snprintf(msg, sizeof msg,
             "a task handle escapes the sc block that started its task: %s. "
             "A handle (or an array or map holding one) may not outlive its "
             "block; read it there with h() and pass the value",
             route);
    diag_emit(DIAG_ERROR, E4083, at->start, at->line, at->col, msg,
              "expected", "a handle used only inside its sc block",
              "got", got, (const char *)NULL);
    cx->had_error = 1;
}

/* ── E4083 (1): where `sc():T` may be written ── */
static void sc_type_pos(ScRules *sr, const Node *t, const char *where, int allowed, int d) {
    if (!t || d > 64) return;
    switch (t->kind) {
    case NODE_SC_TYPE: {
        if (!allowed) {
            char route[256];
            snprintf(route, sizeof route,
                     "the handle type sc():T is written in %s; it may be written only "
                     "in a local let annotation and in a typed-empty literal", where);
            sc_e4083(sr, t, route, "sc():T");
        }
        for (int i = 0; i < t->child_count; i++)
            sc_type_pos(sr, t->children[i], "the result type of a task handle type", 0, d + 1);
        return;
    }
    case NODE_ARRAY_TYPE:
        for (int i = 0; i < t->child_count; i++) sc_type_pos(sr, t->children[i], where, allowed, d + 1);
        return;
    case NODE_MAP_TYPE:
        if (t->child_count > 0) sc_type_pos(sr, t->children[0], "a map key", 0, d + 1);
        for (int i = 1; i < t->child_count; i++) sc_type_pos(sr, t->children[i], where, allowed, d + 1);
        return;
    case NODE_FUNC_TYPE: case NODE_PTR_TYPE:
        for (int i = 0; i < t->child_count; i++)
            sc_type_pos(sr, t->children[i], t->kind == NODE_FUNC_TYPE ? "a function type"
                                                                     : "a pointer type", 0, d + 1);
        return;
    case NODE_RETURN_SPEC:
        for (int i = 0; i < t->child_count; i++) sc_type_pos(sr, t->children[i], where, allowed, d + 1);
        return;
    default:
        for (int i = 0; i < t->child_count; i++) sc_type_pos(sr, t->children[i], where, allowed, d + 1);
        return;
    }
}
/* A typed-empty literal: its element (or map value) type is an allowed
 * position, a map key is not; a value that is itself a typed-empty literal
 * (`@($str:@(sc():i64))`) is judged the same way. */
static void sc_typed_empty(ScRules *sr, const Node *lit, int d) {
    if (!lit || d > 32) return;
    if (lit->kind == NODE_ARRAY_LIT) { sc_type_pos(sr, lit->children[0], "", 1, 0); return; }
    const Node *e = lit->children[0];
    sc_type_pos(sr, e->children[0], "a map key", 0, 0);
    if (map_lit_typed_empty(e->children[1])) sc_typed_empty(sr, e->children[1], d + 1);
    else sc_type_pos(sr, e->children[1], "", 1, 0);
}

/* ── E4083 (3): the home block of a value holding handles ──
 *
 * The home of a handle is the sc block that started its task.  For a value
 * built from several (an array of handles), the DEEPEST home among them is
 * the binding constraint.  A name's home is that of every value stored in
 * it: its initialiser and each assignment to it (memoised; a cycle answers
 * no home). */
static const Node *sc_deeper(const ScRules *sr, const Node *a, const Node *b) {
    if (!a) return b;
    if (!b) return a;
    return sc_block_depth(sr, b) > sc_block_depth(sr, a) ? b : a;
}
static const Node *sc_expr_home(ScRules *sr, const Node *e, int d);
static void sc_assign_homes(ScRules *sr, const Node *n, const Node *b, const Node **h, int d) {
    if (!n || d > 2000) return;
    if (node_assigns(n) && n->child_count > 1 && n->children[0]
        && n->children[0]->kind == NODE_IDENT
        && ident_same(n->children[0], sr->cx->src, sr->cx->src + b->children[0]->tok_start,
                      b->children[0]->tok_len)
        && sc_binder(sr, n->children[0]) == b)
        *h = sc_deeper(sr, *h, sc_expr_home(sr, n->children[1], 0));
    for (int i = 0; i < n->child_count; i++) sc_assign_homes(sr, n->children[i], b, h, d + 1);
}
static const Node *sc_bind_home(ScRules *sr, const Node *b) {
    if (!b || (b->kind != NODE_BIND_STMT && b->kind != NODE_MUT_BIND_STMT
               && b->kind != NODE_LOOP_INIT) || b->child_count < 2 || !b->children[0])
        return NULL;
    for (int i = 0; i < sr->mn; i++)
        if (sr->mb[i] == b) return sr->ms[i] == 1 ? sr->mh[i] : NULL;   /* 0: in progress */
    if (sr->mn == sr->mcap) {
        int nc = sr->mcap ? sr->mcap * 2 : 16;
        Arena *A = sr->cx->env->arena;
        const Node **nb = (const Node **)arena_alloc(A, (size_t)nc * sizeof(Node *));
        const Node **nh = (const Node **)arena_alloc(A, (size_t)nc * sizeof(Node *));
        signed char *ns = (signed char *)arena_alloc(A, (size_t)nc);
        if (!nb || !nh || !ns) return NULL;
        if (sr->mn) { memcpy(nb, sr->mb, (size_t)sr->mn * sizeof(Node *));
                      memcpy(nh, sr->mh, (size_t)sr->mn * sizeof(Node *));
                      memcpy(ns, sr->ms, (size_t)sr->mn); }
        sr->mb = nb; sr->mh = nh; sr->ms = ns; sr->mcap = nc;
    }
    int slot = sr->mn++;
    sr->mb[slot] = b; sr->mh[slot] = NULL; sr->ms[slot] = 0;
    const Node *h = sc_expr_home(sr, b->children[b->child_count - 1], 0);
    sc_assign_homes(sr, sc_fn_root(sr, b), b, &h, 0);
    sr->mh[slot] = h; sr->ms[slot] = 1;
    return h;
}
static int sc_coll_method(ScRules *sr, const Node *call);
/* Type-directed: only a node whose VALUE can hold a handle has a home -- a
 * task, a name of a handle-holding type, an element read, a collection
 * method's result (`hs.append(h)`), a literal of handles, or the value of an
 * `if` / `mt`.  A read `h()`, a field (`hs.len`) and an ordinary call's
 * result hold no handle. */
static const Node *sc_expr_home(ScRules *sr, const Node *e, int d) {
    if (!e || d > 2000) return NULL;
    const Node *h = NULL;
    switch (e->kind) {
    case NODE_SC_TASK_EXPR:
        return sc_task_block(sr, e, NULL);
    case NODE_IDENT:
        return ty_has_task(sc_type_of(sr, e), 0) ? sc_bind_home(sr, sc_binder(sr, e)) : NULL;
    case NODE_INDEX_EXPR:
        return e->child_count > 0 ? sc_expr_home(sr, e->children[0], d + 1) : NULL;
    case NODE_CALL_EXPR:
        if (e->child_count < 1 || !e->children[0]) return NULL;
        if (e->children[0]->rtype && e->children[0]->rtype->kind == TY_TASK) return NULL;
        if (!sc_coll_method(sr, e)) return NULL;
        h = e->children[0]->child_count > 0 ? sc_expr_home(sr, e->children[0]->children[0], d + 1) : NULL;
        for (int i = 1; i < e->child_count; i++) h = sc_deeper(sr, h, sc_expr_home(sr, e->children[i], d + 1));
        return h;
    case NODE_ARRAY_LIT: case NODE_MAP_LIT: case NODE_MAP_ENTRY:
    case NODE_STMT_LIST: case NODE_EXPR_STMT:
        for (int i = 0; i < e->child_count; i++) h = sc_deeper(sr, h, sc_expr_home(sr, e->children[i], d + 1));
        return h;
    case NODE_IF_STMT:
        for (int i = 1; i < e->child_count; i++) h = sc_deeper(sr, h, sc_expr_home(sr, e->children[i], d + 1));
        return h;
    case NODE_MATCH_STMT:
        for (int i = 1; i < e->child_count; i++) h = sc_deeper(sr, h, sc_expr_home(sr, e->children[i], d + 1));
        return h;
    case NODE_MATCH_ARM:
        return e->child_count > 2 ? sc_expr_home(sr, e->children[2], d + 1) : NULL;
    default:
        return NULL;
    }
}
/* A value that holds a handle: by its type, or (a collection method whose
 * result type the checker leaves open) by where its handles come from. */
static int sc_carries(ScRules *sr, const Node *e) {
    return e && (ty_has_task(sc_type_of(sr, e), 0) || sc_expr_home(sr, e, 0) != NULL);
}
static const char *sc_got(ScRules *sr, const Node *e) {
    const Type *t = sc_type_of(sr, e);
    return ty_has_task(t, 0) ? type_name(t) : "a value holding a task handle";
}

/* ── E4084: the binding a task's handle (or a handle value) flows into ──
 *
 * Up from `x` through the nodes that carry a value on unchanged: an array or
 * map literal element, a collection method's argument (`hs.append(x)`), the
 * tail of an `if` / `mt` branch whose value is used.  The binding reached by
 * a `let` / `mut` initialiser or an assignment is the answer; anything else
 * (a statement, an operand, an ordinary call's argument) is NULL. */
static const Node *sc_sink(ScRules *sr, const Node *x) {
    const Node *cur = x;
    for (int guard = 0; guard < 256; guard++) {
        const Node *p = sc_parent(sr, cur);
        if (!p) return NULL;
        int i = sc_child_index(p, cur);
        switch (p->kind) {
        case NODE_ARRAY_LIT: case NODE_MAP_LIT: cur = p; continue;
        case NODE_MAP_ENTRY: if (i != 1) return NULL; cur = p; continue;
        case NODE_CALL_EXPR: if (i < 1 || !sc_coll_method(sr, p)) return NULL; cur = p; continue;
        case NODE_STMT_LIST: {
            const Node *pp = sc_parent(sr, p);
            if (i != p->child_count - 1 || !pp
                || (pp->kind != NODE_IF_STMT && pp->kind != NODE_MATCH_ARM)) return NULL;
            cur = p; continue;
        }
        case NODE_EXPR_STMT: {
            const Node *pp = sc_parent(sr, p);
            if (!pp || pp->kind != NODE_STMT_LIST) return NULL;
            cur = p; continue;
        }
        case NODE_IF_STMT: if (i < 1) return NULL; cur = p; continue;
        case NODE_MATCH_ARM: if (i != 2) return NULL; cur = p; continue;
        case NODE_MATCH_STMT: if (i < 1) return NULL; cur = p; continue;
        case NODE_BIND_STMT: case NODE_MUT_BIND_STMT:
            return (i >= 1 && i == p->child_count - 1) ? p : NULL;
        case NODE_LOOP_INIT:
            if (i != 1) return NULL;
            return loop_init_declares(p) ? p : sc_binder(sr, p->children[0]);
        case NODE_ASSIGN_STMT:
            if (i != 1 || !p->children[0] || p->children[0]->kind != NODE_IDENT) return NULL;
            return sc_binder(sr, p->children[0]);
        default:
            return NULL;
        }
    }
    return NULL;
}

/* One E4084 obligation: a binding inside the block that holds the handle of
 * at least one fallible task of the block. */
typedef struct { const Node *b; const Node **org; int norg, corg; int bit0; } ScOb;
/* A read event: the call `h()` / `hs.get(i)()` and the obligation it reads. */
typedef struct { const Node *call; int ob; int elem; } ScRead;
/* A transfer event: a handle name used as a value that flows into another
 * obligation's binding (`let g=h`, `hs=hs.append(h)`). */
typedef struct { const Node *id; int from, to; } ScMove;
typedef struct {
    ScRules *sr; const Node *blk;
    ScOb *ob; int nob, cob;
    ScRead *rd; int nrd, crd;
    ScMove *mv; int nmv, cmv;
} ScUnread;

static int sc_grow(Arena *A, void **arr, int *cap, int n, size_t esz) {
    if (n < *cap) return 1;
    int nc = *cap ? *cap * 2 : 8;
    void *na = arena_alloc(A, (size_t)nc * esz);
    if (!na) return 0;
    if (n) memcpy(na, *arr, (size_t)n * esz);
    *arr = na; *cap = nc;
    return 1;
}
static int su_ob_index(ScUnread *u, const Node *b) {
    for (int i = 0; i < u->nob; i++) if (u->ob[i].b == b) return i;
    return -1;
}
static int su_ob_add(ScUnread *u, const Node *b) {
    int i = su_ob_index(u, b);
    if (i >= 0) return i;
    if (!sc_grow(u->sr->cx->env->arena, (void **)&u->ob, &u->cob, u->nob, sizeof(ScOb))) return -1;
    u->ob[u->nob].b = b; u->ob[u->nob].org = NULL; u->ob[u->nob].norg = 0; u->ob[u->nob].corg = 0;
    return u->nob++;
}
static void su_org_add(ScUnread *u, int oi, const Node *task) {
    ScOb *o = &u->ob[oi];
    for (int i = 0; i < o->norg; i++) if (o->org[i] == task) return;
    if (!sc_grow(u->sr->cx->env->arena, (void **)&o->org, &o->corg, o->norg, sizeof(Node *))) return;
    o->org[o->norg++] = task;
}
static int sc_is_fallible_task(const Node *t) {
    return t && t->kind == NODE_SC_TASK_EXPR && t->rtype && t->rtype->kind == TY_TASK
        && t->rtype->elem && t->rtype->elem->kind == TY_ERROR_TYPE;
}
static void sc_e4084(ScRules *sr, const Node *task, const char *why) {
    Ctx *cx = sr->cx;
    if (!sc_first_e4084(sr, task) || !tc_can_emit(cx)) return;
    char msg[640], got[200];
    snprintf(got, sizeof got, "%s", type_name(task->rtype));
    snprintf(msg, sizeof msg,
             "the result of a fallible task ('%s') must be read on every path through "
             "its sc block, and %s; read it with h() on every path, then handle the "
             "error with '!' or 'mt'", got, why);
    diag_emit(DIAG_ERROR, E4084, task->start, task->line, task->col, msg,
              "expected", "a read h() on every path through the block",
              "got", got, (const char *)NULL);
    cx->had_error = 1;
}

/* Collect the block's fallible tasks, their obligations, and the read and
 * transfer events, without entering closures (a closure's body is a
 * function body of its own). */
static void su_collect(ScUnread *u, const Node *n, int d) {
    ScRules *sr = u->sr;
    if (!n || d > 2000 || n->kind == NODE_CLOSURE) return;
    if (n->kind == NODE_SC_TASK_EXPR && sc_is_fallible_task(n)
        && sc_task_block(sr, n, NULL) == u->blk) {
        const Node *b = sc_sink(sr, n);
        if (!b)
            sc_e4084(sr, n, "this task's handle is not bound to a name, so it can never "
                            "be read (start it as let h=sc f(x);)");
        else if (node_contains(u->blk, b)) {
            int oi = su_ob_add(u, b);
            if (oi >= 0) su_org_add(u, oi, n);
        }   /* a binding outside the block is E4083's */
    }
    for (int i = 0; i < n->child_count; i++) su_collect(u, n->children[i], d + 1);
}
static int su_ob_of_ident(ScUnread *u, const Node *id) {
    if (!id || id->kind != NODE_IDENT) return -1;
    int any = 0;
    for (int i = 0; i < u->nob && !any; i++) {
        const Node *bn = u->ob[i].b->children[0];
        if (bn && ident_same(id, u->sr->cx->src, u->sr->cx->src + bn->tok_start, bn->tok_len)) any = 1;
    }
    if (!any) return -1;
    return su_ob_index(u, sc_binder(u->sr, id));
}
/* Transfers can make new obligations (`let g=h`), so they are found to a
 * fixpoint; reads are collected once the set is final. */
static int su_moves(ScUnread *u, const Node *n, int d) {
    int grew = 0;
    if (!n || d > 2000 || n->kind == NODE_CLOSURE) return 0;
    if (n->kind == NODE_IDENT) {
        int from = su_ob_of_ident(u, n);
        if (from >= 0) {
            const Node *to = sc_sink(u->sr, n);
            if (to && to != u->ob[from].b && node_contains(u->blk, to)) {
                int ti = su_ob_index(u, to);
                if (ti < 0) { ti = su_ob_add(u, to); grew = ti >= 0; }
                if (ti >= 0) {
                    for (int k = 0; k < u->ob[from].norg; k++) {
                        int before = u->ob[ti].norg;
                        su_org_add(u, ti, u->ob[from].org[k]);
                        if (u->ob[ti].norg != before) grew = 1;
                    }
                    int seen = 0;
                    for (int k = 0; k < u->nmv; k++) if (u->mv[k].id == n) seen = 1;
                    if (!seen && sc_grow(u->sr->cx->env->arena, (void **)&u->mv, &u->cmv, u->nmv, sizeof(ScMove))) {
                        u->mv[u->nmv].id = n; u->mv[u->nmv].from = from; u->mv[u->nmv].to = ti; u->nmv++;
                    }
                }
            }
        }
    }
    for (int i = 0; i < n->child_count; i++) grew |= su_moves(u, n->children[i], d + 1);
    return grew;
}
static void su_reads(ScUnread *u, const Node *n, int d) {
    if (!n || d > 2000 || n->kind == NODE_CLOSURE) return;
    if (n->kind == NODE_CALL_EXPR && n->child_count >= 1 && n->children[0]
        && n->children[0]->rtype && n->children[0]->rtype->kind == TY_TASK) {
        const Node *base = n->children[0]; int elem = 0;
        while (base && base->kind == NODE_INDEX_EXPR && base->child_count > 0) { base = base->children[0]; elem = 1; }
        /* `mt m.get(k){$ok:h h(); ..}`: the arm binding is an element of
         * the collection its match looks up. */
        const Node *at = n;
        if (base && base->kind == NODE_IDENT) {
            const Node *ab = sc_binder(u->sr, base);
            const Node *ms = ab && ab->kind == NODE_MATCH_ARM ? sc_parent(u->sr, ab) : NULL;
            const Node *scr = ms && ms->kind == NODE_MATCH_STMT && ms->child_count > 0 ? ms->children[0] : NULL;
            if (scr && scr->kind == NODE_INDEX_EXPR) {
                /* The lookup's match reads the element: its $err arm is the
                 * path on which the collection holds nothing for that key, so
                 * the read is credited to the whole match. */
                base = scr;
                while (base && base->kind == NODE_INDEX_EXPR && base->child_count > 0) base = base->children[0];
                elem = 1; at = ms;
            }
        }
        int oi = su_ob_of_ident(u, base);
        for (int pass = 0; oi >= 0 && pass < (at != n ? 2 : 1); pass++)
            if (sc_grow(u->sr->cx->env->arena, (void **)&u->rd, &u->crd, u->nrd, sizeof(ScRead))) {
                u->rd[u->nrd].call = pass ? at : n; u->rd[u->nrd].ob = oi; u->rd[u->nrd].elem = elem; u->nrd++;
            }
    }
    for (int i = 0; i < n->child_count; i++) su_reads(u, n->children[i], d + 1);
}
static int su_mentions(ScUnread *u, const Node *n, int oi, int d) {
    if (!n || d > 2000) return 0;
    if (n->kind == NODE_IDENT && su_ob_of_ident(u, n) == oi) return 1;
    for (int i = 0; i < n->child_count; i++) if (su_mentions(u, n->children[i], oi, d + 1)) return 1;
    return 0;
}
/* Path-analysis client.  A bit per (binding, task) pair -- "task t's handle
 * is held, unread, in binding b": set when t starts, cleared by a read of b;
 * a transfer moves each set pair of b to the target; an assignment that
 * replaces b's value without reading it loses b's open tasks (reported). */
static void su_clear_ob(FpState *st, const ScOb *o) {
    for (int k = 0; k < o->norg; k++) fp_clear(st, o->bit0 + k);
}
static int su_org_bit(const ScOb *o, const Node *task) {
    for (int k = 0; k < o->norg; k++) if (o->org[k] == task) return o->bit0 + k;
    return -1;
}
static void su_enter(void *ud, const Node *n, FpState *st) {
    ScUnread *u = (ScUnread *)ud;
    if (!node_assigns(n) || n->child_count < 2) return;
    int oi = su_ob_of_ident(u, n->children[0]);
    if (oi < 0 || su_mentions(u, n->children[1], oi, 0)) return;
    const ScOb *o = &u->ob[oi];
    for (int k = 0; k < o->norg; k++)
        if (fp_test(st, o->bit0 + k))
            sc_e4084(u->sr, o->org[k], "its handle is replaced by an assignment before it is read");
    su_clear_ob(st, o);
}
static void su_visit(void *ud, const Node *n, FpState *st) {
    ScUnread *u = (ScUnread *)ud;
    if (n->kind == NODE_SC_TASK_EXPR) {
        const Node *b = sc_sink(u->sr, n);
        int oi = b ? su_ob_index(u, b) : -1;
        int bit = oi >= 0 ? su_org_bit(&u->ob[oi], n) : -1;
        if (bit >= 0) fp_set(st, bit);
        return;
    }
    if (n->kind == NODE_CALL_EXPR || n->kind == NODE_MATCH_STMT) {
        for (int i = 0; i < u->nrd; i++) if (u->rd[i].call == n) su_clear_ob(st, &u->ob[u->rd[i].ob]);
        if (n->kind == NODE_CALL_EXPR) return;
    }
    if (n->kind == NODE_IDENT) {
        for (int i = 0; i < u->nmv; i++) {
            if (u->mv[i].id != n) continue;
            const ScOb *f = &u->ob[u->mv[i].from], *t = &u->ob[u->mv[i].to];
            for (int k = 0; k < f->norg; k++) {
                if (!fp_test(st, f->bit0 + k)) continue;
                fp_clear(st, f->bit0 + k);
                int tb = su_org_bit(t, f->org[k]);
                if (tb >= 0) fp_set(st, tb);
            }
        }
        return;
    }
    /* A collection read in a loop's body discharges the collection at the
     * loop's exit: the elements of an array of handles are only reachable
     * through an index, and the analysis cannot relate the trip count of the
     * loop that fills it to that of the loop that reads it.  A direct read
     * `h()` in a body is not credited: the body may run zero times. */
    if (n->kind == NODE_LOOP_STMT) {
        for (int i = 0; i < u->nrd; i++)
            if (u->rd[i].elem && node_contains(n, u->rd[i].call)) su_clear_ob(st, &u->ob[u->rd[i].ob]);
    }
}
static void su_exit(void *ud, const Node *n, const FpState *st, FpExit kind) {
    ScUnread *u = (ScUnread *)ud;
    for (int i = 0; i < u->nob; i++) {
        int any = 0;
        for (int k = 0; k < u->ob[i].norg; k++) any |= fp_test(st, u->ob[i].bit0 + k);
        if (!any) continue;
        char why[200];
        switch (kind) {
        case FP_EXIT_END:
            snprintf(why, sizeof why, "the path that reaches the end of the block (line %d) does not read it",
                     u->blk->line); break;
        case FP_EXIT_RETURN:
            snprintf(why, sizeof why, "the path that leaves by the '<' on line %d does not read it", n->line); break;
        case FP_EXIT_PROPAGATE:
            snprintf(why, sizeof why, "the path that leaves by the '!' propagation on line %d does not read it",
                     n->line); break;
        default:
            snprintf(why, sizeof why, "the path that leaves by the 'br' on line %d does not read it", n->line); break;
        }
        for (int k = 0; k < u->ob[i].norg; k++)
            if (fp_test(st, u->ob[i].bit0 + k)) sc_e4084(u->sr, u->ob[i].org[k], why);
    }
}
static void sc_unread_check(ScRules *sr, const Node *blk) {
    if (!blk || blk->child_count < 1 || !blk->children[0]) return;
    ScUnread u; memset(&u, 0, sizeof u);
    u.sr = sr; u.blk = blk;
    su_collect(&u, blk->children[0], 0);
    if (u.nob == 0) return;
    for (int round = 0; round < 32 && su_moves(&u, blk->children[0], 0); round++) {}
    su_reads(&u, blk->children[0], 0);
    int nbits = 0;
    for (int i = 0; i < u.nob; i++) { u.ob[i].bit0 = nbits; nbits += u.ob[i].norg; }
    if (nbits == 0) return;
    FlowPath fp; fp.nbits = nbits; fp.ud = &u;
    fp.enter = su_enter; fp.visit = su_visit; fp.exit = su_exit;
    (void)fp_run(&fp, sr->cx->env->arena, blk->children[0]);
}

/* The operand of `sc` names a call: a call of a named function or of a
 * function value, a receiver method call (`.get` is a NODE_INDEX_EXPR), or an
 * immediately applied closure.  A variant constructor `$ok(x)` is not. */
static int sc_operand_is_call(ScRules *sr, const Node *e) {
    if (!e) return 0;
    if (e->kind == NODE_INDEX_EXPR)
        return e->tok_len == 1 && sr->cx->src[e->tok_start] == '.';
    if (e->kind != NODE_CALL_EXPR || e->child_count < 1 || !e->children[0]) return 0;
    if (e->children[0]->kind == NODE_TYPE_IDENT) {
        char vb[128]; TOKSTR(vb, sr->cx->src, e->children[0]);
        Decl *vd = tc_lookup(sr->cx->env->names->module_scope, vb, (int)strlen(vb));
        return vd && vd->def_node && vd->def_node->kind == NODE_FUNC_DECL;
    }
    return 1;
}
static const char *sc_operand_got(const Node *e) {
    if (!e) return "nothing";
    switch (e->kind) {
    case NODE_FUNC_REF: return "a function reference";
    case NODE_IDENT: return "a name";
    case NODE_CLOSURE: return "a closure that is not applied";
    case NODE_CALL_EXPR: return "a variant constructor";
    case NODE_INT_LIT: case NODE_FLOAT_LIT: case NODE_STR_LIT: case NODE_BOOL_LIT: return "a literal";
    case NODE_FIELD_EXPR: return "a field read";
    default: return "an expression that is not a call";
    }
}

static const Type *sc_handle_elem(const Node *task) {
    return task->rtype && task->rtype->kind == TY_TASK ? task->rtype->elem : NULL;
}
static void sc_task_rules(ScRules *sr, const Node *task) {
    Ctx *cx = sr->cx;
    const Node *e = task->child_count > 0 ? task->children[0] : NULL;
    if (!sc_operand_is_call(sr, e) && tc_can_emit(cx)) {
        diag_emit(DIAG_ERROR, E4085, task->start, task->line, task->col,
                  "the operand of an sc task must be a call: sc f(x) for a function, "
                  "sc g() for a function value, sc fn():T{..}() for an inline body",
                  "expected", "a call", "got", sc_operand_got(e), (const char *)NULL);
        cx->had_error = 1;
    }
    /* 127.571: the read narrows the task's i64 word back to T, so T has to be
     * known; reading it as something else would be a silent wrong value. */
    else if (!cx->had_error && !sc_result_known(sc_handle_elem(task)) && tc_can_emit(cx)) {
        diag_emit(DIAG_ERROR, E9036, task->start, task->line, task->col,
                  "not yet implemented: the result type of this task's call is not known to the "
                  "checker, so its handle could not be read; put the call in a function of this "
                  "module that declares its return type, and start that function as the task",
                  "expected", "a call whose result type is known",
                  "got", sc_got(sr, task), (const char *)NULL);
        cx->had_error = 1;
    }
    int in_arena = 0;
    const Node *blk = sc_task_block(sr, task, &in_arena);
    if (!blk) {
        if (tc_can_emit(cx)) {
            diag_emit(DIAG_ERROR, E4082, task->start, task->line, task->col,
                      "a task expression sc E must be inside an sc{...} block of its own "
                      "function body; a closure's body is a function body of its own, so a "
                      "task in a closure needs an sc block in that closure",
                      "expected", "sc E inside an sc{...} block",
                      "got", "sc E outside an sc block of this function body", (const char *)NULL);
            cx->had_error = 1;
        }
    } else if (in_arena && tc_can_emit(cx)) {
        diag_emit(DIAG_ERROR, E5003, task->start, task->line, task->col,
                  "a task started inside an {arena} block belongs to an sc block outside it, "
                  "so it could outlive the region; open the sc{...} block inside the {arena} block",
                  "expected", "the task's sc block inside the {arena} block",
                  "got", "an sc block outside the {arena} block", (const char *)NULL);
        cx->had_error = 1;
    }
    /* The call runs on the task: its callee and receiver are evaluated on
     * the starting thread and carried into it. */
    if (e && e->kind == NODE_CALL_EXPR && e->child_count > 0 && e->children[0]) {
        const Node *cal = e->children[0];
        if (cal->rtype && cal->rtype->kind == TY_TASK)
            sc_e4083(sr, cal, "it is read by the call of another task (read it first, "
                              "let a=h(); then sc next(a))", type_name(cal->rtype));
        else if (cal->kind == NODE_FIELD_EXPR && cal->child_count > 0
                 && sc_carries(sr, cal->children[0]))
            sc_e4083(sr, cal->children[0], "it is carried into another task as the receiver of its call",
                     sc_got(sr, cal->children[0]));
    }
}

typedef struct { const Node *closure; int at_module; } ScWhere;
static void sc_walk(ScRules *sr, const Node *n, ScWhere w, int d);
static void sc_walk_kids(ScRules *sr, const Node *n, int from, ScWhere w, int d) {
    for (int i = from; i < n->child_count; i++) sc_walk(sr, n->children[i], w, d + 1);
}
static void sc_fn_types(ScRules *sr, const Node *fn, int closure) {
    for (int i = 0; i < fn->child_count; i++) {
        const Node *c = fn->children[i];
        if (!c) continue;
        if (c->kind == NODE_PARAM && c->child_count > 1)
            sc_type_pos(sr, c->children[1], closure ? "a closure parameter" : "a function parameter", 0, 0);
        else if (c->kind == NODE_RETURN_SPEC)
            sc_type_pos(sr, c, closure ? "a closure's return type" : "a function's return type", 0, 0);
    }
}
static void sc_walk(ScRules *sr, const Node *n, ScWhere w, int d) {
    Ctx *cx = sr->cx;
    if (!n || d > 2000) return;
    switch (n->kind) {
    case NODE_FUNC_DECL: {
        sc_fn_types(sr, n, 0);
        ScWhere iw = { NULL, 0 };
        for (int i = 0; i < n->child_count; i++)
            if (n->children[i] && n->children[i]->kind == NODE_STMT_LIST) sc_walk(sr, n->children[i], iw, d + 1);
        return;
    }
    case NODE_CLOSURE: {
        sc_fn_types(sr, n, 1);
        ScWhere iw = { n, 0 };
        for (int i = 0; i < n->child_count; i++)
            if (n->children[i] && n->children[i]->kind == NODE_STMT_LIST) sc_walk(sr, n->children[i], iw, d + 1);
        return;
    }
    case NODE_TYPE_DECL:
        for (int i = 1; i < n->child_count; i++) {
            const Node *c = n->children[i];
            if (!c) continue;
            if (c->kind == NODE_FIELD && c->child_count > 0)
                sc_type_pos(sr, c->children[0], "a record field", 0, 0);
            else if (c->kind == NODE_STMT_LIST)
                for (int j = 0; j < c->child_count; j++)
                    if (c->children[j] && c->children[j]->kind == NODE_FIELD && c->children[j]->child_count > 0)
                        sc_type_pos(sr, c->children[j]->children[0], "a record field", 0, 0);
        }
        return;
    case NODE_CONST_DECL:
        for (int i = 1; i < n->child_count; i++) {
            const Node *c = n->children[i];
            if (c && (fp_is_type_node(c))) sc_type_pos(sr, c, "a module constant", 0, 0);
            else sc_walk(sr, c, w, d + 1);
        }
        return;
    case NODE_BIND_STMT: case NODE_MUT_BIND_STMT:
        if (n->child_count > 2 && n->children[1])
            sc_type_pos(sr, n->children[1], "a module-level binding", !w.at_module, 0);
        if (n->child_count > 1) sc_walk(sr, n->children[n->child_count - 1], w, d + 1);
        return;
    case NODE_CAST_EXPR:
        if (n->child_count > 1) sc_type_pos(sr, n->children[1], "the target of an 'as' cast", 0, 0);
        if (n->child_count > 0) sc_walk(sr, n->children[0], w, d + 1);
        return;
    case NODE_ARRAY_LIT: case NODE_MAP_LIT:
        if (map_lit_typed_empty(n)) { sc_typed_empty(sr, n, 0); return; }
        if (n->kind == NODE_MAP_LIT)
            for (int i = 0; i < n->child_count; i++) {
                const Node *en = n->children[i];
                if (en && en->kind == NODE_MAP_ENTRY && en->child_count > 0
                    && sc_carries(sr, en->children[0]))
                    sc_e4083(sr, en->children[0], "it is used as a map key",
                             sc_got(sr, en->children[0]));
            }
        sc_walk_kids(sr, n, 0, w, d);
        return;
    case NODE_SC_TYPE:
        return;                 /* a bare type as a value: E4033 where judged */
    case NODE_PARAM: case NODE_RETURN_SPEC: case NODE_FUNC_REF:
        return;
    case NODE_SCOPE_STMT:
        sc_unread_check(sr, n);
        sc_walk_kids(sr, n, 0, w, d);
        return;
    case NODE_SC_TASK_EXPR:
        sc_task_rules(sr, n);
        sc_walk_kids(sr, n, 0, w, d);
        return;
    case NODE_CALL_EXPR: {
        int coll = sc_coll_method(sr, n);
        for (int i = 1; i < n->child_count && !coll; i++) {
            const Node *a = n->children[i];
            if (a && sc_carries(sr, a)) {
                const Node *p = sc_parent(sr, n);
                sc_e4083(sr, a, p && p->kind == NODE_SC_TASK_EXPR
                                ? "it is passed as an argument to a task's call"
                                : "it is passed as an argument to a call", sc_got(sr, a));
            }
        }
        sc_walk_kids(sr, n, 0, w, d);
        return;
    }
    case NODE_RETURN_STMT:
        for (int i = 0; i < n->child_count; i++)
            if (sc_carries(sr, n->children[i]))
                sc_e4083(sr, n->children[i], "it is returned with '<'", sc_got(sr, n->children[i]));
        sc_walk_kids(sr, n, 0, w, d);
        return;
    case NODE_ASSIGN_STMT: case NODE_LOOP_INIT:
        if (node_assigns(n) && n->child_count > 1 && n->children[0]
            && n->children[0]->kind == NODE_IDENT) {
            const Node *home = sc_expr_home(sr, n->children[1], 0);
            if (home) {
                const Node *b = sc_binder(sr, n->children[0]);
                if (home && b && !node_contains(home, b)) {
                    char route[256], nm[96]; TOKSTR(nm, cx->src, n->children[0]);
                    snprintf(route, sizeof route,
                             "it is assigned to '%s', which is declared outside the sc block "
                             "that started the task", nm);
                    sc_e4083(sr, n->children[1], route, sc_got(sr, n->children[1]));
                }
            }
        }
        if (n->child_count > 1) sc_walk(sr, n->children[1], w, d + 1);
        return;
    case NODE_FIELD_EXPR:
        if (n->child_count > 0) sc_walk(sr, n->children[0], w, d + 1);
        return;
    case NODE_MATCH_ARM:
        sc_walk_kids(sr, n, 2, w, d);
        return;
    case NODE_MATCH_STMT: case NODE_IF_STMT:
        /* A handle is no scrutinee and no condition (semantics.md 7.1.4):
         * E4031, as for an operand. */
        if (n->child_count > 0 && n->children[0])
            /* sc_infer, not the memo: a lookup's rtype keeps the union's
             * slot (127.244), and matching the union is the right reading. */
            (void)handle_value_use(cx, n->children[0], sc_infer(sr, n->children[0]),
                                   n->kind == NODE_MATCH_STMT ? "an 'mt' match"
                                                              : "the condition of an 'if'");
        sc_walk_kids(sr, n, 0, w, d);
        return;
    case NODE_LOOP_STMT: {
        const Node *cond = n->child_count >= 4 ? n->children[1]
                         : n->child_count >= 2 ? n->children[0] : NULL;
        if (cond && cond->kind != NODE_LOOP_INIT)
            (void)handle_value_use(cx, cond, sc_infer(sr, cond), "the condition of an 'lp'");
        sc_walk_kids(sr, n, 0, w, d);
        return;
    }
    case NODE_IDENT:
        if (w.closure) {
            const Node *b = sc_binder(sr, n);
            if (b && !node_contains(w.closure, b) && ty_has_task(sc_type_of(sr, n), 0))
                sc_e4083(sr, n, "it is captured by a closure", sc_got(sr, n));
        }
        return;
    default:
        if (fp_is_type_node(n)) { sc_type_pos(sr, n, "this position", 0, 0); return; }
        sc_walk_kids(sr, n, 0, w, d);
        return;
    }
}

static int sc_has_forms(const Node *n, int d) {
    if (!n || d > 4000) return 0;
    if (n->kind == NODE_SC_TASK_EXPR || n->kind == NODE_SC_TYPE) return 1;
    for (int i = 0; i < n->child_count; i++) if (sc_has_forms(n->children[i], d + 1)) return 1;
    return 0;
}
static int sc_rules_init(ScRules *sr, Ctx *cx, const Node *root) {
    memset(sr, 0, sizeof *sr);
    sr->cx = cx; sr->root = root;
    int nn = sc_count(root, 0);
    unsigned cap = 16;
    while (cap < (unsigned)nn * 2u + 16u && cap < (1u << 30)) cap <<= 1;
    sr->par.k = (const Node **)arena_alloc(cx->env->arena, (size_t)cap * sizeof(Node *));
    sr->par.v = (const Node **)arena_alloc(cx->env->arena, (size_t)cap * sizeof(Node *));
    if (!sr->par.k || !sr->par.v) return 0;
    memset((void *)sr->par.k, 0, (size_t)cap * sizeof(Node *));
    sr->par.cap = cap;
    sc_par_fill(&sr->par, root, 0);
    return 1;
}
static void sc_rules(Ctx *cx, const Node *root) {
    ScRules sr;
    if (!sc_rules_init(&sr, cx, root)) return;
    ScWhere w = { NULL, 1 };
    for (int i = 0; i < root->child_count; i++) {
        const Node *c = root->children[i];
        if (c && c->kind == NODE_MODULE) { sc_walk_kids(&sr, c, 0, w, 0); continue; }
        sc_walk(&sr, c, w, 0);
    }
}

/* ── 127.572: is `sc X()` legal where `spawn X` stands? ─────────────────────
 *
 * The `fix` of E2038 must be right wherever it is offered, and the rules above
 * judge a task expression more strictly than anything judged a spawn, whose
 * handle was a plain i64.  So it is offered only where
 *   - the task's result type is known (E9036) and not fallible (E4084);
 *   - it is a statement of its own or the initialiser of an un-annotated,
 *     immutable `let` (E4031, E4083);
 *   - the innermost `sc` block is its own function body's, with no {arena}
 *     block between (E4082, E5003);
 *   - each use of that `let` can read a handle: the call `h()`, or the operand
 *     of a withdrawn `task.*` call, whose own E2038 says to write `h()`; not in
 *     a closure or as the call of another task (E4083).
 * Everywhere else E2038 stands without a fix. */

/* Does calling X on a task give a result that is known and cannot fail?  The
 * question is put to the inference of the rewrite itself, `sc X()`. */
static Node *sx_node(Arena *A, NodeKind k, const Node *at, int kids) {
    Node *n = (Node *)arena_alloc(A, sizeof(Node));
    if (!n) return NULL;
    memset(n, 0, sizeof *n);
    n->kind = k; n->start = at->start; n->line = at->line; n->col = at->col;
    n->tok_start = at->tok_start; n->tok_len = at->tok_len;
    if (kids > 0) {
        n->children = (Node **)arena_alloc(A, (size_t)kids * sizeof(Node *));
        if (!n->children) return NULL;
        n->child_count = n->child_cap = kids;
    }
    return n;
}
static int spawn_result_ok(Ctx *cx, const Node *x) {
    Arena *A = cx->env->arena;
    Node *cal = (Node *)x;
    if (x->kind == NODE_FUNC_REF) {
        cal = sx_node(A, NODE_IDENT, x, 0);
        if (cal && x->child_count > 0) {                       /* &alias.f */
            Node *fe = sx_node(A, NODE_FIELD_EXPR, x, 2);
            if (fe) { fe->children[0] = cal; fe->children[1] = x->children[0]; }
            cal = fe;
        }
    }
    Node *call = cal ? sx_node(A, NODE_CALL_EXPR, x, 1) : NULL;
    Node *task = call ? sx_node(A, NODE_SC_TASK_EXPR, x, 1) : NULL;
    if (!task) return 0;
    call->children[0] = cal; task->children[0] = call;
    int herr = cx->had_error, fec = cx->fn_error_count, rc = cx->reported_count;
    int sup = diag_suppressed();
    struct Type *xr = x->rtype;
    diag_suppress(1);
    const Type *t = infer(cx, task);
    diag_suppress(sup);
    ((Node *)x)->rtype = xr;
    cx->had_error = herr; cx->fn_error_count = fec; cx->reported_count = rc;
    const Type *r = t && t->kind == TY_TASK ? t->elem : NULL;
    return r && r->kind != TY_ERROR_TYPE && sc_result_known(r);
}
/* Every use of the `let` `b` under `n` can read a task handle. */
static int spawn_uses_ok(ScRules *sr, const Node *b, const Node *n, int d) {
    if (!n) return 1;
    if (d > 2000) return 0;
    if (n->kind == NODE_IDENT && n != b->children[0]
        && ident_same(n, sr->cx->src, sr->cx->src + b->children[0]->tok_start, b->children[0]->tok_len)
        && sc_binder(sr, n) == b) {
        const Node *p = sc_parent(sr, n), *pp = sc_parent(sr, p);
        if (!p || p->kind != NODE_CALL_EXPR || sc_fn_root(sr, n) != sc_fn_root(sr, b)) return 0;
        if (p->children[0] == n ? p->child_count != 1 || (pp && pp->kind == NODE_SC_TASK_EXPR)
                                : !is_withdrawn_call(sr->cx, p)) return 0;
    }
    for (int i = 0; i < n->child_count; i++)
        if (!spawn_uses_ok(sr, b, n->children[i], d + 1)) return 0;
    return 1;
}
static int spawn_fix_legal(Ctx *cx, const Node *sp, const Node *x) {
    ScRules sr;
    if (!spawn_result_ok(cx, x) || !sc_rules_init(&sr, cx, cx->root)) return 0;
    int in_arena = 0;
    const Node *blk = sc_task_block(&sr, sp, &in_arena), *p = sc_parent(&sr, sp);
    if (!blk || in_arena || !p) return 0;
    /* `&w` names the function even where a local `w` hides it from `w()`. */
    if (x->kind == NODE_FUNC_REF
        && tk_binder_at(cx->root, cx->src, x, cx->src + x->tok_start, x->tok_len, NULL)) return 0;
    if (p->kind == NODE_BIND_STMT)
        return p->child_count == 2 && p->children[1] == sp && p->children[0]
            && spawn_uses_ok(&sr, p, blk, 0);
    if (p->kind != NODE_EXPR_STMT) return 0;
    /* A statement whose value nothing takes: not the tail of an `if` or `mt`
     * that stands as a value. */
    for (p = sc_parent(&sr, p); p && p != blk; p = sc_parent(&sr, p))
        if (p->kind != NODE_STMT_LIST && p->kind != NODE_EXPR_STMT
            && p->kind != NODE_IF_STMT && p->kind != NODE_LOOP_STMT) return 0;
    return p == blk;
}

/* 127.571: see types.h. */
int sc_uses_pool(const Node *n) {
    if (!n) return 0;
    if (n->kind == NODE_SC_TASK_EXPR) return 1;
    for (int i = 0; i < n->child_count; i++) if (sc_uses_pool(n->children[i])) return 1;
    return 0;
}

/* 127.731: what the checker knows and infer() left untyped, for the emitter.
 *
 * infer() leaves some values unknown on purpose -- another module's records
 * and the arrays and maps of them, an un-annotated array local -- since a type
 * there would make its rules judge more programs.  judged() knows most of them
 * and refuses by it, but the emitter reads rtype alone and guessed the rest:
 * an imported array's `+` added two addresses, a map's `.get` trapped as an
 * array's, a str out of an array of arrays was printed as its address.  Run
 * after every rule has been applied, so no rule sees these types. */
static int is_element(Ctx *cx, const Node *n, int depth) {   /* 127.773 */
    if (!n || depth > 8) return 0;
    if (n->kind == NODE_INDEX_EXPR && n->child_count > 0) {
        const Type *b = nominal_of(cx, n->children[0],
                                   n->children[0] ? n->children[0]->rtype : NULL, 0);
        return b && b->kind == TY_ARRAY && b->elem && kind_is_scalar(b->elem->kind);
    }
    if (n->kind == NODE_IDENT) {
        const Node *b = fnval_binding(cx, n);
        return b && b->kind == NODE_BIND_STMT && b->child_count == 2
            && is_element(cx, b->children[1], depth + 1);
    }
    if (n->kind != NODE_IF_STMT || n->child_count < 3) return 0;
    for (int i = 1; i < 3; i++) {
        const Node *br = n->children[i];
        if (!is_element(cx, br && br->kind == NODE_IF_STMT ? br : if_branch_tail_expr(br),
                        depth + 1)) return 0;
    }
    return 1;
}
/* 127.765: `let w=lib.ar().get(0);w+w` left infer() both sides unknown, so it
 * stopped at codegen (E9002), or, with an integer beside it, added to the
 * address.  By now the declarations have said what the operands are. */
static void settled_operands(Ctx *cx, const Node *n) {
    const Type *l = n->children[0]->rtype, *r = n->children[1]->rtype;
    if (!n->rtype || n->rtype->kind != TY_UNKNOWN || !l || !r) return;
    /* a bool, like an integer, is not settled on the node */
    const Type *jl = l->kind == TY_UNKNOWN ? nominal_of(cx, n->children[0], l, 0) : NULL;
    const Type *jr = r->kind == TY_UNKNOWN ? nominal_of(cx, n->children[1], r, 0) : NULL;
    if (jl) l = jl;
    if (jr) r = jr;
    switch (n->op) {
    case TK_LT: case TK_GT: case TK_LE: case TK_GE: case TK_EQ: case TK_NE: return;
    default: break;
    }
    if (!no_operand(n->op, l, r) && !no_operand(n->op, r, l)) return;
    /* `crc&1==1` is `crc&(1==1)`: accepted where infer() did not know crc */
    if ((n->op == TK_AMP || n->op == TK_PIPE || n->op == TK_CARET)
        && (l->kind == TY_BOOL ? is_integer(r) : r->kind == TY_BOOL && is_integer(l))) return;
    if (n->op == TK_PLUS && l->kind == TY_STR && r->kind == TY_STR) { str_plus_str(cx, n); return; }
    const int ints = n->op == TK_AMP || n->op == TK_PIPE || n->op == TK_CARET
                  || n->op == TK_SHL || n->op == TK_SHR;
    if (n->op == TK_AND || n->op == TK_OR)
        emit_mm(cx, n, mk_type(cx->env->arena, TY_BOOL), (Type *)(no_operand(n->op, l, r) ? l : r), NULL);
    else operand_kind_mm(cx, n, l, r, ints ? "integer" : "numeric");
}
/* The type a stored value has, for begun_scalar: the settled one, the declared
 * one of an integer (settling leaves those unsaid), or the f64 of `(a+a)*b`. */
static const Type *stored_type(Ctx *cx, const Node *v, int depth) {
    if (!v || depth > 32) return NULL;
    if (v->rtype && v->rtype->kind != TY_UNKNOWN) return v->rtype;
    if (v->kind != NODE_BINARY_EXPR) return nominal_of(cx, v, v->rtype, 0);
    if (v->op != TK_PLUS && v->op != TK_MINUS && v->op != TK_STAR && v->op != TK_SLASH) return NULL;
    for (int i = 0; i < v->child_count; i++) {
        const Type *t = stored_type(cx, v->children[i], depth + 1);
        if (t && (t->kind == TY_F64 || t->kind == TY_F32)) return t;
    }
    return NULL;
}
static void settle_types(Ctx *cx, Node *n) {
    if (!n) return;
    /* asked before the value is settled: a lookup then says only what it holds */
    int begun = node_assigns(n) && n->child_count == 2 && n->children[0] && n->children[1]
        && n->children[0]->kind == NODE_IDENT;
    const Type *un = begun ? n->children[1]->rtype : NULL;
    if (begun && !(un && un->kind == TY_ERROR_TYPE)) un = held_union(cx, n->children[1]);
    /* a `mut.0` may hold any union but one of an f64, whose value was read as
     * its bits; begun with a bool or an f64 it holds a union of those */
    if (begun && (un || is_map_lookup(cx, n->children[1], 0))) {
        const Node *b = fnval_binding(cx, n->children[0]);
        const Node *v = b && b->child_count == 2 ? b->children[1] : NULL;
        const Type *el = un && un->elem ? un->elem : nominal_of(cx, n->children[1], NULL, 0);
        begun = v && (v->kind == NODE_BOOL_LIT || v->kind == NODE_FLOAT_LIT
                      || (el && el->kind == TY_F64));
    }
    /* the children that are names, not values */
    int from = 0, to = n->child_count;
    switch (n->kind) {
    case NODE_FIELD_EXPR: to = to > 1 ? 1 : to; break;
    case NODE_CALL_EXPR:
        from = to > 0 && n->children[0] && n->children[0]->kind == NODE_IDENT; break;
    case NODE_BIND_STMT: case NODE_MUT_BIND_STMT: from = 1; break;
    case NODE_LOOP_INIT: from = loop_init_declares(n); break;
    case NODE_FIELD_INIT: from = to > 1; break;
    case NODE_MATCH_ARM: from = 2; break;
    case NODE_PARAM: case NODE_FUNC_REF: case NODE_TYPE_DECL: case NODE_IMPORT: return;
    default: break;
    }
    for (int i = from; i < to; i++) settle_types(cx, n->children[i]);
    if (n->kind == NODE_MATCH_STMT && n->child_count > 0)
        n->found = is_element(cx, n->children[0], 0);
    if (n->kind == NODE_BINARY_EXPR && n->child_count > 1) settled_operands(cx, n);
    /* 127.759 again, now that `r=p.get(1)` over a split, or another module's
     * array, has a type */
    if (begun) {
        const Type *jr = un && un->elem ? un->elem : stored_type(cx, n->children[1], 0);
        const Type *want = jr && jr->kind != TY_UNKNOWN ? begun_scalar(cx, n->children[0], jr, NULL) : NULL;
        if (want) emit_mm(cx, n, want, jr, NULL);
    }
    switch (n->kind) {
    case NODE_IDENT: case NODE_CALL_EXPR: case NODE_INDEX_EXPR: case NODE_FIELD_EXPR:
    case NODE_ARRAY_LIT: case NODE_MAP_LIT: case NODE_BINARY_EXPR: case NODE_IF_STMT:
    case NODE_MATCH_STMT: case NODE_PROPAGATE_EXPR: break;
    default: return;
    }
    if (!shape_unknown(n->rtype, 0)) return;
    const Type *t = nominal_of(cx, n, n->rtype, 0);
    /* What a value is, not how a number is held: a `u64` from `y.len` made
     * `mt f(){$ok:y y.len;$err:e 0-1}` print -1 as 18446744073709551615.
     * An f64 is another matter: unnamed, its bits were read as an integer
     * (127.767). */
    if (t && (t->kind == TY_STR || t->kind == TY_ARRAY || t->kind == TY_MAP
              || t->kind == TY_STRUCT || t->kind == TY_F64) && (!shape_unknown(t, 0) || names_a_type(t, 0)))
        n->rtype = (Type *)t;
}

int type_check(const Node *ast, const char *src,
               NameEnv *names, Arena *arena, TypeEnv *out) {
    if (!ast||!src||!names||!arena||!out) return -1;
    out->names=names; out->arena=arena; out->arena_depth=0;
    Ctx cx; cx.env=out; cx.src=src; cx.fn_ret=NULL; cx.had_error=0; cx.fn_node=NULL;
    cx.scope_depth=0; cx.bind_count=0; cx.fn_error_count=0; cx.bind_infer_depth=0;
    cx.reported_count=0;
    cx.armb_count=0; cx.mt_discard=NULL; cx.resolving_n=0;   /* 138.13 */
    cx.if_discard=NULL; cx.valued_block=NULL;               /* 127.252 (2) */
    cx.held=NULL;                                           /* 127.725 */
    cx.bmemo=(struct BindMemo *)arena_alloc(out->arena,(int)sizeof *cx.bmemo);   /* 127.786 */
    if (cx.bmemo) memset(cx.bmemo,0,sizeof *cx.bmemo);
    cx.interp_host=NULL;                                    /* 127.476 */
    cx.nominal=0; cx.nominal_scan=0; cx.nominal_steps=0; cx.settling=0;
    cx.nom_store=NULL; cx.nom_store_n=cx.nom_store_cap=0;                                           /* 127.714 */
    cx.root=ast;
    cx.has_sc=sc_has_forms(ast,0);                          /* 127.570 */
    for (int i=0;i<ast->child_count;i++) withdrawn_import(&cx,ast->children[i]);
    for (int i=0;i<ast->child_count;i++) infer(&cx,ast->children[i]);
    if (cx.has_sc) { cx.fn_error_count=0; sc_rules(&cx,ast); }   /* 127.570 */
    cx.settling = 1; cx.nom_store_n = 0;
    if (!cx.had_error)                                           /* 127.731 */
        for (int i=0;i<ast->child_count;i++) {
            Node *d = ast->children[i];
            if (!d || d->kind != NODE_FUNC_DECL) continue;
            cx.fn_node = d; cx.fn_error_count = 0;
            settle_types(&cx, d);
            cx.fn_node = NULL;
        }
    return cx.had_error?-1:0;
}
