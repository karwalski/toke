#ifndef TK_TYPES_H
#define TK_TYPES_H

/*
 * types.h — Type checker for the toke reference compiler.
 *
 * Enforces all 10 Profile-1 type rules from spec Section 13.6.
 * All allocation is through the supplied Arena; no malloc/free.
 *
 * Story: 1.2.5  Branch: feature/compiler-type-checker
 */

#include "names.h"

/* ── Error codes ─────────────────────────────────────────────────────── */

#define E3020 3020  /* ! applied to non-error-union value                */
#define E4010 4010  /* non-exhaustive match                              */
#define E4011 4011  /* match arms have inconsistent types                */
#define E4025 4025  /* struct has no field with that name                */
#define E4027 4027  /* module has no exported member with that name      */
#define E4031 4031  /* type mismatch / implicit coercion                 */
#define E4032 4032  /* cannot interpolate a composite value into a string */
#define E4033 4033  /* member access on a type name rather than a value   */
#define E4034 4034  /* field access on a layout the compiler cannot establish */
#define E4035 4035  /* map has no property with that name                 */
#define E4036 4036  /* receiver has no method with that name             */
#define E4026 4026  /* wrong argument count in function call             */
#define E5001 5001  /* value escapes arena scope                         */
#define E5002 5002  /* unreachable code after return                     */
#define W1001 1001  /* lossy cast warning (e.g. f64->i64)               */

/* ── TypeKind, Type, TypeEnv ─────────────────────────────────────────── */
typedef enum {
    TY_VOID,
    TY_BOOL,
    TY_I64,
    TY_U64,
    TY_F64,
    TY_STR,
    TY_I8,           /* narrow signed 8-bit integer                       */
    TY_I16,          /* narrow signed 16-bit integer                      */
    TY_I32,          /* narrow signed 32-bit integer                      */
    TY_U8,           /* narrow unsigned 8-bit integer (Byte alias)        */
    TY_U16,          /* narrow unsigned 16-bit integer                    */
    TY_U32,          /* narrow unsigned 32-bit integer                    */
    TY_F32,          /* 32-bit float                                      */
    TY_STRUCT,       /* user-defined struct                               */
    TY_ARRAY,        /* [T] — element type in ->elem                      */
    TY_FUNC,         /* function type — return type in ->elem             */
    TY_ERROR_TYPE,   /* T!Err error union — carries result type in ->elem */
    TY_PTR,          /* raw pointer *T — FFI only */
    TY_MAP,          /* [K:V] — key type in ->elem, value type via ->field_types[0] */
    TY_UNKNOWN,      /* sentinel: sub-expression already emitted an error */
    /* 127.570 (ADR-0017 D4.1): a task handle `sc():T`, the type of `sc E`;
     * the task's result type T in ->elem (an error union for a fallible
     * task).  Appended, never inserted: no Type is serialised by number, but
     * keep the earlier kinds where they are. */
    TY_TASK,
} TypeKind;

#define E4040 4040  /* map key type mismatch                          */
#define E4041 4041  /* map value type mismatch                        */
#define E4042 4042  /* method on non-collection type                  */
#define E4043 4043  /* inconsistent types in map literal              */
/* E4050-E4052 removed: spawn/await removed per D4=B */
#define E4060 4060  /* FFI type mismatch                              */
#define E4070 4070  /* assignment to immutable binding                 */
#define E4071 4071  /* function body ends in a value expression with no '<' */
#define E4072 4072  /* ambiguous variant constructor: several sum types declare it */
#define E4073 4073  /* nested interpolation the interpolation lowering cannot delimit */
#define E4074 4074  /* a comparison stands as a statement: its result is discarded */
#define E4076 4076  /* `!` re-raises an error into an error type that cannot hold it */
#define E4077 4077  /* struct literal leaves out a declared field */
#define E4078 4078  /* struct literal gives a field more than once */
#define E4079 4079  /* `as str` cast of a composite (record / array / map) */
#define E4080 4080  /* match on a record value names variants: a record has none */
#define E4081 4081  /* RETIRED (127.572, ADR-0017 D4.6): never emitted, never reused.  It was: task.spawn / spawn operand is not a function value taking no parameters */
/* 127.570 (ADR-0017 D4.4): the `sc` task rules.  No `fix` on any of them. */
#define E4082 4082  /* task expression `sc E` outside an sc block of its own function body */
#define E4083 4083  /* a task handle escapes the sc block that started its task */
#define E4084 4084  /* a fallible task's result is not read on every path through its block */
#define E4085 4085  /* the operand of an `sc` task is not a call */
#define E4086 4086  /* a function with a declared result can reach its end without returning */
#define E5003 5003  /* a task in an {arena} block belongs to an sc block outside it */
#define E9036 9036  /* construct the language specifies is not yet implemented by this compiler (127.569) */

