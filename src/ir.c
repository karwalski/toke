/*
 * ir.c — Interface file emitter for the toke reference compiler.
 *
 * =========================================================================
 * Role in the compiler pipeline
 * =========================================================================
 * The interface emitter runs after type checking when the --emit-interface
 * flag is set.  It walks the top-level AST nodes and serialises exported
 * declarations into a JSON .tki (toke interface) file.
 *
 * Interface files let downstream modules and tooling inspect a module's
 * public surface without re-parsing source.  The schema_version field
 * allows future format evolution.
 *
 * =========================================================================
 * Output format (.tki)
 * =========================================================================
 * The emitter writes a JSON object with:
 *   schema_version  "1.0"
 *   module          dotted module path (e.g. "std.math")
 *   version         always "1.0.0" for now
 *   exports[]       array of export descriptors:
 *     kind "func"   — name, params (type strings), return type, extern flag
 *     kind "type"   — name, fields (name + type)
 *     kind "const"  — name, type
 *
 * =========================================================================
 * Hashing
 * =========================================================================
 * interface_hash() provides a lightweight djb2 hash of a .tki file.
 * Callers can compare hashes across builds to detect interface changes
 * (useful for incremental compilation gating).
 *
 * Story: 1.2.7
 */

#include "ir.h"
#include "stdlib/tk_c99_string.h"  /* C99 strchr & co. on glibc */
#include "typeid.h"  /* 127.714: which module a type name means */
#include "readall.h"   /* 121.77: tk_read_stream() for interface_hash */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

/*
 * type_to_str — Convert a TypeKind enum into its toke source representation.
 *
 * Writes the string form of the type (e.g. "i64", "bool", "[str]") into the
 * caller-supplied buffer.  Handles primitives directly and recurses for
 * compound types (arrays, error types, function types).  Falls back to
 * "unknown" for NULL or unrecognised type kinds.
 *
 * Currently unused by emit_interface() (which extracts type names from
 * source tokens instead), but retained for future use by richer interface
 * formats that need resolved types.
 */
static const char *type_to_str(const Type *t, char *buf, int size)
{
    if (!t) { snprintf(buf, size, "unknown"); return buf; }
    switch (t->kind) {
        case TY_VOID:  snprintf(buf, size, "void"); break;
        case TY_BOOL:  snprintf(buf, size, "bool"); break;
        case TY_I64:   snprintf(buf, size, "i64");  break;
        case TY_U64:   snprintf(buf, size, "u64");  break;
        case TY_F64:   snprintf(buf, size, "f64");  break;
        case TY_STR:   snprintf(buf, size, "str");  break;
        case TY_I8:    snprintf(buf, size, "i8");   break;
        case TY_I16:   snprintf(buf, size, "i16");  break;
        case TY_I32:   snprintf(buf, size, "i32");  break;
        case TY_U8:    snprintf(buf, size, "u8");   break;
        case TY_U16:   snprintf(buf, size, "u16");  break;
        case TY_U32:   snprintf(buf, size, "u32");  break;
        case TY_F32:   snprintf(buf, size, "f32");  break;
        case TY_STRUCT:
            snprintf(buf, size, "%s", t->name ? t->name : "struct"); break;
        case TY_ARRAY: {
            char e[64]; type_to_str(t->elem, e, sizeof(e));
            snprintf(buf, size, "[%s]", e); break;
        }
        case TY_ERROR_TYPE: {
            char e[64]; type_to_str(t->elem, e, sizeof(e));
            snprintf(buf, size, "%s!err", e); break;
        }
        case TY_FUNC: {
            char e[64]; type_to_str(t->elem, e, sizeof(e));
            snprintf(buf, size, "func->%s", e); break;
        }
        default: snprintf(buf, size, "unknown"); break;
    }
    return buf;
}

/*
 * json_str — Write a JSON-escaped string to a file stream.
 *
 * Emits each character of s[0..len-1] to fp, escaping characters that
 * are special in JSON: double-quote, backslash, newline, carriage return,
 * tab, and any control character below U+0020.  Does NOT write surrounding
 * quotes; the caller is responsible for those.
 */
