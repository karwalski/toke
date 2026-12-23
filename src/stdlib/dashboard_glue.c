/* SPDX-License-Identifier: MIT */
/*
 * dashboard_glue.c — i64-ABI wrappers for std.dashboard (Story 136.40).
 *
 * Moved verbatim out of tk_web_glue.c, which src/stdlib_deps.c registers
 * against the HTTP module. dashboard.c and dashboard.h have carried
 * dashboard_new/addchart/serve all along, but with the wrappers living in
 * HTTP's glue file a program importing only std.dashboard type-checked and
 * then failed at link on tk_dashboard_new_w, tk_dashboard_addchart_w and
 * tk_dashboard_serve_w -- the single docs/stdlib/dashboard.md example.
 * Story 136.33 diagnosed the misregistration; this is the extraction for the
 * dashboard half of it, in the shape 136.32 used for yaml and 136.25 for ml.
 *
 * No behaviour is changed: the three bodies are byte-for-byte what
 * tk_web_glue.c held.
 */
#include "dashboard.h"
#include "chart.h"
#include "router.h"
#include "bytes_rt.h"
#include "tk_runtime.h"   /* 138.63: the handle registry */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── dashboard wrappers (dashboard.h) ─────────────────────────────── */

/* 138.63: a $dashboard is registered by address (it is never released from
 * toke) where dashboard.new hands it out, and every wrapper looks its
 * argument up first: a value the runtime did not hand out -- `5 as
 * $dashboard`, a record literal -- is the null dashboard, never read. */
static TkDashboard *dash_in(int64_t v) { return (TkDashboard *)tk_handle_addr(TK_HK_DASHBOARD, v); }
/* 136.70: dashboard.new(title:str; cols:u64) -- the documented signature and
 * dashboard_new()'s own.  The wrapper took the title alone and hard-coded
 * 12 grid columns, so the documented `dashboard.new("Metrics"; 2)` was an
 * arity error.  dashboard_new() clamps cols 0 to 1. */
int64_t tk_dashboard_new_w(int64_t title, int64_t cols) {
    const char *t = title ? (const char *)(intptr_t)title : "Dashboard";
    uint32_t n = (cols < 0 || cols > 0xFFFF) ? 0u : (uint32_t)cols;
    TkDashboard *d = dashboard_new(t, n);
    if (d && !tk_handle_adopt(TK_HK_DASHBOARD, d)) { dashboard_free(d); d = NULL; }
    return (int64_t)(intptr_t)d;
}

/* 136.70: addchart(d; id; spec), as documented and as dashboard_addchart()
 * takes it; the wrapper dropped the widget id.
 *
 * 135.30: `chart` is the $chartspec record (TkChartSpecRec), converted to
 * the TkChartSpec the dashboard keeps (it lives as long as the dashboard);
 * the result is a $dashwidget {id; type; spec}, where it used to be the
 * dashboard pointer. */
int64_t tk_dashboard_addchart_w(int64_t dash, int64_t id, int64_t chart) {
    if (!dash_in(dash) || !chart) return 0;
    TkChartSpec *spec = chart_spec_from_rec(chart);
    TkDashWidgetRec *w = (TkDashWidgetRec *)malloc(sizeof *w);
    if (!spec || !w) { chart_spec_free_conv(spec); free(w); return 0; }
    const char *wid = id ? (const char *)(intptr_t)id : "";
    dashboard_addchart((TkDashboard *)(intptr_t)dash, wid, NULL,
                        spec, 0, 0, 1, 1);
    const char *json = chart_tojson(spec);
    w->id   = wid;
    w->type = "chart";
    w->spec = tk_bytes_pack((const uint8_t *)json, json ? (uint64_t)strlen(json) : 0);
    free((void *)json);
    return (int64_t)(intptr_t)w;
}

/* 127.588: a `void!E` failure raises a real {msg} box (E is a one-field
 * record), so `$err:e` binds and `e.msg` says why.  The arm is still chosen
 * on the status word (-1 = $err, 0 = $ok; 127.95), but the payload is read
 * from the error slot, so every failure path must store the box.  Until
 * 2026-12-23 these stored the payload-less flag 1 or nothing at all, and the
 * compiler bound no payload for a `void!E` call, so `e.msg` died RT005. */
static int64_t dash_raise(const char *why) {
    int64_t *box = (int64_t *)tk_err_box(1 * (int64_t)sizeof(int64_t));
    box[0] = (int64_t)(intptr_t)tk_err_msg("dashboard.serve: %s", why && *why ? why : "failed");
    tk_current_error = (int64_t)(intptr_t)box;
    return -1;
}

int64_t tk_dashboard_serve_w(int64_t dash, int64_t port) {
    if (!dash_in(dash)) return dash_raise("not a dashboard made by dashboard.new");
    TkRouterErr err = dashboard_serve((TkDashboard *)(intptr_t)dash,
                                       (uint64_t)port);
    if (err.failed) return dash_raise(err.msg);
    tk_current_error = 0;
    return 0;
}

/* ── chart.addchart / chart.serve (136.33) ────────────────────────────
 * chart.* names with dashboard_* bodies. 136.22 left them in tk_web_glue.c
 * (registered under std.http) so a plain chart import would not drag in the
 * dashboard link set -- which meant `i=chart:std.chart` calling either one
 * failed at link unless the program also imported std.http. They live with
 * the dashboard code they call, and src/stdlib_deps.c lists dashboard as a
 * dependency of chart. Bodies unchanged. */
int64_t tk_chart_addchart_w(int64_t dash, int64_t chart) {
    if (!dash_in(dash) || !chart) return 0;
    dashboard_addchart((TkDashboard *)(intptr_t)dash, NULL, NULL,
                        (TkChartSpec *)(intptr_t)chart, 0, 0, 1, 1);
    return dash;
}

int64_t tk_chart_serve_w(int64_t dash, int64_t port) {
    if (!dash_in(dash)) return -1;
    TkRouterErr err = dashboard_serve((TkDashboard *)(intptr_t)dash,
                                       (uint64_t)port);
    return err.failed ? -1 : 0;
}
