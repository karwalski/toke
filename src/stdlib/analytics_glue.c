/* SPDX-License-Identifier: MIT */
/*
 * analytics_glue.c — i64-ABI wrappers for std.analytics (Story 136.32).
 *
 * std.analytics is one of the six modules src/stdlib_deps.c registered with no
 * glue file at all. analytics.c has implemented all six documented functions
 * since story 16.1.4, stdlib/analytics.tki exports them, and
 * docs/stdlib/analytics.md documents them as implemented with a worked example
 * each — and not one had a wrapper, so all eight examples on the page failed
 * at link.
 *
 * ABI shapes
 * ----------
 * A `$dataframe` crosses as the TkDataframe* itself (the convention
 * df_shape_impl in tk_web_glue.c uses). The three record types come back as
 * toke arrays of struct handles, a struct handle being a pointer to a block of
 * i64 slots in the field order stdlib/analytics.tki declares, with f64 fields
 * stored as raw bit patterns:
 *
 *   $statsrow  { col; count; mean; stddev; min; p25; p50; p75; max }   9 slots
 *   $groupstat { group; count; sum; mean }                             4 slots
 *   $tspoint   { ts; value; rollingmean }                              3 slots
 *
 * Errors follow 114.53/127.67: set tk_current_error and return an empty array
 * (or 0.0), because an empty result is itself meaningful and the 0 sentinel
 * cannot carry the difference on its own.
 *
 * 127.635: an empty ANSWER is $ok with zero elements, not $dferr — describe of
 * a frame with no numeric column, anomalies on an empty or constant column or
 * with no row past the threshold, groupstats and timeseries on a frame with
 * no rows.  Errors are values for failures (docs/about/design.md); "nothing
 * matched" is a result.  $dferr is kept for a null dataframe, an absent
 * column or one of the wrong type, an invalid window and allocation failure.
 */
#include "analytics.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "tk_array.h"

/* 127.101/127.504: the thread-local slot and tk_err_box, declared once
 * (runtime-abi.md §7). */
#include "tk_runtime.h"

/* 138.63: a $dataframe is registered by dataframe_glue.c (tk_runtime.h);
 * a value it did not hand out (`5 as $dataframe`, a record literal) is the
 * null dataframe here and is never read.  pivot's result is registered. */
static int64_t df_live(int64_t v) { return (int64_t)(intptr_t)tk_handle_addr(TK_HK_DATAFRAME, v); }

static int64_t f64_to_i64(double d) { int64_t i; memcpy(&i, &d, sizeof(i)); return i; }

/* 127.588: a failure raises a real $dferr {msg} box (the layout
 * dataframe_glue.c's df_slot stores), so `$err:e` binds and `e.msg` names the
 * call and the reason.  Until 2026-12-23 every failure here stored the
 * payload-less flag 1 (runtime-abi.md 7.2): the $err arm was taken but `e`
 * was nil, so `e.msg` died RT005.  The message is copied through tk_err_msg's
 * per-thread ring (tk_runtime.c) when it quotes the caller's column name. */
static void an_raise(const char *msg) {
    int64_t *box = (int64_t *)tk_err_box(1 * (int64_t)sizeof(int64_t));
    box[0] = (int64_t)(intptr_t)(msg && *msg ? msg : "analytics: operation failed");
    tk_current_error = (int64_t)(intptr_t)box;
}

/* The failure value of the array-returning wrappers: an empty array, as
 * before, with the box raised. */
static int64_t empty_arr(const char *msg) { an_raise(msg); return tk_arr_alloc(0, 0); }

/* 127.635: an empty answer — $ok, zero elements.  `op` names the call for the
 * one failure left on this path, the allocation of the empty array itself. */
static int64_t ok_empty(const char *op) {
    int64_t h = tk_arr_alloc(0, 0);
    if (!h) return empty_arr(tk_err_msg("%s: out of memory", op));
    tk_current_error = 0;
    return h;
}

