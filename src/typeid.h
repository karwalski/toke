#ifndef TK_TYPEID_H
#define TK_TYPEID_H
/*
 * typeid.h -- the identity of a named type: its module plus its name.
 *
 * Story 127.714.  The checker, the emitter and the .tki readers identify a
 * record or sum by one string, and that string was the bare name.  Two
 * modules that each declare `$res` (or a program that declares its own
 * `$timeparts` beside std.time's) then shared one entry in every table: the
 * first layout registered answered for both, and a field read returned the
 * other type's slot with no diagnostic.
 *
 * The string is now an IDENTITY.  While a name is declared by one module
 * only, its identity is the bare name, so such a program compiles exactly as
 * it did.  When two modules declare the same name, the type that the bare
 * `$name` cannot mean is spelled `name` TID_SEP `<n>`, n being the module's
 * number in this process; the bare spelling stays with the type `$name` means
 * in this source: the module's own declaration, or the only one a direct
 * import gives.  Two direct imports that declare the name leave the bare
 * spelling to neither (E3014 where a program writes it; `alias.$name` says
 * which).
 *
 * The interface text of every import goes through tid_rewrite() before
 * a reader parses it, so all of them see the same identities, and a
 * qualified type in the source is read through tid_node_type().  An identity
 * never leaves the compiler: diagnostics and trap texts show
 * `alias.name` (tid_display).
 */
#include <stddef.h>
#include "parser.h"

#define TID_SEP     '\x1f'   /* cannot occur in a source or a .tki name */
#define TID_NAME_SZ 160

/* Start the table for one module: forgets the previous module's. */
void tid_begin(void);
/* The module being compiled declares `$name` itself. */
void tid_declare_local(const char *name, int len);
/* An interface the program reaches.  `alias` is the import alias, or NULL for
 * an interface reached only through another's "imports" (127.636).  `path` is
 * the module path imported; the text's own "module" key wins when present. */
void tid_add_interface(const char *alias, const char *path, const char *buf);
/* Every interface is in: settle which names more than one module declares. */
void tid_settle(void);

/* `buf` with every type spelled by its identity, malloc'd; NULL when nothing
 * in it changes, which is every interface of a program with no clash. */
char *tid_rewrite(const char *path, const char *buf);
/* tid_rewrite in place: frees *buf and replaces it when there is a change.
 * Returns the length of *buf. */
size_t tid_rewrite_buf(const char *path, char **buf);
/* One type spelling of module `path`'s interface (`[res]!perr`), by identity.
 * Always writes `out`. */
void tid_spelling(const char *path, const char *spell, char *out, size_t outsz);
/* The identity of type `name` as module `path` declares it. */
void tid_of(const char *path, const char *name, char *out, size_t outsz);

typedef enum {
    TID_OK = 0,
    TID_AMBIGUOUS,    /* a bare name two direct imports declare */
    TID_NOT_EXPORTED  /* `alias.$name`: that module has no such type, and
                       * another one in reach does */
} TidStatus;
/* The identity a type reference in the source names.  `n` is a
 * NODE_TYPE_IDENT or NODE_STRUCT_LIT.  Writes the identity to `out`; on
 * TID_AMBIGUOUS, the qualified spellings that would name one ("p.$res or
 * q.$res") to `hint` when it is not NULL. */
TidStatus tid_node_type(const char *src, const Node *n, char *out, size_t outsz,
                        char *hint, size_t hintsz);
/* 1 when `n` is a qualified type whose identity is not its own token. */
int tid_node_renamed(const char *src, const Node *n, char *out, size_t outsz);

/* The module that declares the type identity `id` is, or NULL when it is the
 * module being compiled, or no interface in reach declares it.  `*alias` (may
 * be NULL) receives the alias this module imports it under, or NULL. */
const char *tid_owner(const char *id, const char **alias);

/* The name without its module: "res" for `res` TID_SEP `2`. */
void tid_base(const char *id, char *out, size_t outsz);
/* 1 when `label`, a match-arm label, spells the type `id`. */
int tid_label_is(const char *label, const char *id);
/* `s` with each identity shown as `alias.name`, or `module.name` for a module
 * this one does not import; `s` itself when it holds
 * none.  Otherwise the result is malloc'd: compare with `s` and free. */
char *tid_display(const char *s);

#endif /* TK_TYPEID_H */
