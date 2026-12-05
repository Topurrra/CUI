/* Tests for the link graph (cui_link_graph) and its simulation (cui_link_graph_layout): the layout settles, linked dots
 * end nearer than unlinked ones, runs are repeatable, a settled graph asks for no frames, clicks, hover, keys, dragging a
 * dot, and dots keeping their places when the graph changes. Headless, with the software renderer. */
#include <cui/cui.h>
#include <cui/cui_render.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failed, g_checks;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long a_ = (long long)(a), b_ = (long long)(b); if (a_ != b_) { g_failed++; \
    printf("  FAIL %s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

static cui_sw_renderer *g_sw;

static float dist(const float *xy, int a, int b) {
    float dx = xy[2 * a] - xy[2 * b], dy = xy[2 * a + 1] - xy[2 * b + 1];
    return sqrtf(dx * dx + dy * dy);
}

/* two triangles joined by one link, and a loose dot */
static const cui_graph_edge k_edges[] = { { 0, 1 }, { 1, 2 }, { 2, 0 }, { 3, 4 }, { 4, 5 }, { 5, 3 }, { 2, 3 } };
#define K_N 7
#define K_E 7

static void test_layout(void) {
    printf("layout\n");
    float a[2 * K_N] = { 0 }, b[2 * K_N] = { 0 };
    int ta = cui_link_graph_layout(a, K_N, k_edges, K_E, 0);
    int tb = cui_link_graph_layout(b, K_N, k_edges, K_E, 0);
    CHECK(ta > 100 && ta < 1000);
    CHECK_EQ(ta, tb);
    CHECK(memcmp(a, b, sizeof a) == 0);                  /* repeatable */
    for (int i = 0; i < 2 * K_N; i++) CHECK(isfinite(a[i]));
    float linked = (dist(a, 0, 1) + dist(a, 1, 2) + dist(a, 3, 4) + dist(a, 4, 5)) / 4;
    float apart = (dist(a, 0, 4) + dist(a, 1, 5) + dist(a, 0, 5)) / 3;
    CHECK(linked < apart);
    CHECK(linked > 10 && linked < 80);
    for (int i = 0; i < K_N; i++)                        /* the loose dot stays near (the pull to the middle) */
        for (int j = i + 1; j < K_N; j++) CHECK(dist(a, i, j) > 3 && dist(a, i, j) < 400);
    /* polishing settled places: fewer ticks, little movement */
    memcpy(b, a, sizeof a);
    int tp = cui_link_graph_layout(b, K_N, k_edges, K_E, 0.3f);
    CHECK(tp > 0 && tp < ta);
    for (int i = 0; i < K_N; i++) CHECK(dist(a, i, 0) - dist(b, i, 0) < 8 && dist(b, i, 0) - dist(a, i, 0) < 8);
    CHECK_EQ(cui_link_graph_layout(NULL, 3, k_edges, 1, 0), 0);
    CHECK_EQ(cui_link_graph_layout(a, 0, NULL, 0, 0), 0);
    /* bad links are left out, not followed */
    static const cui_graph_edge bad[] = { { 0, 9 }, { -1, 1 }, { 1, 1 }, { 0, 1 } };
    float c[4] = { 0 };
    CHECK(cui_link_graph_layout(c, 2, bad, 4, 0) > 0);
    CHECK(isfinite(c[0]) && isfinite(c[3]));
}

static uint32_t g_rng = 12345;
static int rnd(int n) { g_rng = g_rng * 1103515245u + 12345u; return (int)((g_rng >> 8) % (uint32_t)n); }

static void test_big(void) {
    printf("big\n");
    enum { N = 2000, E = 4000 };
    cui_graph_edge *e = malloc(sizeof *e * E);
    for (int k = 0; k < E; k++) { int a = rnd(N); e[k].from = a; e[k].to = rnd(3) ? (a + 1 + rnd(20)) % N : rnd(N); }
    float *xy = calloc(2 * N, sizeof(float));
    clock_t t0 = clock();
    int ticks = cui_link_graph_layout(xy, N, e, E, 0);
    double ms = (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC;
    printf("  2000 dots, 4000 links: %d ticks, %.0f ms (%.2f ms a tick)\n", ticks, ms, ms / (ticks > 0 ? ticks : 1));
    CHECK(ticks > 0);
    bool finite = true;
    for (int i = 0; i < 2 * N; i++) finite &= isfinite(xy[i]) != 0;
    CHECK(finite);
    free(xy); free(e);
}

/* ---- the component ---- */

typedef struct {
    const cui_link_node *nodes;
    int n;
    const cui_graph_edge *edges;
    int ne;
    int sel;
    const float *start;
    const char *filter;
    cui_link_graph_result r, any;
} lg_case;

static void build(cui_ctx *ui, lg_case *c) {
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_column(ui, .pad = 20, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_BACKGROUND) {
        c->r = cui_link_graph(ui, "g", c->nodes, c->n, c->edges, c->ne, .selected = &c->sel, .height = CUI_PX(500),
                              .start = c->start, .filter = c->filter);
    }
    cui_end_frame(ui);
    if (c->r.clicked >= 0) c->any.clicked = c->r.clicked;
    if (c->r.activated >= 0) c->any.activated = c->r.activated;
}
static void frames(cui_ctx *ui, lg_case *c, int n) { for (int i = 0; i < n; i++) build(ui, c); }
static int settle(cui_ctx *ui, lg_case *c, int max) {
    for (int i = 0; i < max; i++) { build(ui, c); if (!c->r.settling) return i + 1; }
    return -1;
}
static cui_vec2 pos(cui_ctx *ui, int i) { cui_vec2 p = { -1, -1 }; cui_link_graph_node_pos(ui, "g", i, &p); return p; }
static void key(cui_ctx *ui, lg_case *c, cui_key k) { cui_input_key(ui, k, true, 0); cui_input_key(ui, k, false, 0); build(ui, c); }

static const cui_link_node k_nodes[K_N] = {
    { "Index" }, { "Ideas" }, { "Reading list" }, { "Projects" }, { "Garden" }, { "Recipes" }, { "Inbox" },
};

static cui_ctx *new_ctx(void) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_DARK });
    cui_set_viewport(ui, 800, 560, 1);
    cui_input_mouse_leave(ui);
    return ui;
}

