#ifndef TK_PARSER_H
#define TK_PARSER_H

/*
 * parser.h — AST node types, Token/TokenKind definitions, and parse() entry
 * point for the toke reference compiler.
 *
 * TokenKind and Token definitions migrated to lexer.h (story 1.2.1 complete).
 * This file includes lexer.h and adds a TK_SEMICOLON alias for TK_SEMI.
 *
 * Story: 1.2.2  Branch: feature/compiler-parser
 */

#include "arena.h"
#include "diag.h"
#include "lexer.h"  /* TokenKind, Token, lex() — single authoritative definition */
#include "tkc_limits.h"

/* TK_SEMICOLON alias for readability in parser code */
#define TK_SEMICOLON TK_SEMI

/* ────────────────────────────────────────────────────────────────────────── */
/* AST node kinds                                                             */
/* ────────────────────────────────────────────────────────────────────────── */

typedef enum {
    NODE_PROGRAM,
    NODE_MODULE,
    NODE_IMPORT,
    NODE_FUNC_DECL,
    NODE_TYPE_DECL,
    NODE_CONST_DECL,
    NODE_PARAM,
    NODE_FIELD,
    NODE_STMT_LIST,
    NODE_BIND_STMT,
    NODE_MUT_BIND_STMT,
    NODE_ASSIGN_STMT,
    NODE_RETURN_STMT,
    NODE_IF_STMT,
    NODE_LOOP_STMT,
    NODE_BREAK_STMT,
    NODE_ARENA_STMT,
    NODE_MATCH_STMT,
    NODE_EXPR_STMT,
    NODE_BINARY_EXPR,
    NODE_UNARY_EXPR,
    NODE_CALL_EXPR,
    NODE_CAST_EXPR,
    NODE_PROPAGATE_EXPR,
    NODE_INDEX_EXPR,
    NODE_FIELD_EXPR,
    NODE_IDENT,
    NODE_TYPE_IDENT,
    NODE_INT_LIT,
    NODE_FLOAT_LIT,
    NODE_STR_LIT,
    NODE_BOOL_LIT,
    NODE_ARRAY_LIT,
    NODE_STRUCT_LIT,
    NODE_FIELD_INIT,
    NODE_TYPE_EXPR,
    NODE_ARRAY_TYPE,
    NODE_FUNC_TYPE,
    NODE_PTR_TYPE,
    NODE_MATCH_ARM,
    NODE_RETURN_SPEC,
    NODE_MODULE_PATH,
    NODE_LOOP_INIT,
    NODE_MAP_TYPE,
    NODE_MAP_LIT,
    NODE_MAP_ENTRY,
    NODE_FUNC_REF,
    NODE_CLOSURE,         /* closure expression: params + body (story 76.1.9a) */
    NODE_SCOPE_STMT,      /* sc { ... } structured concurrency block (story 76.1.1b) */
    NODE_SPAWN_EXPR,      /* spawn expr inside sc block (story 76.1.1b); since
                           * 127.569 only `spawn &f` / `spawn g` / `spawn fn..`, the
                           * withdrawn form, always E2038 (127.572);
                           * since 127.603 `spawn &f` is built by names.c */
    /* 127.569 (ADR-0017 S2).  Appended, never inserted: a .tkir stores the
     * kind as its number (src/tkir_ast.c), so earlier kinds keep theirs. */
    NODE_SC_TASK_EXPR,    /* `sc E`: start the call E as a task; children[0] = E
                           * (the checker requires a call, D4.2, 127.570) */
    NODE_SC_TYPE          /* `sc():T`, a task handle type; children[0] = T */
} NodeKind;

/* ────────────────────────────────────────────────────────────────────────── */
/* AST Node — discriminated union, arena-allocated                           */
/* ────────────────────────────────────────────────────────────────────────── */