typedef struct Type {
    TypeKind      kind;
    const char   *name;         /* struct name, or NULL for scalars      */
    struct Type  *elem;         /* array element / func return / err result */
    int           field_count;
    const char  **field_names;
    struct Type **field_types;
    /* 127.244: set only on the error union `V!$err` the checker gives a map
     * `.get(k)`.  The lookup reports a miss on the runtime's error slot
     * (127.30) and is judged as a `T!E` like a user one; slot_lower is the
     * value type V the node had before, which infer() stores as the node's
     * rtype, so the emitter lowers every accepted program as it did.  (A
     * std `T!E` call -- str.toint, json.* -- is meant to take the same
     * shape; 127.244 measured that as too breaking to land unmigrated.) */
    struct Type  *slot_lower;
} Type;

typedef struct TypeEnv {
    NameEnv      *names;
    Arena        *arena;
    int           arena_depth;  /* incremented on NODE_ARENA_STMT entry  */
} TypeEnv;

/*
 * type_check — walk the AST rooted at ast and enforce the 10 Profile-1
 * type rules.  Diagnostics are emitted via diag_emit().
 *
 * Returns 0 if no type errors were found, -1 otherwise.
 * out->arena_depth is always left at 0 on return.
 */
/* 127.226: a typed-empty literal — `@($t)` or `@($k:$v)` / `@($k:@($t))`. */
int map_lit_typed_empty(const Node *n);
/* 124.0c: 1 when `t` is a function VALUE's type with a known signature —
 * parameter types in field_types[0..field_count), return type in elem.
 * The emitter keys indirect calls and closure reference counting on it. */
int tk_type_is_fnval(const Type *t);
/* 131.59: strict structural identity -- TY_UNKNOWN at any depth is never
 * identical to anything (unlike the checker's lenient types_equal).  The
 * linter's single-use-let fix inlines only when this holds. */
int tk_type_identical(const Type *a, const Type *b);
int type_check(const Node *ast, const char *src,
               NameEnv *names, Arena *arena, TypeEnv *out);

/*
 * sc_uses_pool (127.571) -- 1 when the program starts a task (`sc E`): it needs the pool's C file and -lpthread linked, which
 * no import asks for (ADR-0017 D6; stdlib_deps_need_sc).
 */
int sc_uses_pool(const Node *ast);

/*
 * tk_name_bound_at (127.214) — 1 when `name`, used at `use` inside `root`
 * (or at `anchor` when `use` is a sub-parse node outside it), is bound
 * lexically by a parameter, an enclosing block's earlier `let`/`mut`, an
 * enclosing `lp` variable or an `mt` arm binding.  The type
 * checker and the emitter both ask it whether `x.m(...)` with `x` spelled
 * like an import alias is a receiver call on a value.
 */
int tk_name_bound_at(const Node *root, const char *src, const Node *use,
                     const char *name, int nlen, const Node *anchor);
/* The parameter, `let`/`mut`, `lp` init or `mt` arm that binds it, or NULL. */
const Node *tk_binder_of(const Node *root, const char *src, const Node *use,
                         const char *name, int nlen, const Node *anchor);

#endif /* TK_TYPES_H */