static void test_component(void) {
    printf("component\n");
    cui_ctx *ui = new_ctx();
    lg_case c;
    memset(&c, 0, sizeof c);
    c.nodes = k_nodes; c.n = K_N; c.edges = k_edges; c.ne = K_E; c.sel = -1;
    c.any.clicked = c.any.activated = -1;
    build(ui, &c);
    CHECK(c.r.settling);
    int f = settle(ui, &c, 400);
    CHECK(f > 0);
    /* settled: idle, no frames asked for */
    frames(ui, &c, 2);
    CHECK(!c.r.settling);
    CHECK(!cui_needs_redraw(ui));
    /* every dot drawn inside the panel (it fitted itself while settling) */
    for (int i = 0; i < K_N; i++) { cui_vec2 p = pos(ui, i); CHECK(p.x > 20 && p.x < 780 && p.y > 20 && p.y < 520); }
    CHECK(!cui_link_graph_node_pos(ui, "g", K_N, NULL));
    /* hover, click */
    cui_vec2 p3 = pos(ui, 3);
    cui_input_mouse_move(ui, p3.x, p3.y); build(ui, &c);
    CHECK_EQ(c.r.hovered, 3);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); build(ui, &c);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); build(ui, &c);
    CHECK_EQ(c.any.clicked, 3);
    CHECK_EQ(c.sel, 3);
    /* keys: an arrow moves to another dot, Enter activates it, Esc clears */
    key(ui, &c, CUI_KEY_RIGHT);
    key(ui, &c, CUI_KEY_LEFT);
    CHECK(c.sel >= 0 && c.sel < K_N);
    int before = c.sel;
    key(ui, &c, CUI_KEY_ENTER);
    CHECK_EQ(c.any.activated, before);
    key(ui, &c, CUI_KEY_ESCAPE);
    CHECK_EQ(c.sel, -1);
    /* a click on the empty canvas selects nothing */
    cui_input_mouse_move(ui, 30, 30); build(ui, &c);
    CHECK_EQ(c.r.hovered, -1);
    /* drag a dot: it follows the pointer, the graph wakes up, then settles again */
    cui_vec2 p0 = pos(ui, 0);
    cui_input_mouse_move(ui, p0.x, p0.y); build(ui, &c);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); build(ui, &c);
    for (int s = 1; s <= 10; s++) { cui_input_mouse_move(ui, p0.x + s * 6, p0.y + s * 3); build(ui, &c); }
    CHECK(c.r.settling);
    cui_vec2 q0 = pos(ui, 0);
    CHECK(fabsf(q0.x - (p0.x + 60)) < 1.5f && fabsf(q0.y - (p0.y + 30)) < 1.5f);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); build(ui, &c);
    CHECK(settle(ui, &c, 600) > 0);
    frames(ui, &c, 1);
    CHECK(!cui_needs_redraw(ui));
    /* the graph changes (a link more, same labels): dots stay about where they were */
    cui_vec2 was[K_N];
    for (int i = 0; i < K_N; i++) was[i] = pos(ui, i);
    static cui_graph_edge more[K_E + 1];
    memcpy(more, k_edges, sizeof k_edges);
    more[K_E].from = 6; more[K_E].to = 0;
    c.edges = more; c.ne = K_E + 1;
    build(ui, &c);
    CHECK(c.r.settling);
    for (int i = 1; i < 6; i++) { cui_vec2 p = pos(ui, i); CHECK(fabsf(p.x - was[i].x) < 4 && fabsf(p.y - was[i].y) < 4); }
    CHECK(settle(ui, &c, 600) > 0);
    /* a filter only fades: it does not move or wake anything */
    c.filter = "re";
    frames(ui, &c, 2);
    CHECK(!c.r.settling);
    c.filter = NULL;
    /* given settled places, it starts settled */
    float xy[2 * K_N] = { 0 };
    cui_link_graph_layout(xy, K_N, k_edges, K_E, 0);
    c.edges = k_edges; c.ne = K_E; c.start = xy;
    build(ui, &c);
    CHECK(!c.r.settling);
    /* empty */
    c.n = 0; c.ne = 0; c.start = NULL;
    frames(ui, &c, 2);
    CHECK(!c.r.settling);
    CHECK_EQ(c.r.hovered, -1);
    cui_destroy(ui);
}

int main(void) {
    g_sw = cui_sw_create();
    test_layout();
    test_big();
    test_component();
    cui_sw_destroy(g_sw);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