typedef struct Node Node;
struct Type;                /* fwd decl — resolved type attached by the type checker */
struct Node {
    NodeKind kind;
    int      start;         /* byte offset of first token       */
    int      line;          /* 1-based line of first token      */
    int      col;           /* 1-based column of first token    */
    Node   **children;      /* arena-allocated, grows dynamically */
    int      child_count;
    int      child_cap;     /* current capacity of children array */
    /* Leaf-node token span (meaningful when child_count == 0) */
    int      tok_start;     /* byte offset                      */
    int      tok_len;       /* length in bytes                  */
    /* Operator / keyword stored for binary/unary nodes */
    TokenKind op;
    /* 131.31: byte offset one past a declaration's last token (its closing
     * brace, not the optional ';'), set for the top-level declaration nodes
     * (MODULE, IMPORT, TYPE_DECL, CONST_DECL, FUNC_DECL); 0 = not recorded,
     * the extent is the node's own token (tok_start .. + tok_len). */
    int      end;
    /* 131.81: a qualified type `alias.$name` (NODE_TYPE_IDENT, op == TK_DOT)
     * keeps its import alias here -- byte offset and length of the alias
     * token; tok_start/tok_len stay the type name.  qual_len 0 = none. */
    int      qual_start;
    int      qual_len;
    /* Type-flow redesign (Stage 0): the resolved Type* for this expression,
     * memoized by infer() during type checking. NULL before type-check / for
     * non-expression nodes. Arena-allocated, so it lives through codegen — the
     * single source of truth that codegen will consume, replacing the
     * string-heuristic shadow inferencer in llvm.c. */
    struct Type *rtype;
    /* 127.773: a match on a number an array's `.get(i)` gave.  Set by the
     * checker for the emitter: such a match takes `$ok`, whatever the number,
     * since a `.get` past the end has already stopped (RT003). */
    int      found;
};

/*
 * loop_init_declares (127.289) — 1 when `n` is an `lp(let i=e;..)` init,
 * which DECLARES a fresh loop variable scoped to the loop.  A bare
 * `lp(i=e;..)` init (op != TK_KW_LET) declares nothing: it assigns the
 * binding of `i` already in force, exactly as the statement `i=e;` does
 * (owner decision 2026-10-01 §2.18 (a); toke-spec-v0.4 §K).
 */
static inline int loop_init_declares(const Node *n) {
    return n && n->kind == NODE_LOOP_INIT && n->op == TK_KW_LET;
}
/* node_assigns (127.289) — 1 when `n` assigns children[0] the value
 * children[1]: the statement `x=e;` or a bare `lp(x=e;..)` init. */
static inline int node_assigns(const Node *n) {
    return n && (n->kind == NODE_ASSIGN_STMT
                 || (n->kind == NODE_LOOP_INIT && n->op != TK_KW_LET));
}

/* ────────────────────────────────────────────────────────────────────────── */
/* Diagnostic severity and error codes                                       */
/* ────────────────────────────────────────────────────────────────────────── */

/* These must match the definitions in diag.h when that stub is implemented. */
#ifndef DIAG_SEVERITY_DEFINED
#define DIAG_SEVERITY_DEFINED
typedef enum { DIAG_WARNING = 0, DIAG_ERROR = 1 } DiagSeverity;
#endif

#define E2001 2001   /* declaration ordering violation              */
#define E2002 2002   /* unexpected token (expected X, got Y)        */
#define E2003 2003   /* missing semicolon                           */
#define E2004 2004   /* unclosed delimiter                          */
#define E2005 2005   /* unexpected token in type position           */
#define E2010 2010   /* pointer type *T used outside extern function */
#define E2015 2015   /* duplicate field name in struct declaration  */
#define W2020 2020   /* identifier starts with keyword — did you mean 'let x'? */
#define W2021 2021   /* cross-language pattern detected (story 84.1.10) */
#define W2022 2022   /* 'mut ' (space) used instead of 'mut.' (dot) — auto-corrected */

/*
 * diag_emit — forward declaration matching the variadic convention.
 * Real implementation provided by diag.c (story 1.2.6).
 * Signature: severity, code, byte_offset, line, col, message, then
 * key/value pairs terminated by a NULL key, with "fix" as the last pair.
 */
void diag_emit(DiagSeverity severity, int code,
               int offset, int line, int col,
               const char *message, ...);

/* ────────────────────────────────────────────────────────────────────────── */
/* Arena — forward declaration (stub filled in by story 1.2.x)               */
/* ────────────────────────────────────────────────────────────────────────── */

#ifndef TK_ARENA_TYPES_DEFINED
#define TK_ARENA_TYPES_DEFINED
typedef struct Arena Arena;
void *arena_alloc(Arena *arena, size_t size);
#endif

/* ────────────────────────────────────────────────────────────────────────── */
/* Parser entry point                                                         */
/* ────────────────────────────────────────────────────────────────────────── */

/*
 * parse — parse a flat token array into an AST.
 *
 * tokens  : array of Token produced by the lexer
 * count   : number of tokens (must end with TK_EOF)
 * src     : original source bytes (used for token text comparison)
 * arena   : allocation arena for AST nodes
 * profile : PROFILE_DEFAULT or PROFILE_LEGACY — controls syntax variant
 *
 * Returns the root NODE_PROGRAM node, or NULL on fatal (unrecoverable) error.
 */
Node *parse(Token *tokens, int count, const char *src, Arena *arena, Profile profile);

#endif /* TK_PARSER_H */