/* Why column `name` of `df` cannot be used as a column of type `want`, or
 * NULL when it can.  The C cores return the same empty result for an absent
 * column, a column of the wrong type and an allocation failure; checking the
 * column first is what lets the message say which. */
static const char *an_col_why(const char *op, int64_t df, int64_t name, DfColType want) {
    if (!name) return tk_err_msg("%s: null column name", op);
    const char *n = (const char *)(intptr_t)name;
    DfCol *c = df_column((TkDataframe *)(intptr_t)df, n);
    if (!c) return tk_err_msg("%s: no such column: %s", op, n);
    if (c->type != want)
        return tk_err_msg("%s: column is not %s: %s", op,
                          want == DF_COL_F64 ? "numeric" : "a string column", n);
    return NULL;
}

/* analytics.describe(d) : @($statsrow)!$dferr */
int64_t tk_analytics_describe_w(int64_t df) {
    df = df_live(df);   /* 138.63 */
    if (!df) return empty_arr("analytics.describe: null dataframe");
    uint64_t nnum = 0;
    for (uint64_t i = 0; i < ((TkDataframe *)(intptr_t)df)->ncols; i++)
        if (((TkDataframe *)(intptr_t)df)->cols[i].type == DF_COL_F64) nnum++;
    if (nnum == 0) return ok_empty("analytics.describe");   /* 127.635 */
    DescribeResult r = analytics_describe((TkDataframe *)(intptr_t)df);
    if (!r.rows) return empty_arr("analytics.describe: out of memory");
    tk_current_error = 0;

    int64_t n = (int64_t)r.ncols;
    int64_t h = tk_arr_alloc(n, n);
    if (!h) { free(r.rows); return empty_arr("analytics.describe: out of memory"); }
    int64_t *slots = (int64_t *)(intptr_t)h;
    for (int64_t i = 0; i < n; i++) {
        int64_t *row = (int64_t *)malloc(9 * sizeof(int64_t));
        if (!row) { tk_arr_setlen(h, i); break; }
        row[0] = (int64_t)(intptr_t)r.rows[i].col;
        row[1] = (int64_t)r.rows[i].count;      /* u64 in toke, double in C */
        row[2] = f64_to_i64(r.rows[i].mean);
        row[3] = f64_to_i64(r.rows[i].stddev);
        row[4] = f64_to_i64(r.rows[i].min);
        row[5] = f64_to_i64(r.rows[i].p25);
        row[6] = f64_to_i64(r.rows[i].p50);
        row[7] = f64_to_i64(r.rows[i].p75);
        row[8] = f64_to_i64(r.rows[i].max);
        slots[i] = (int64_t)(intptr_t)row;
    }
    free(r.rows);
    return h;
}

/*
 * analytics.corr(d; cola; colb) : f64!$dferr
 *
 * analytics_corr() computes the whole Pearson matrix over every numeric
 * column; the documented toke call asks for one pair, so the cell is selected
 * here by column name. An absent or non-numeric column is $dferr, which is
 * what the page promises.
 */
int64_t tk_analytics_corr_w(int64_t df, int64_t cola, int64_t colb) {
    df = df_live(df);   /* 138.63 */
    if (!df) { an_raise("analytics.corr: null dataframe"); return f64_to_i64(0.0); }
    const char *why = an_col_why("analytics.corr", df, cola, DF_COL_F64);
    if (!why) why = an_col_why("analytics.corr", df, colb, DF_COL_F64);
    if (why) { an_raise(why); return f64_to_i64(0.0); }
    CorrMatrix m = analytics_corr((TkDataframe *)(intptr_t)df);
    if (!m.matrix || !m.col_names || m.ncols == 0) {
        free(m.matrix); free((void *)m.col_names);
        an_raise("analytics.corr: out of memory");
        return f64_to_i64(0.0);
    }
    const char *a = (const char *)(intptr_t)cola;
    const char *b = (const char *)(intptr_t)colb;
    uint64_t ia = m.ncols, ib = m.ncols;
    for (uint64_t i = 0; i < m.ncols; i++) {
        if (m.col_names[i] && !strcmp(m.col_names[i], a)) ia = i;
        if (m.col_names[i] && !strcmp(m.col_names[i], b)) ib = i;
    }
    double out = 0.0;
    int missing = (ia == m.ncols || ib == m.ncols);
    if (!missing) out = m.matrix[ia * m.ncols + ib];
    free(m.matrix); free((void *)m.col_names);
    if (missing) {   /* both were checked numeric above: not reachable */
        an_raise(tk_err_msg("analytics.corr: no such column: %s", ia == m.ncols ? a : b));
        return f64_to_i64(0.0);
    }
    tk_current_error = 0;
    return f64_to_i64(out);
}