static void json_str(FILE *fp, const char *s, int len)
{
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if      (c == '"')  fputs("\\\"", fp);
        else if (c == '\\') fputs("\\\\", fp);
        else if (c == '\n') fputs("\\n",  fp);
        else if (c == '\r') fputs("\\r",  fp);
        else if (c == '\t') fputs("\\t",  fp);
        else if (c < 0x20)  fprintf(fp, "\\u%04x", c);
        else                fputc(c, fp);
    }
}

/*
 * collect_module_path — Extract the dotted module path from the AST.
 *
 * Scans the top-level children of ast for a NODE_MODULE node, then its
 * child NODE_MODULE_PATH.  Each identifier child of the path is
 * concatenated with '.' separators into buf (e.g. "std.math").
 *
 * If no module declaration exists the buffer is left empty.  The function
 * returns on the first MODULE_PATH found.
 */
static void collect_module_path(const Node *ast, const char *src,
                                char *buf, int size)
{
    buf[0] = '\0';
    for (int i = 0; i < ast->child_count; i++) {
        const Node *mod = ast->children[i];
        if (!mod || mod->kind != NODE_MODULE) continue;
        for (int j = 0; j < mod->child_count; j++) {
            const Node *mp = mod->children[j];
            if (!mp || mp->kind != NODE_MODULE_PATH) continue;
            int pos = 0;
            for (int k = 0; k < mp->child_count && pos < size - 1; k++) {
                const Node *id = mp->children[k];
                if (!id) continue;
                if (pos > 0 && pos < size - 2) buf[pos++] = '.';
                int len = id->tok_len < size - 1 - pos ? id->tok_len : size - 1 - pos;
                memcpy(buf + pos, src + id->tok_start, len);
                pos += len;
            }
            buf[pos] = '\0';
            return;
        }
    }
}

/*
 * tok_copy — Copy the source token text of an AST node into a buffer.
 *
 * Extracts at most size-1 bytes of the node's token span from the source
 * string, NUL-terminates the result, and returns buf.  Used throughout
 * emit_interface() to lift identifier and type names out of the source.
 */
static const char *tok_copy(const Node *n, const char *src, char *buf, int size)
{
    int len = n->tok_len < size - 1 ? n->tok_len : size - 1;
    memcpy(buf, src + n->tok_start, len);
    buf[len] = '\0';
    return buf;
}

/*
 * 127.714: the modules whose types this interface names.  A type of another
 * module is spelled `alias.name`, with the alias under "imports" -- the form
 * the std interfaces use (std.llmtool's `llm.llmerr`) -- so a reader knows
 * whose `res` a signature means when several modules declare one.  A bare
 * name is this module's own type.
 */
typedef struct { char alias[80]; const char *module; } TkiImport;
static TkiImport *s_imps;
static int        s_imp_n, s_imp_cap;

static const char *import_alias_for(const char *module, const char *alias) {
    for (int i = 0; i < s_imp_n; i++)
        if (!strcmp(s_imps[i].module, module)) return s_imps[i].alias;
    if (s_imp_n >= s_imp_cap) {
        int nc = s_imp_cap ? s_imp_cap * 2 : 8;
        TkiImport *ni = (TkiImport *)realloc(s_imps, (size_t)nc * sizeof *ni);
        if (!ni) return NULL;
        s_imps = ni; s_imp_cap = nc;
    }
    TkiImport *im = &s_imps[s_imp_n];
    const char *dot = strrchr(module, '.');
    im->module = module;                 /* typeid.c's: for the process */
    snprintf(im->alias, sizeof im->alias, "%.63s", alias ? alias : dot ? dot + 1 : module);
    size_t base = strlen(im->alias);     /* a module with no alias here (a type
                                          * a callee passed on): keep it unique */
    for (int k = 2, clash = 1; clash; k++) {
        clash = 0;
        for (int i = 0; i < s_imp_n; i++)
            if (!strcmp(s_imps[i].alias, im->alias)) clash = 1;
        if (clash) snprintf(im->alias + base, sizeof im->alias - base, "%d", k);
    }
    s_imp_n++;
    return im->alias;
}

/*
 * render_type_node — Stage 1 (113.B.10): recursively serialize a type-annotation
 * AST subtree to its full .tki type string, so compound element/key/value types
 * survive into the interface. The old tok_copy lifted only the head token,
 * collapsing `@$f64` -> "@" and `@($str:$str)` -> "@", erasing element types
 * across module boundaries. Renders the canonical .tki notation: scalars as
 * bare names (str, f64, byte), arrays as "[elem]", maps as "[k:v]", pointers
 * as "*T". Falls back to tok_copy for anything else (e.g. error-union forms),
 * which is no worse than the previous behavior.
 */
