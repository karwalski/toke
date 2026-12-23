/* SPDX-License-Identifier: MIT */
/*
 * llm_glue.c — i64-ABI wrappers for std.llm.
 *
 * Extracted from tk_web_glue.c (story 136.18), the same move toon_glue.c
 * (114.35) and net_glue.c (114.31) made: these wrappers only ever linked when
 * std.http dragged tk_web_glue.c in, so a standalone `i=llm:std.llm` program
 * died at link with E9003 naming tk_llm_chat_w. src/stdlib_deps.c now lists
 * this file under the llm module.
 */
#include "llm.h"
#include "tk_array.h"
#include "tk_runtime.h"   /* 138.50: the handle registry */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* 114.53/114.54/127.67: a wrapper reports failure through this flag and still
 * returns the real value; defined in tk_runtime.c. */
/* 127.101/127.504: the thread-local slot and tk_err_box, declared once
 * (runtime-abi.md §7). */
#include "tk_runtime.h"

/*
 * Story 136.18 — llm.client / llm.chat / llm.complete take the client.
 *
 * stdlib/llm.tki, docs/stdlib/llm.md and llm.h all declare
 * llm.chat(llmclient; @(llmmsg)) and llm.complete(llmclient; str), and
 * llm_chat/llm_complete in llm.c have always taken a TkLlmClient *.  The
 * wrappers below took only the payload and called llm_ensure_client(), a
 * lazily-created process-wide singleton built from $LLM_BASE_URL /
 * $LLM_API_KEY / $LLM_MODEL.  The client a caller constructed was not merely
 * ignored -- llm.client had no wrapper at all, so there was no way to build
 * one.  Two endpoints in one process, or a key that differs per request, were
 * impossible rather than awkward, and every call silently went wherever the
 * environment pointed.
 *
 * g_llm_client / llm_ensure_client are gone with them: an implicit global is
 * what the story is about, and leaving it would leave the trap.
 */
int64_t tk_llm_client_w(int64_t base_url, int64_t api_key, int64_t model) {
    const char *u = base_url ? (const char *)(intptr_t)base_url : NULL;
    const char *k = api_key  ? (const char *)(intptr_t)api_key  : NULL;
    const char *m = model    ? (const char *)(intptr_t)model    : NULL;
    if (!u || !*u) return 0;
    /* 138.50: registered, so only a client llm.client made is used (below). */
    return (int64_t)(intptr_t)tk_handle_adopt(TK_HK_LLMCLIENT, llm_client(u, k, m && *m ? m : "llama3"));
}

/* 138.50: $llmclient is a tki-record-prefix type -- toke sees {provider;
 * model}, and base_url, api_key, the timeouts, the retry policy and the
 * usage counters follow in C (llm.h).  A record literal
 * $llmclient{provider:..;model:..} holds the two slots only, so a call on one
 * read its base URL and API key from whatever lay past its end, and an
 * integer was read through outright.  Only a client llm.client made (looked
 * up in the runtime's handle registry, tk_runtime.c) is used; anything else
 * is answered as the null client is ($err, countokens 0). */
static TkLlmClient *llm_client_in(int64_t v) { return (TkLlmClient *)tk_handle_addr(TK_HK_LLMCLIENT, v); }

/*
 * decode_llm_msgs — a toke @(llmmsg) into a TkLlmMsg array.
 *
 * Each element is a pointer to a 2-slot i64 struct block { role, content },
 * which is how the compiler materialises a two-field struct.  Length comes
 * from the array header (handle[-1]), not from a guess about plausible
 * counts: the old wrapper decided "is this an array or a bare string?" by
 * testing whether handle[-1] fell between 1 and 100, which reads memory in
 * front of a string as a length.
 */