/* analytics.anomalies(d; col; threshold) : @(u64)!$dferr */
int64_t tk_analytics_anomalies_w(int64_t df, int64_t col, int64_t threshold) {
    df = df_live(df);   /* 138.63 */
    if (!df) return empty_arr("analytics.anomalies: null dataframe");
    const char *why = an_col_why("analytics.anomalies", df, col, DF_COL_F64);
    if (why) return empty_arr(why);
    double z;
    memcpy(&z, &threshold, sizeof z);
    AnomalyResult r = analytics_anomalies((TkDataframe *)(intptr_t)df,
                                          (const char *)(intptr_t)col, z);
    /* 127.635: the core also returns no array for an empty column, a
     * constant column (stddev 0) and a column with no row past the
     * threshold.  Each is the answer "no outlier": $ok, zero indices.  Only
     * an allocation failure, which the core flags, is $dferr. */
    if (!r.outlier_indices) {
        if (r.oom) return empty_arr("analytics.anomalies: out of memory");
        return ok_empty("analytics.anomalies");
    }
    tk_current_error = 0;

    int64_t n = (int64_t)r.noutliers;
    int64_t h = tk_arr_alloc(n, n);
    if (!h) { free(r.outlier_indices); return empty_arr("analytics.anomalies: out of memory"); }
    int64_t *slots = (int64_t *)(intptr_t)h;
    for (int64_t i = 0; i < n; i++) slots[i] = (int64_t)r.outlier_indices[i];
    free(r.outlier_indices);
    return h;
}

/* analytics.groupstats(d; groupcol; valuecol) : @($groupstat)!$dferr */
int64_t tk_analytics_groupstats_w(int64_t df, int64_t groupcol, int64_t valuecol) {
    df = df_live(df);   /* 138.63 */
    if (!df) return empty_arr("analytics.groupstats: null dataframe");
    const char *why = an_col_why("analytics.groupstats", df, groupcol, DF_COL_STR);
    if (!why) why = an_col_why("analytics.groupstats", df, valuecol, DF_COL_F64);
    if (why) return empty_arr(why);
    GroupStatResult r = analytics_groupstats((TkDataframe *)(intptr_t)df,
                                             (const char *)(intptr_t)groupcol,
                                             (const char *)(intptr_t)valuecol);
    if (((TkDataframe *)(intptr_t)df)->nrows == 0)   /* 127.635: no group */
        return ok_empty("analytics.groupstats");
    if (!r.rows) return empty_arr("analytics.groupstats: out of memory");
    tk_current_error = 0;

    int64_t n = (int64_t)r.ngroups;
    int64_t h = tk_arr_alloc(n, n);
    if (!h) { free(r.rows); return empty_arr("analytics.groupstats: out of memory"); }
    int64_t *slots = (int64_t *)(intptr_t)h;
    for (int64_t i = 0; i < n; i++) {
        int64_t *row = (int64_t *)malloc(4 * sizeof(int64_t));
        if (!row) { tk_arr_setlen(h, i); break; }
        row[0] = (int64_t)(intptr_t)r.rows[i].group;
        row[1] = (int64_t)r.rows[i].count;
        row[2] = f64_to_i64(r.rows[i].sum);
        row[3] = f64_to_i64(r.rows[i].mean);
        slots[i] = (int64_t)(intptr_t)row;
    }
    free(r.rows);
    return h;
}