static void render_type_node(const Node *n, const char *src, char *buf, int size) {
    if (!n || size <= 1) { if (size > 0) buf[0] = '\0'; return; }
    switch (n->kind) {
        case NODE_ARRAY_TYPE: {
            char e[128]; e[0] = '\0';
            if (n->child_count >= 1) render_type_node(n->children[0], src, e, sizeof e);
            snprintf(buf, size, "[%s]", e);
            return;
        }
        case NODE_MAP_TYPE: {
            char k[128], v[128]; k[0] = v[0] = '\0';
            if (n->child_count >= 1) render_type_node(n->children[0], src, k, sizeof k);
            if (n->child_count >= 2) render_type_node(n->children[1], src, v, sizeof v);
            snprintf(buf, size, "[%s:%s]", k, v);
            return;
        }
        case NODE_PTR_TYPE: {
            char e[128]; e[0] = '\0';
            if (n->child_count >= 1) render_type_node(n->children[0], src, e, sizeof e);
            snprintf(buf, size, "*%s", e);
            return;
        }
        case NODE_FUNC_TYPE: {
            /* 127.376: a function type, `(i64;str):bool` -- params are
             * children[0..n-2], the return children[n-1] (parse_func_type).
             * The default below copied the head token, `(`, so a
             * function-typed field, parameter or return was exported as
             * "(".  Rendered with the source's spelling, ';' between
             * parameters. */
            int last = n->child_count - 1, o = 0;
            o += snprintf(buf + o, (size_t)size - (size_t)o, "(");
            for (int i = 0; i < last && o < size; i++) {
                char p[128]; render_type_node(n->children[i], src, p, sizeof p);
                o += snprintf(buf + o, (size_t)size - (size_t)o, "%s%s", i ? ";" : "", p);
            }
            if (o < size) {
                char r[128]; r[0] = '\0';
                if (last >= 0) render_type_node(n->children[last], src, r, sizeof r);
                snprintf(buf + o, (size_t)size - (size_t)o, "):%s", r);
            }
            return;
        }
        default: {
            char t[128]; tok_copy(n, src, t, sizeof t);
            if (n->kind == NODE_TYPE_IDENT) {   /* 127.714 */
                char id[TID_NAME_SZ]; const char *al = NULL;
                (void)tid_node_type(src, n, id, sizeof id, NULL, 0);
                const char *own = tid_owner(id, &al);
                if (own) al = import_alias_for(own, al);
                if (own && al) {
                    tid_base(id, id, sizeof id);
                    snprintf(buf, size, "%s.%s", al, id);
                    return;
                }
            }
            /* strip a leading '$' sigil so .tki uses bare scalar names */
            snprintf(buf, size, "%s", (t[0] == '$') ? t + 1 : t);
            return;
        }
    }
}

/*
 * emit_interface — Write a .tki JSON interface file for the given AST.
 *
 * Walks every top-level AST node and emits JSON export descriptors:
 *   NODE_FUNC_DECL  -> {"kind":"func", "name":..., "params":[...], "return":...}
 *                      Also sets "extern":true for bodyless (extern) functions.
 *   NODE_TYPE_DECL  -> {"kind":"type", "name":..., "fields":[{name,type},...]}
 *   NODE_CONST_DECL -> {"kind":"const", "name":..., "type":...}
 *
 * Names and types are extracted directly from source tokens rather than the
 * resolved TypeEnv (type_env is accepted for future richer output but is
 * currently unused).
 *
 * Returns 0 on success, -1 on I/O failure (emits E9001 diagnostic).
 */