static TkLlmMsg *decode_llm_msgs(int64_t messages, uint64_t *out_n) {
    *out_n = 0;
    if (!messages) return NULL;
    int64_t n = tk_arr_len(messages);
    if (n <= 0) return NULL;
    int64_t *ptr = (int64_t *)(intptr_t)messages;
    TkLlmMsg *msgs = (TkLlmMsg *)malloc((size_t)n * sizeof(TkLlmMsg));
    if (!msgs) return NULL;
    for (int64_t i = 0; i < n; i++) {
        int64_t *sp = (int64_t *)(intptr_t)ptr[i];
        msgs[i].role    = sp ? (const char *)(intptr_t)sp[0] : "user";
        msgs[i].content = sp ? (const char *)(intptr_t)sp[1] : "";
    }
    *out_n = (uint64_t)n;
    return msgs;
}

/*
 * llmresp_block — a $llmresp as the compiler lays it out (TkLlmRespRec, one
 * i64 slot per field).  Handing back the raw C TkLlmResp instead would have
 * the consumer read is_err as the model name (127.86).
 */
static int64_t llmresp_block(const char *content, uint64_t tin, uint64_t tout,
                             const char *model) {
    TkLlmRespRec *b = (TkLlmRespRec *)malloc(sizeof *b);
    if (!b) return 0;
    b->content   = content ? content : "";
    b->tokensin  = (int64_t)tin;
    b->tokensout = (int64_t)tout;
    b->model     = model ? model : "";
    return (int64_t)(intptr_t)b;
}

/* 127.588: a failure raises a real $llmerr {msg; code} box, so `$err:e`
 * binds and `e.msg` / `e.code` can be read.  Until 2026-12-23 every failure
 * here stored the payload-less flag 1 (runtime-abi.md 7.2): the $err arm was
 * taken with `e` nil, and `e.msg` died RT005.  llm.c reports a provider
 * rejection as "HTTP error <status>", so `code` is that status; it is 0 for
 * a failure with no HTTP status (no client, a network error, a bad reply).
 * The core's message is heap-allocated and owned here: it is copied into
 * tk_err_msg's per-thread ring (tk_runtime.c) and freed. */
static int64_t llm_raise(const char *op, const char *why) {
    int64_t code = 0;
    if (why && !strncmp(why, "HTTP error ", 11)) {
        long st = strtol(why + 11, NULL, 10);
        if (st > 0 && st < 1000) code = (int64_t)st;
    }
    int64_t *box = (int64_t *)tk_err_box(2 * (int64_t)sizeof(int64_t));
    box[0] = (int64_t)(intptr_t)tk_err_msg("%s: %s", op, why && *why ? why : "failed");
    box[1] = code;
    tk_current_error = (int64_t)(intptr_t)box;
    return 0;
}
/* The same, for a core result whose message this wrapper owns. */
static int64_t llm_raise_owned(const char *op, const char *why, const char *dflt) {
    llm_raise(op, why && *why ? why : dflt);
    free((void *)why);
    return 0;
}

int64_t tk_llm_complete_w(int64_t client, int64_t prompt) {
    TkLlmClient *c = llm_client_in(client);   /* 138.50 */
    if (!c) return llm_raise("llm.complete", "not a client made by llm.client");
    if (!prompt) return llm_raise("llm.complete", "null prompt");
    TkLlmResp r = llm_complete(c, (const char *)(intptr_t)prompt, 0.7);
    if (r.is_err || !r.content) return llm_raise_owned("llm.complete", r.err_msg, "empty response");
    tk_current_error = 0;
    return (int64_t)(intptr_t)r.content;
}

int64_t tk_llm_chat_w(int64_t client, int64_t messages) {
    TkLlmClient *c = llm_client_in(client);   /* 138.50 */
    if (!c) return llm_raise("llm.chat", "not a client made by llm.client");
    uint64_t n = 0;
    TkLlmMsg *msgs = decode_llm_msgs(messages, &n);
    if (!msgs) return llm_raise("llm.chat", messages && tk_arr_len(messages) > 0
                                            ? "out of memory" : "no messages");
    TkLlmResp r = llm_chat(c, msgs, n, 0.7);
    free(msgs);
    if (r.is_err || !r.content) return llm_raise_owned("llm.chat", r.err_msg, "empty response");
    tk_current_error = 0;
    return llmresp_block(r.content, r.input_tokens, r.output_tokens, c->model);
}