/* analytics.pivot(d; rowcol; colcol; valuecol) : $dataframe!$dferr */
int64_t tk_analytics_pivot_w(int64_t df, int64_t rowcol, int64_t colcol,
                             int64_t valuecol) {
    df = df_live(df);   /* 138.63 */
    if (!df) { an_raise("analytics.pivot: null dataframe"); return 0; }
    const char *why = an_col_why("analytics.pivot", df, rowcol, DF_COL_STR);
    if (!why) why = an_col_why("analytics.pivot", df, colcol, DF_COL_STR);
    if (!why) why = an_col_why("analytics.pivot", df, valuecol, DF_COL_F64);
    if (why) { an_raise(why); return 0; }
    TkDataframe *out = analytics_pivot((TkDataframe *)(intptr_t)df,
                                       (const char *)(intptr_t)rowcol,
                                       (const char *)(intptr_t)colcol,
                                       (const char *)(intptr_t)valuecol);
    if (out && !tk_handle_adopt(TK_HK_DATAFRAME, out)) { df_free(out); out = NULL; }
    if (!out) { an_raise("analytics.pivot: out of memory"); return 0; }
    tk_current_error = 0;
    return (int64_t)(intptr_t)out;
}

/*
 * analytics.timeseries(d; tscol; valuecol; window) : @($tspoint)!$dferr
 *
 * analytics_timeseries() returns the bucket timestamps and bucket means;
 * $tspoint also carries `rollingmean`, so that column is computed here with
 * analytics_moving_average() over a trailing window of TS_ROLLING_BUCKETS
 * buckets. docs/stdlib/analytics.md names that window rather than leaving
 * "rolling average" to the reader's imagination.
 */
#define TS_ROLLING_BUCKETS 3

int64_t tk_analytics_timeseries_w(int64_t df, int64_t tscol, int64_t valuecol,
                                  int64_t window) {
    df = df_live(df);   /* 138.63 */
    if (!df) return empty_arr("analytics.timeseries: null dataframe");
    const char *why = an_col_why("analytics.timeseries", df, tscol, DF_COL_F64);
    if (!why && valuecol) why = an_col_why("analytics.timeseries", df, valuecol, DF_COL_F64);
    if (why) return empty_arr(why);
    if (window <= 0) return empty_arr("analytics.timeseries: window must be > 0");
    TkTimeseries ts = analytics_timeseries((TkDataframe *)(intptr_t)df,
                                           (const char *)(intptr_t)tscol,
                                           valuecol ? (const char *)(intptr_t)valuecol : NULL,
                                           window);
    if (!ts.values || !ts.timestamps) {
        free(ts.values); free(ts.timestamps);
        /* 127.635: a column with no rows has no bucket: $ok, zero points */
        DfCol *tc = df_column((TkDataframe *)(intptr_t)df, (const char *)(intptr_t)tscol);
        if (tc && tc->nrows == 0) return ok_empty("analytics.timeseries");
        return empty_arr("analytics.timeseries: out of memory");
    }
    tk_current_error = 0;

    int64_t n = (int64_t)ts.nbuckets;
    F64Array src = { ts.values, ts.nbuckets };
    F64Array roll = analytics_moving_average(src, TS_ROLLING_BUCKETS);

    int64_t h = tk_arr_alloc(n, n);
    if (!h) {
        free(ts.values); free(ts.timestamps); free((void *)roll.data);
        return empty_arr("analytics.timeseries: out of memory");
    }
    int64_t *slots = (int64_t *)(intptr_t)h;
    for (int64_t i = 0; i < n; i++) {
        int64_t *pt = (int64_t *)malloc(3 * sizeof(int64_t));
        if (!pt) { tk_arr_setlen(h, i); break; }
        pt[0] = ts.timestamps[i];
        pt[1] = f64_to_i64(ts.values[i]);
        pt[2] = f64_to_i64((roll.data && (uint64_t)i < roll.len)
                               ? roll.data[i] : ts.values[i]);
        slots[i] = (int64_t)(intptr_t)pt;
    }
    free(ts.values); free(ts.timestamps); free((void *)roll.data);
    return h;
}