int emit_interface(const Node *ast, const char *src,
                   const TypeEnv *type_env, const char *out_path)
{
    (void)type_to_str; (void)type_env;
    FILE *fp = fopen(out_path, "w");
    if (!fp) {
        diag_emit(DIAG_ERROR, E9001, 0, 0, 0,
                  "failed to write interface file '%s': %s",
                  out_path, strerror(errno), (char *)NULL);
        return -1;
    }
    char mod[256]; collect_module_path(ast, src, mod, sizeof(mod));
    fputs("{\n  \"schema_version\": \"1.0\",\n  \"module\": \"", fp);
    json_str(fp, mod, (int)strlen(mod));
    fputs("\",\n  \"version\": \"1.0.0\",\n  \"exports\": [", fp);

    int first = 1;
    s_imp_n = 0;
    char nbuf[128], tbuf[128];
    for (int i = 0; i < ast->child_count; i++) {
        const Node *top = ast->children[i];
        if (!top) continue;
        if (top->kind == NODE_FUNC_DECL) {
            if (top->child_count < 1 || !top->children[0]) continue;
            tok_copy(top->children[0], src, nbuf, sizeof(nbuf));
            if (!first) fputs(",", fp); first = 0;
            fputs("\n    {\"kind\": \"func\", \"name\": \"", fp);
            json_str(fp, nbuf, (int)strlen(nbuf));
            fputs("\", ", fp);
            /* Check if function is extern (bodyless) */
            { int has_body = 0;
              for (int j = 0; j < top->child_count; j++)
                  if (top->children[j] && top->children[j]->kind == NODE_STMT_LIST) { has_body = 1; break; }
              if (!has_body) fputs("\"extern\": true, ", fp);
            }
            fputs("\"params\": [", fp);
            int fp2 = 1;
            for (int j = 1; j < top->child_count; j++) {
                const Node *ch = top->children[j];
                if (!ch || ch->kind != NODE_PARAM || ch->child_count < 2 || !ch->children[1]) continue;
                render_type_node(ch->children[1], src, tbuf, sizeof(tbuf));   /* 113.B.10: full compound type */
                if (!fp2) fputs(", ", fp); fp2 = 0;
                fputc('"', fp); json_str(fp, tbuf, (int)strlen(tbuf)); fputc('"', fp);
            }
            fputs("], \"return\": \"", fp);
            const char *ret = "void";
            const Node *err_node = NULL;
            for (int j = 1; j < top->child_count; j++) {
                const Node *ch = top->children[j];
                if (!ch || ch->kind != NODE_RETURN_SPEC || ch->child_count < 1 || !ch->children[0]) continue;
                render_type_node(ch->children[0], src, tbuf, sizeof(tbuf)); ret = tbuf;   /* 113.B.10 */
                /* 114.41: carry the T!$E error type so cross-module error
                 * matching can recover the typed payload. */
                if (ch->child_count > 1 && ch->children[1]) err_node = ch->children[1];
                break;
            }
            json_str(fp, ret, (int)strlen(ret));
            fputs("\"", fp);
            if (err_node) {
                char ebuf[256]; render_type_node(err_node, src, ebuf, sizeof(ebuf));
                fputs(", \"error\": \"", fp);
                json_str(fp, ebuf, (int)strlen(ebuf));
                fputs("\"", fp);
            }
            fputs("}", fp);
        } else if (top->kind == NODE_TYPE_DECL) {
            if (top->child_count < 1 || !top->children[0]) continue;
            tok_copy(top->children[0], src, nbuf, sizeof(nbuf));
            if (!first) fputs(",", fp); first = 0;
            /* Collect field nodes first, then detect sum type before emitting JSON */
            const Node *field_nodes[64];
            int field_count = 0;
            for (int j = 1; j < top->child_count && field_count < 64; j++) {
                const Node *ch = top->children[j];
                if (!ch) continue;
                if (ch->kind == NODE_FIELD) {
                    field_nodes[field_count++] = ch;
                } else if (ch->kind == NODE_STMT_LIST) {
                    for (int k = 0; k < ch->child_count && field_count < 64; k++) {
                        if (ch->children[k] && ch->children[k]->kind == NODE_FIELD)
                            field_nodes[field_count++] = ch->children[k];
                    }
                }
            }
            int is_sum = 0;
            for (int fi = 0; fi < field_count; fi++) {
                const Node *fch = field_nodes[fi];
                if (fch->tok_start > 0 && src[fch->tok_start - 1] == '$') {
                    is_sum = 1; break;
                }
            }
            fputs("\n    {\"kind\": \"type\", \"name\": \"", fp);
            json_str(fp, nbuf, (int)strlen(nbuf));
            if (is_sum) {
                fputs("\", \"is_sum\": true, \"fields\": [", fp);
            } else {
                fputs("\", \"fields\": [", fp);
            }
            int ff = 1;
            for (int fi = 0; fi < field_count; fi++) {
                const Node *ch = field_nodes[fi];
                char fn[128], ft[128];
                tok_copy(ch, src, fn, sizeof(fn));
                if (ch->child_count >= 1 && ch->children[0]) {
                    render_type_node(ch->children[0], src, ft, sizeof(ft));   /* 113.B.10: full field type */
                } else if (ch->child_count >= 2 && ch->children[1]) {
                    render_type_node(ch->children[1], src, ft, sizeof(ft));
                } else {
                    strcpy(ft, "i64");
                }
                if (!ff) fputs(", ", fp); ff = 0;
                fputs("{\"name\": \"", fp);
                /* Preserve $ prefix for sum type variants */
                if (is_sum && ch->tok_start > 0 && src[ch->tok_start - 1] == '$') {
                    fputc('$', fp);
                }
                json_str(fp, fn, (int)strlen(fn));
                fputs("\", \"type\": \"", fp); json_str(fp, ft, (int)strlen(ft));
                fputs("\"}", fp);
            }
            fputs("]}", fp);
        } else if (top->kind == NODE_CONST_DECL) {
            if (top->child_count < 1 || !top->children[0]) continue;
            tok_copy(top->children[0], src, nbuf, sizeof(nbuf));
            if (!first) fputs(",", fp); first = 0;
            fputs("\n    {\"kind\": \"const\", \"name\": \"", fp);
            json_str(fp, nbuf, (int)strlen(nbuf));
            fputs("\", \"type\": \"", fp);
            /* 127.311: children are [0]=name, [1]=literal, [2]=type
             * (parse_const_decl).  This read [1], the literal, and required
             * it to be a NODE_TYPE_EXPR, so every const was "unknown". */
            const char *ty = "unknown";
            if (top->child_count >= 3 && top->children[2]) {
                render_type_node(top->children[2], src, tbuf, sizeof(tbuf));
                if (tbuf[0]) ty = tbuf;
            }
            json_str(fp, ty, (int)strlen(ty));
            fputs("\"}", fp);
        }
    }
    if (!first) fputs("\n  ", fp);
    fputs("]", fp);
    for (int i = 0; i < s_imp_n; i++) {   /* 127.714 */
        fputs(i ? ",\n    " : ",\n  \"imports\": [\n    ", fp);
        fprintf(fp, "{\"alias\": \"%s\", \"module\": \"%s\"}", s_imps[i].alias, s_imps[i].module);
    }
    if (s_imp_n) fputs("\n  ]", fp);
    fputs("\n}\n", fp);
    if (fclose(fp) != 0) {
        diag_emit(DIAG_ERROR, E9001, 0, 0, 0,
                  "failed to write interface file '%s': %s",
                  out_path, strerror(errno), (char *)NULL);
        return -1;
    }
    return 0;
}