int64_t tk_llm_countokens_w(int64_t client, int64_t text) {
    TkLlmClient *c = llm_client_in(client);   /* 138.50 */
    if (!c || !text) return 0;
    return (int64_t)llm_countokens(c, (const char *)(intptr_t)text);
}

/*
 * Story 136.32 — llm.chatstream / llm.streamnext.
 *
 * llm_chatstream() and llm_streamnext() have been in llm.c and declared in
 * llm.h since the module shipped, and stdlib/llm.tki exports both; neither
 * had a wrapper, so all three streaming examples on docs/stdlib/llm.md —
 * the feature the page spends a third of its length on — failed at link.
 *
 * `$llmstream{id:u64}` is a one-slot struct, so the C TkLlmStream (a chunk
 * array) and the read cursor live in a small process-local registry keyed by
 * that id. Ids start at 1, which makes the empty `$llmstream{}` the documented
 * $err arm constructs (id 0) an already-exhausted stream: llm.streamnext on it
 * returns "" and the documented `if(str.len(chunk)==0){br;}` loop exits at
 * once, rather than reading through a null pointer.
 */
#define TK_LLM_MAX_STREAMS 32

typedef struct { TkLlmStream s; uint64_t cursor; int used; } TkLlmStreamSlot;
static TkLlmStreamSlot g_llm_streams[TK_LLM_MAX_STREAMS];
static int             g_llm_nstreams = 0;

int64_t tk_llm_chatstream_w(int64_t client, int64_t messages) {
    TkLlmClient *c = llm_client_in(client);   /* 138.50 */
    if (!c) return llm_raise("llm.chatstream", "not a client made by llm.client");
    uint64_t n = 0;
    TkLlmMsg *msgs = decode_llm_msgs(messages, &n);
    if (!msgs) return llm_raise("llm.chatstream", messages && tk_arr_len(messages) > 0
                                                  ? "out of memory" : "no messages");
    TkLlmStream s = llm_chatstream(c, msgs, n, 0.7);
    free(msgs);
    if (s.is_err) return llm_raise_owned("llm.chatstream", s.err_msg, "stream failed");
    if (g_llm_nstreams >= TK_LLM_MAX_STREAMS)
        return llm_raise("llm.chatstream", "too many open streams");
    tk_current_error = 0;
    int idx = g_llm_nstreams++;
    g_llm_streams[idx].s      = s;
    g_llm_streams[idx].cursor = 0;
    g_llm_streams[idx].used   = 1;

    TkLlmStreamRec *block = (TkLlmStreamRec *)malloc(sizeof *block);
    if (!block) return llm_raise("llm.chatstream", "out of memory");
    block->id = (int64_t)idx + 1;         /* $llmstream.id, 1-based */
    /* 138.63: registered by address (toke reads .id; a stream is never
     * released), so llm.streamnext reads only a record it made */
    if (!tk_handle_adopt(TK_HK_LLMSTREAM, block)) { free(block); return llm_raise("llm.chatstream", "out of memory"); }
    return (int64_t)(intptr_t)block;
}

/* 138.63: a record llm.chatstream did not make -- `5 as $llmstream`, or a
 * literal such as the documented `$llmstream{}` -- is the exhausted stream
 * and is never read (a literal's id used to select a live stream). */
int64_t tk_llm_streamnext_w(int64_t stream) {
    if (!stream) { llm_raise("llm.streamnext", "null stream"); return (int64_t)(intptr_t)""; }
    const TkLlmStreamRec *rec = (const TkLlmStreamRec *)tk_handle_addr(TK_HK_LLMSTREAM, stream);
    int64_t id = rec ? rec->id : 0;
    if (id <= 0 || id > g_llm_nstreams || !g_llm_streams[id - 1].used) {
        /* the empty $llmstream{} of the documented $err arm: nothing to read */
        tk_current_error = 0;
        return (int64_t)(intptr_t)"";
    }
    TkLlmStreamSlot *slot = &g_llm_streams[id - 1];
    const char *chunk = llm_streamnext(&slot->s, &slot->cursor);
    tk_current_error = 0;
    return (int64_t)(intptr_t)(chunk ? chunk : "");
}