/*
 * interface_hash — Compute a djb2 hash of an interface file.
 *
 * Feeds each byte of the file at path through the djb2 XOR variant
 * (h = ((h << 5) + h) ^ c).  Returns 0 if the file cannot be opened or
 * read.  The hash is not cryptographic; it is intended for fast change
 * detection during incremental builds.
 *
 * 121.77 (2): the file is read whole with tk_read_stream (readall.h), not an
 * fgetc loop, so a .tki path that is a FIFO is read with the 127.254
 * non-blocking loop instead of a blocking stdio read that can miss the
 * writer's close on Darwin.  It is opened O_NONBLOCK (then switched back),
 * because open(2) of a FIFO with no writer blocks forever; such a FIFO reads
 * as empty.  The hash of any given byte sequence is unchanged.
 */
uint32_t interface_hash(const char *path)
{
#ifdef TK_READALL_POSIX
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return 0;
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_NONBLOCK) < 0) { close(fd); return 0; }
    FILE *fp = fdopen(fd, "rb");
    if (!fp) { close(fd); return 0; }
#else
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
#endif
    size_t len = 0;
    char *buf = tk_read_stream(fp, SIZE_MAX / 8, &len, NULL);
    fclose(fp);
    if (!buf) return 0;
    uint32_t h = 5381u;
    for (size_t i = 0; i < len; i++)
        h = ((h << 5) + h) ^ (uint32_t)(unsigned char)buf[i];
    free(buf);
    return h;
}
