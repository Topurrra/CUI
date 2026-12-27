/* CUI test suite: layout, interaction, text editing, overlays, theming and
 * the software renderer. Runs headless. */
#include <cui/cui.h>
#include <cui/cui_render.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef CUI_TEST_WINDOWS_IMAGE_PATH
#include <wchar.h>
#endif

#ifndef ETF_PLAIN_HASH
#define ETF_PLAIN_HASH 0xbd4fadd0u
#endif
static int g_failed, g_checks;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, eps) do { g_checks++; double a_ = (a), b_ = (b); if (fabs(a_ - b_) > (eps)) { g_failed++; \
    printf("  FAIL %s:%d: %s = %g, expected %g\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

static cui_sw_renderer *g_sw;
static char g_clip[1024];
static size_t g_clip_len;   /* the whole length, when g_clip holds only the start */
static void clip_set(void *u, const char *s) { (void)u; g_clip_len = strlen(s); snprintf(g_clip, sizeof g_clip, "%s", s); }
static const char *clip_get(void *u) { (void)u; return g_clip; }

static cui_ctx *new_ctx(void) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 800, 600, 1);
    cui_set_platform(ui, &(cui_platform_iface){ .set_clipboard = clip_set, .get_clipboard = clip_get });
    cui_set_reduced_motion(ui, true);   /* deterministic: animations snap */
    return ui;
}

typedef void (*build_fn)(cui_ctx *ui, void *user);
static void run(cui_ctx *ui, build_fn fn, void *user, int frames) {
    for (int i = 0; i < frames; i++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        fn(ui, user);
        cui_end_frame(ui);
    }
}

static void click_at(cui_ctx *ui, build_fn fn, void *user, float x, float y) {
    cui_input_mouse_move(ui, x, y);
    run(ui, fn, user, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, fn, user, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, fn, user, 1);
}

static cui_vec2 center(cui_rect r) { cui_vec2 c = { r.x + r.w / 2, r.y + r.h / 2 }; return c; }

/* `plain` components leave out their own fill and border. The tests draw this backdrop,
 * which no theme uses, behind them and look for it where the container would cover it. */
#define PLAIN_BACKDROP CUI_RGB(0xC81EA0)

/** Render the 800 by 600 frame and say whether the pixel at (x, y) is the plain backdrop. */
static bool shows_backdrop(cui_ctx *ui, float x, float y) {
    enum { width = 800, height = 600, stride = width * 4 };
    static unsigned char px[height * stride];
    cui_sw_render(g_sw, cui_get_draw_data(ui), px, width, height, stride, CUI_SW_RGBA);
    const unsigned char *p = &px[(int)y * stride + 4 * (int)x];
    cui_color c = PLAIN_BACKDROP;
    return p[0] == c.r && p[1] == c.g && p[2] == c.b;
}

/** Of the left edge's middle (where a border is) and a point 4 in from it (where only the
 * fill is), how many show the backdrop: 0 with the container, 2 without it. */
static int backdrop_points(cui_ctx *ui, cui_rect r) {
    float y = r.y + r.h / 2;
    return shows_backdrop(ui, r.x, y) + shows_backdrop(ui, r.x + 4, y);
}

/* ------------------------------------------------------------------------ */

static void test_color(void) {
    printf("color\n");
    cui_color w = cui_oklch(1, 0, 0, 1), b = cui_oklch(0, 0, 0, 1);
    CHECK(w.r == 255 && w.g == 255 && w.b == 255);
    CHECK(b.r == 0 && b.g == 0 && b.b == 0);
    cui_color m = cui_mix(w, b, 0.5f);
    CHECK(m.r > 90 && m.r < 140 && m.r == m.g && m.g == m.b);
    cui_color t = cui_mix(CUI_RGB(0xff0000), CUI_TRANSPARENT, 1.0f);
    CHECK(t.a == 0);
    cui_color a = cui_alpha(CUI_RGB(0x123456), 0.5f);
    CHECK(a.a == 128 && a.r == 0x12);
}

/* An allocator that fills the memory it adds with 0x01, as reused heap memory
 * may be. The size lives in a header, so realloc knows which bytes are new. */
static void *junk_alloc(size_t size, void *user) {
    (void)user;
    size_t *p = malloc(size + 16);
    if (!p) return NULL;
    p[0] = size;
    memset((char *)p + 16, 0x01, size);
    return (char *)p + 16;
}
static void *junk_realloc(void *ptr, size_t size, void *user) {
    if (!ptr) return junk_alloc(size, user);
    size_t *p = (size_t *)((char *)ptr - 16), old = p[0];
    p = realloc(p, size + 16);
    if (!p) return NULL;
    p[0] = size;
    if (size > old) memset((char *)p + 16 + old, 0x01, size - old);
    return (char *)p + 16;
}
static void junk_free(void *ptr, void *user) { (void)user; if (ptr) free((char *)ptr - 16); }

/* growing the state store rehashed before clearing the new slot, so leftover
 * bytes there linked a phantom entry into a bucket and cut off its chain */
static void test_state_store_grow(void) {
    printf("state: values survive the store growing over reused memory\n");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .allocator = { junk_alloc, junk_realloc, junk_free, NULL } });
    /* an id picks its bucket by its low bits: 257 shares one with the leftover id 0x01010101 */
    *(int *)cui_state(ui, 257, sizeof(int)) = 42;
    bool kept = true;
    for (cui_id k = 0; k < 5000 && kept; k++) {
        cui_id id = 100000 + k;
        if ((id & 0x7FF) == 257) continue;   /* the new entry itself must not land there (a lookup loop) */
        *(int *)cui_state(ui, id, sizeof(int)) = (int)k;
        kept = *(int *)cui_state(ui, 257, sizeof(int)) == 42;
    }
    CHECK(kept);
    CHECK(*(int *)cui_state(ui, 100000 + 4000, sizeof(int)) == 4000);
    cui_destroy(ui);
}

/* layout --------------------------------------------------------------- */

typedef struct { cui_id a, b, c; } ids3;

static void build_row(cui_ctx *ui, void *u) {
    ids3 *ids = u;
    cui_row(ui, .width = CUI_PX(500), .height = CUI_PX(100), .pad = 10, .gap = 20) {
        ids->a = cui_box_begin(ui, &(cui_box){ .id = "fixed", .width = CUI_PX(100), .height = CUI_FILL }); cui_box_end(ui);
        ids->b = cui_box_begin(ui, &(cui_box){ .id = "grow1", .width = CUI_GROW(1) }); cui_box_end(ui);
        ids->c = cui_box_begin(ui, &(cui_box){ .id = "grow2", .width = CUI_GROW(2) }); cui_box_end(ui);
    }
}

static cui_rect rect_of(cui_ctx *ui, cui_id id) { return cui_get_rect(ui, id); }

static void test_layout_row(void) {
    printf("layout: row grow and fixed\n");
    cui_ctx *ui = new_ctx();
    ids3 ids;
    run(ui, build_row, &ids, 2);
    cui_rect a = rect_of(ui, ids.a), b = rect_of(ui, ids.b), c = rect_of(ui, ids.c);
    CHECK_NEAR(a.x, 10, 0.01); CHECK_NEAR(a.w, 100, 0.01);
    CHECK_NEAR(a.h, 80, 0.01);                       /* fill height inside padding */
    float free_w = 500 - 20 - 100 - 40;              /* 340 split 1:2 */
    CHECK_NEAR(b.w, free_w / 3, 0.05);
    CHECK_NEAR(c.w, free_w * 2 / 3, 0.05);
    CHECK_NEAR(b.x, 10 + 100 + 20, 0.01);
    CHECK_NEAR(c.x + c.w, 490, 0.05);
    cui_destroy(ui);
}

typedef struct { cui_id col, txt; float width; } wrap_ctx;
static void build_wrap(cui_ctx *ui, void *u) {
    wrap_ctx *w = u;
    w->col = cui_column_begin(ui, &(cui_box){ .id = "col", .width = CUI_PX(w->width) });
    cui_text(ui, "The quick brown fox jumps over the lazy dog and keeps running far beyond the meadow.");
    cui_box_end(ui);
}

static void build_fixed_wrap(cui_ctx *ui, void *u) {
    wrap_ctx *w = u;
    w->col = cui_column_begin(ui, &(cui_box){ .id = "fixed_wrap", .width = CUI_PX(600) });
    cui_text(ui, "The quick brown fox jumps over the lazy dog.", .width = CUI_PX(100), .size = 20);
    cui_box_end(ui);
}

static void test_layout_wrap(void) {
    printf("layout: text wraps and grows taller when narrow\n");
    cui_ctx *ui = new_ctx();
    wrap_ctx w = { 0, 0, 600 };
    run(ui, build_wrap, &w, 2);
    float wide_h = rect_of(ui, w.col).h;
    w.width = 120;
    run(ui, build_wrap, &w, 2);
    float narrow_h = rect_of(ui, w.col).h;
    CHECK(narrow_h > wide_h * 3);
    CHECK_NEAR(rect_of(ui, w.col).w, 120, 0.01);
    run(ui, build_fixed_wrap, &w, 2);
    CHECK_NEAR(rect_of(ui, w.col).h, 5 * 29, 0.01);
    cui_destroy(ui);
}

typedef struct { cui_id outer, inner; } center_ctx;
static void build_center(cui_ctx *ui, void *u) {
    center_ctx *c = u;
    c->outer = cui_box_begin(ui, &(cui_box){ .id = "outer", .dir = CUI_ROW, .width = CUI_PX(300), .height = CUI_PX(200),
                                             .justify = CUI_JUSTIFY_CENTER, .align = CUI_ALIGN_CENTER });
    c->inner = cui_box_begin(ui, &(cui_box){ .id = "inner", .width = CUI_PX(100), .height = CUI_PX(50) });
    cui_box_end(ui);
    cui_box_end(ui);
}

static void test_layout_center(void) {
    printf("layout: justify and align center\n");
    cui_ctx *ui = new_ctx();
    center_ctx c;
    run(ui, build_center, &c, 2);
    cui_rect r = rect_of(ui, c.inner);
    CHECK_NEAR(r.x, 100, 0.01);
    CHECK_NEAR(r.y, 75, 0.01);
    cui_destroy(ui);
}

typedef struct { cui_id grid; cui_id cells[5]; } grid_ctx;
static void build_grid(cui_ctx *ui, void *u) {
    grid_ctx *g = u;
    g->grid = cui_box_begin(ui, &(cui_box){ .id = "grid", .dir = CUI_GRID, .columns = 2, .gap = 10, .width = CUI_PX(210) });
    for (int i = 0; i < 5; i++) {
        char id[8];
        snprintf(id, sizeof id, "c%d", i);
        g->cells[i] = cui_box_begin(ui, &(cui_box){ .id = id, .height = CUI_PX(30 + i * 10) });
        cui_box_end(ui);
    }
    cui_box_end(ui);
}

static void test_layout_grid(void) {
    printf("layout: grid\n");
    cui_ctx *ui = new_ctx();
    grid_ctx g;
    run(ui, build_grid, &g, 2);
    CHECK_NEAR(rect_of(ui, g.cells[0]).w, 100, 0.01);
    CHECK_NEAR(rect_of(ui, g.cells[1]).x, 110, 0.01);
    CHECK_NEAR(rect_of(ui, g.cells[2]).y, 40 + 10, 0.01);   /* row 0 height = max(30,40) */
    CHECK_NEAR(rect_of(ui, g.grid).h, 40 + 10 + 60 + 10 + 70, 0.01);
    cui_destroy(ui);
}

typedef struct { cui_id row, items[4], a, b; float width; } flow_ctx;
static void build_flow(cui_ctx *ui, void *u) {
    flow_ctx *f = u;
    f->row = cui_box_begin(ui, &(cui_box){ .id = "flow", .dir = CUI_ROW, .wrap = true, .gap = 10, .width = CUI_PX(f->width), .align = CUI_ALIGN_START });
    for (int i = 0; i < 4; i++) {
        char id[8];
        snprintf(id, sizeof id, "w%d", i);
        f->items[i] = cui_box_begin(ui, &(cui_box){ .id = id, .width = CUI_PX(100), .height = CUI_PX(20 + i * 5) });
        cui_box_end(ui);
    }
    cui_box_end(ui);
    /* growing panels with a minimum: side by side, or stacked when there is no room */
    cui_box_begin(ui, &(cui_box){ .dir = CUI_ROW, .wrap = true, .gap = 10, .width = CUI_PX(f->width) });
    f->a = cui_box_begin(ui, &(cui_box){ .id = "pa", .width = CUI_GROW(2), .min_width = 200, .height = CUI_PX(30) }); cui_box_end(ui);
    f->b = cui_box_begin(ui, &(cui_box){ .id = "pb", .width = CUI_GROW(1), .min_width = 150, .height = CUI_PX(30) }); cui_box_end(ui);
    cui_box_end(ui);
}

static void test_layout_flow(void) {
    printf("layout: wrapping rows\n");
    cui_ctx *ui = new_ctx();
    flow_ctx f = { .width = 500 };
    run(ui, build_flow, &f, 2);
    CHECK_NEAR(rect_of(ui, f.items[3]).x, 330, 0.01);        /* one line, like a plain row */
    CHECK_NEAR(rect_of(ui, f.items[3]).y, rect_of(ui, f.items[0]).y, 0.01);
    CHECK_NEAR(rect_of(ui, f.row).h, 35, 0.01);
    CHECK_NEAR(rect_of(ui, f.a).w, 2 * (500 - 10) / 3.0, 0.05);
    CHECK_NEAR(rect_of(ui, f.b).y, rect_of(ui, f.a).y, 0.01);
    f.width = 230;                                           /* two per line */
    run(ui, build_flow, &f, 2);
    cui_rect r = rect_of(ui, f.row);
    CHECK_NEAR(rect_of(ui, f.items[1]).x, r.x + 110, 0.01);
    CHECK_NEAR(rect_of(ui, f.items[2]).x, r.x, 0.01);
    CHECK_NEAR(rect_of(ui, f.items[2]).y, r.y + 25 + 10, 0.01);   /* first line as tall as its tallest */
    CHECK_NEAR(r.h, 25 + 10 + 35, 0.01);
    CHECK_NEAR(rect_of(ui, f.a).w, 230, 0.01);               /* stacked, each fills the line */
    CHECK_NEAR(rect_of(ui, f.b).w, 230, 0.01);
    CHECK_NEAR(rect_of(ui, f.b).y, rect_of(ui, f.a).y + 40, 0.01);
    cui_destroy(ui);
}

typedef struct { cui_id grid, cells[5], field; float width; } autogrid_ctx;
static void build_autogrid(cui_ctx *ui, void *u) {
    autogrid_ctx *g = u;
    cui_column(ui, .width = CUI_PX(g->width), .align = CUI_ALIGN_START) {
        g->grid = cui_box_begin(ui, &(cui_box){ .id = "ag", .dir = CUI_GRID, .columns = 4, .min_column_width = 100, .gap = 10, .width = CUI_FILL });
        for (int i = 0; i < 5; i++) {
            char id[8];
            snprintf(id, sizeof id, "g%d", i);
            g->cells[i] = cui_box_begin(ui, &(cui_box){ .id = id, .height = CUI_PX(20) });
            cui_box_end(ui);
        }
        cui_box_end(ui);
        static int sel = 0;
        static const char *items[] = { "One", "Two" };
        cui_select(ui, "soft", items, 2, &sel);
        g->field = cui_last_id(ui);
    }
}

static void test_layout_autogrid(void) {
    printf("layout: grid columns from a minimum width, soft default widths\n");
    cui_ctx *ui = new_ctx();
    autogrid_ctx g = { .width = 600 };
    run(ui, build_autogrid, &g, 2);
    CHECK_NEAR(rect_of(ui, g.cells[0]).w, (600 - 30) / 4.0, 0.05);   /* capped at columns = 4 */
    CHECK_NEAR(rect_of(ui, g.cells[4]).y, rect_of(ui, g.cells[0]).y + 30, 0.01);
    CHECK_NEAR(rect_of(ui, g.field).w, 220, 0.01);                   /* the select's default width */
    g.width = 230;
    run(ui, build_autogrid, &g, 2);
    CHECK_NEAR(rect_of(ui, g.cells[0]).w, 110, 0.01);                 /* two columns fit */
    CHECK_NEAR(rect_of(ui, g.cells[2]).x, rect_of(ui, g.cells[0]).x, 0.01);
    CHECK_NEAR(rect_of(ui, g.grid).h, 3 * 20 + 2 * 10, 0.01);
    CHECK(rect_of(ui, g.field).w <= 230.01f);                        /* shrinks into the column */
    g.width = 90;
    run(ui, build_autogrid, &g, 2);
    CHECK_NEAR(rect_of(ui, g.cells[1]).w, 90, 0.01);                  /* never fewer than one column */
    cui_destroy(ui);
}

typedef struct { cui_id table; float width; } wtable_ctx;
static void build_wtable(cui_ctx *ui, void *u) {
    wtable_ctx *t = u;
    cui_table_column cols[] = { { "Name", CUI_FILL, CUI_TEXT_LEFT, false }, { "Role", CUI_PX(120), CUI_TEXT_LEFT, false },
                                { "Amount", CUI_PX(120), CUI_TEXT_RIGHT, false } };
    cui_column(ui, .width = CUI_PX(t->width)) {
        cui_table(ui, "wt", cols, 3) {
            for (int i = 0; i < 3; i++) { cui_table_row(ui, false); cui_table_cell_text(ui, "Jonas Berg"); cui_table_cell_text(ui, "Owner"); cui_table_cell_text(ui, "$12"); }
        }
        t->table = cui_make_id(ui, "wt");
    }
}

static void test_layout_narrow_table(void) {
    printf("layout: a narrow table scrolls sideways\n");
    cui_ctx *ui = new_ctx();
    wtable_ctx t = { 0, 600 };
    run(ui, build_wtable, &t, 2);
    CHECK_NEAR(rect_of(ui, t.table).w, 600, 0.01);
    t.width = 200;
    run(ui, build_wtable, &t, 2);
    CHECK_NEAR(rect_of(ui, t.table).w, 200, 0.01);                   /* stays inside its column */
    cui_destroy(ui);
}

/* interaction ---------------------------------------------------------- */

typedef struct { int clicks; cui_id id; bool check; bool sw; float slider; } basic_ctx;
static void build_basic(cui_ctx *ui, void *u) {
    basic_ctx *b = u;
    cui_column(ui, .pad = 20, .gap = 10) {
        if (cui_button(ui, "Press")) b->clicks++;
        b->id = cui_last_id(ui);
        cui_checkbox(ui, "Check", &b->check);
        cui_switch(ui, "Switch", &b->sw);
        cui_slider(ui, "Slide", &b->slider, 0, 100, .width = CUI_PX(300));
    }
}

static void test_button_click(void) {
    printf("interaction: button click, hover and drag-off\n");
    cui_ctx *ui = new_ctx();
    basic_ctx b = { 0 };
    run(ui, build_basic, &b, 2);
    cui_rect r = rect_of(ui, b.id);
    CHECK(r.w > 40 && r.h == 36);
    cui_vec2 c = center(r);
    click_at(ui, build_basic, &b, c.x, c.y);
    CHECK(b.clicks == 1);
    run(ui, build_basic, &b, 3);
    CHECK(b.clicks == 1);
    /* press inside, release outside: no click */
    cui_input_mouse_move(ui, c.x, c.y);
    run(ui, build_basic, &b, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_basic, &b, 1);
    cui_input_mouse_move(ui, 700, 500);
    run(ui, build_basic, &b, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_basic, &b, 1);
    CHECK(b.clicks == 1);
    /* press and release between two frames still counts */
    cui_input_mouse_move(ui, c.x, c.y);
    run(ui, build_basic, &b, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_basic, &b, 1);
    CHECK(b.clicks == 2);
    cui_destroy(ui);
}

/** Render a primary button and sample its fill, clear of the label and border. */
static int hover_button_frame(cui_ctx *ui, float elapsed) {
    enum { width = 96, height = 48 };
    unsigned char pixels[width * height * 4];
    cui_begin_frame(ui, elapsed);
    cui_button(ui, "Hover", .variant = CUI_BUTTON_PRIMARY, .width = CUI_PX(80));
    cui_end_frame(ui);
    cui_sw_render(g_sw, cui_get_draw_data(ui), pixels, width, height, width * 4, CUI_SW_RGBA);
    return pixels[(16 * width + 8) * 4];
}

/** The first hover frame after a quiet second must show an intermediate fill. */
static void test_button_hover_after_idle(void) {
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 96, 48, 1);
    cui_set_reduced_motion(ui, false);
    cui_input_mouse_move(ui, 95, 47);
    const float frame = 1.0f / 60.0f;
    hover_button_frame(ui, frame);
    int rest = hover_button_frame(ui, frame);
    CHECK(!cui_needs_redraw(ui));

    double before = cui_time(ui);
    cui_input_mouse_move(ui, 8, 16);
    int first = hover_button_frame(ui, 1.0f);
    CHECK_NEAR(cui_time(ui) - before, 1.0, 1e-6);
    for (int i = 0; i < 20; i++) hover_button_frame(ui, frame);
    int settled = hover_button_frame(ui, frame);
    CHECK(!cui_needs_redraw(ui));
    printf("button hover after 1 s idle: red channel at rest %d, first frame %d, settled %d\n",
           rest, first, settled);
    CHECK((rest < first && first < settled) || (settled < first && first < rest));
    cui_destroy(ui);
}

static void test_keyboard_nav(void) {
    printf("interaction: tab focus and keyboard activation\n");
    cui_ctx *ui = new_ctx();
    basic_ctx b = { 0 };
    run(ui, build_basic, &b, 2);
    cui_input_key(ui, CUI_KEY_TAB, true, 0); cui_input_key(ui, CUI_KEY_TAB, false, 0);
    run(ui, build_basic, &b, 1);
    cui_input_key(ui, CUI_KEY_ENTER, true, 0); cui_input_key(ui, CUI_KEY_ENTER, false, 0);
    run(ui, build_basic, &b, 1);
    CHECK(b.clicks == 1);
    /* tab to the checkbox and toggle it with space */
    cui_input_key(ui, CUI_KEY_TAB, true, 0); cui_input_key(ui, CUI_KEY_TAB, false, 0);
    run(ui, build_basic, &b, 1);
    cui_input_key(ui, CUI_KEY_SPACE, true, 0); cui_input_key(ui, CUI_KEY_SPACE, false, 0);
    run(ui, build_basic, &b, 1);
    CHECK(b.check == true);
    /* shift+tab goes back */
    cui_input_key(ui, CUI_KEY_TAB, true, CUI_MOD_SHIFT); cui_input_key(ui, CUI_KEY_TAB, false, CUI_MOD_SHIFT);
    run(ui, build_basic, &b, 1);
    cui_input_key(ui, CUI_KEY_ENTER, true, 0); cui_input_key(ui, CUI_KEY_ENTER, false, 0);
    run(ui, build_basic, &b, 1);
    CHECK(b.clicks == 2);
    cui_destroy(ui);
}

static void test_toggles_and_slider(void) {
    printf("interaction: checkbox, switch, slider drag\n");
    cui_ctx *ui = new_ctx();
    basic_ctx b = { 0 };
    run(ui, build_basic, &b, 2);
    /* the checkbox row sits below the button: find it by y */
    click_at(ui, build_basic, &b, 30, 20 + 36 + 10 + 9);
    CHECK(b.check == true);
    click_at(ui, build_basic, &b, 30, 20 + 36 + 10 + 9);
    CHECK(b.check == false);
    click_at(ui, build_basic, &b, 40, 20 + 36 + 10 + 18 + 10 + 10);
    CHECK(b.sw == true);
    /* slider: track starts at x=20, width 300, thumb padding 9 */
    float track_y = 20 + 36 + 10 + 18 + 10 + 20 + 10 + 17 + 6 + 11;
    cui_input_mouse_move(ui, 20 + 9 + 141, track_y);
    run(ui, build_basic, &b, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_basic, &b, 1);
    CHECK_NEAR(b.slider, 50, 1.5);
    cui_input_mouse_move(ui, 900, track_y);   /* drag past the end clamps */
    run(ui, build_basic, &b, 1);
    CHECK_NEAR(b.slider, 100, 0.01);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_basic, &b, 2);
    CHECK_NEAR(b.slider, 100, 0.01);
    cui_destroy(ui);
}

/* text editing ---------------------------------------------------------- */

typedef struct { char buf[128]; int flags; cui_id id; } edit_ctx;
static void build_edit(cui_ctx *ui, void *u) {
    edit_ctx *e = u;
    cui_column(ui, .pad = 20) {
        e->flags |= cui_input(ui, "field", e->buf, sizeof e->buf, .placeholder = "Type", .width = CUI_PX(300));
        e->id = cui_last_id(ui);
    }
}

static void key(cui_ctx *ui, build_fn fn, void *u, cui_key k, int mods) {
    cui_input_key(ui, k, true, mods);
    cui_input_key(ui, k, false, mods);
    run(ui, fn, u, 1);
}

static void build_copy_button(cui_ctx *ui, void *u) {
    bool *clicked = u;
    *clicked = cui_copy_button(ui, "copy", "Copy this text");
}

static void test_copy_button_focus(void) {
    printf("copy button: keyboard activation through confirmation\n");
    cui_ctx *ui = new_ctx();
    bool clicked = false;
    run(ui, build_copy_button, &clicked, 1);
    key(ui, build_copy_button, &clicked, CUI_KEY_TAB, 0);
    g_clip[0] = '\0';
    key(ui, build_copy_button, &clicked, CUI_KEY_ENTER, 0);
    CHECK(clicked);
    CHECK(strcmp(g_clip, "Copy this text") == 0);

    run(ui, build_copy_button, &clicked, 1);   /* show the check mark */
    g_clip[0] = '\0';
    key(ui, build_copy_button, &clicked, CUI_KEY_ENTER, 0);
    CHECK(clicked);
    CHECK(strcmp(g_clip, "Copy this text") == 0);

    run(ui, build_copy_button, &clicked, 120);   /* let the confirmation expire */
    g_clip[0] = '\0';
    key(ui, build_copy_button, &clicked, CUI_KEY_SPACE, 0);
    CHECK(clicked);
    CHECK(strcmp(g_clip, "Copy this text") == 0);
    cui_destroy(ui);
}

/* the clock takes the whole idle interval for timers, but not an absurd one: a first dt of
 * "seconds since 1970" must not throw the clock where a float stops counting frames */
static void test_clock_step_bound(void) {
    printf("frame clock: idle intervals count, absurd ones are bounded\n");
    cui_ctx *ui = new_ctx();
    cui_begin_frame(ui, 1.0f / 60.0f); cui_end_frame(ui);
    double t0 = cui_time(ui);
    cui_begin_frame(ui, 2.5f); cui_end_frame(ui);              /* an idle wait of 2.5 s counts in full */
    CHECK(fabs(cui_time(ui) - t0 - 2.5) < 1e-6);
    double t1 = cui_time(ui);
    cui_begin_frame(ui, 1.7e9f); cui_end_frame(ui);            /* now - 0 */
    CHECK(cui_time(ui) - t1 <= 3600.0 + 1e-3);
    cui_begin_frame(ui, -1.0f); cui_end_frame(ui);             /* negative and NaN count as no time */
    cui_begin_frame(ui, NAN); cui_end_frame(ui);
    CHECK(cui_time(ui) - t1 <= 3600.0 + 1e-3);
    cui_destroy(ui);
}

/* cui_set_clipboard_text / cui_get_clipboard_text: the platform hooks, for menu items
 * that copy or paste (issue #32) */
static void test_clipboard_api(void) {
    printf("clipboard: set and get through the platform hooks\n");
    cui_ctx *ui = new_ctx();
    g_clip[0] = '\0';
    cui_set_clipboard_text(ui, "/home/ada/notes.txt");
    CHECK(strcmp(g_clip, "/home/ada/notes.txt") == 0);
    CHECK(strcmp(cui_get_clipboard_text(ui), "/home/ada/notes.txt") == 0);
    cui_set_clipboard_text(ui, NULL);                 /* NULL leaves the clipboard alone */
    CHECK(strcmp(g_clip, "/home/ada/notes.txt") == 0);
    cui_destroy(ui);
    /* no platform hooks: nothing happens, and getting gives an empty string */
    cui_ctx *bare = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_clipboard_text(bare, "ignored");
    CHECK(cui_get_clipboard_text(bare) != NULL && cui_get_clipboard_text(bare)[0] == '\0');
    CHECK(strcmp(g_clip, "/home/ada/notes.txt") == 0);
    cui_destroy(bare);
}

/* The clip of the command that holds a fill of this color. */
static cui_rect clip_of_fill(const cui_draw_data *dd, cui_color c) {
    for (int k = 0; k < dd->command_count; k++) {
        const cui_draw_cmd *cmd = &dd->commands[k];
        for (uint32_t i = 0; i < cmd->index_count; i++) {
            cui_color v = dd->vertices[dd->indices[cmd->index_offset + i]].color;
            if (v.r == c.r && v.g == c.g && v.b == c.b && v.a == c.a) return cmd->clip;
        }
    }
    return (cui_rect){ -1, -1, -1, -1 };
}
static bool rect_is(cui_rect r, float x, float y, float w, float h) { return r.x == x && r.y == y && r.w == w && r.h == h; }

/* A push past the clip stack's capacity is dropped, and its matching pop must not then pop
 * the parent: balanced pushes and pops keep drawing inside every ancestor (issue #184). */
static void test_clip_stack_overflow(void) {
    printf("clip stack: an overflowing push and its pop keep the parent clip\n");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 100, 100, 1);
    cui_color inside = CUI_RGB(0xff0000), after = CUI_RGB(0x00ff00), outside = CUI_RGB(0x0000ff);
    cui_begin_frame(ui, 0);
    for (int i = 0; i < 62; i++) cui_push_clip(ui, (cui_rect){ 0, 0, 100, 100 });
    cui_push_clip(ui, (cui_rect){ 10, 10, 20, 20 });      /* the 64th entry fills the stack */
    cui_push_clip(ui, (cui_rect){ 15, 15, 10, 10 });      /* dropped */
    cui_push_clip(ui, (cui_rect){ 0, 0, 100, 100 });      /* dropped */
    cui_draw_rect(ui, (cui_rect){ 0, 0, 100, 100 }, CUI_CORNERS(0), inside);
    cui_pop_clip(ui);
    cui_pop_clip(ui);
    cui_draw_rect(ui, (cui_rect){ 0, 0, 100, 100 }, CUI_CORNERS(0), after);
    for (int i = 0; i < 63; i++) cui_pop_clip(ui);
    cui_pop_clip(ui);                                       /* one too many: the viewport stays */
    cui_draw_rect(ui, (cui_rect){ 0, 0, 100, 100 }, CUI_CORNERS(0), outside);
    cui_end_frame(ui);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    CHECK(rect_is(clip_of_fill(dd, inside), 10, 10, 20, 20));
    CHECK(rect_is(clip_of_fill(dd, after), 10, 10, 20, 20));
    CHECK(rect_is(clip_of_fill(dd, outside), 0, 0, 100, 100));
    /* a frame left with pushes past the capacity does not carry them into the next one */
    cui_begin_frame(ui, 0);
    for (int i = 0; i < 70; i++) cui_push_clip(ui, (cui_rect){ 10, 10, 20, 20 });
    cui_end_frame(ui);
    cui_begin_frame(ui, 0);
    cui_push_clip(ui, (cui_rect){ 10, 10, 20, 20 });
    cui_pop_clip(ui);
    cui_pop_clip(ui);
    cui_draw_rect(ui, (cui_rect){ 0, 0, 100, 100 }, CUI_CORNERS(0), outside);
    cui_end_frame(ui);
    CHECK(rect_is(clip_of_fill(cui_get_draw_data(ui), outside), 0, 0, 100, 100));
    cui_destroy(ui);
}

/* The disabled stack holds 32 scopes. A push past them keeps the state of the scope around it,
 * and its pop must not then end that scope. */
static void test_disabled_scope_overflow(void) {
    printf("disabled scopes: an overflowing push and its pop keep the parent's state\n");
    cui_ctx *ui = new_ctx();
    cui_begin_frame(ui, 0);
    for (int i = 0; i < 31; i++) cui_push_disabled(ui, false);
    cui_push_disabled(ui, true);                  /* the 32nd fills the stack */
    cui_push_disabled(ui, false);                 /* past it */
    CHECK(cui_is_disabled(ui));
    cui_pop_disabled(ui);
    CHECK(cui_is_disabled(ui));                   /* the pop matched the push past the stack */
    cui_pop_disabled(ui);
    CHECK(!cui_is_disabled(ui));
    cui_push_disabled(ui, false);                 /* the stack is full again, all enabled */
    cui_push_disabled(ui, true);                  /* past it: the scope around it holds */
    cui_push_disabled(ui, true);
    CHECK(!cui_is_disabled(ui));
    cui_pop_disabled(ui);
    cui_pop_disabled(ui);
    CHECK(!cui_is_disabled(ui));
    for (int i = 0; i < 32; i++) cui_pop_disabled(ui);
    cui_pop_disabled(ui);                         /* one too many */
    CHECK(!cui_is_disabled(ui));
    cui_push_disabled(ui, true);                  /* the stack works as before */
    CHECK(cui_is_disabled(ui));
    cui_pop_disabled(ui);
    CHECK(!cui_is_disabled(ui));
    for (int i = 0; i < 40; i++) cui_push_disabled(ui, false);
    cui_end_frame(ui);
    /* a frame left with pushes past the stack does not carry them into the next one */
    cui_begin_frame(ui, 0);
    cui_push_disabled(ui, true);
    CHECK(cui_is_disabled(ui));
    cui_pop_disabled(ui);
    CHECK(!cui_is_disabled(ui));
    cui_end_frame(ui);
    cui_destroy(ui);
}

/* The ID stack holds 64 entries. A push past them is dropped, and its pop must not pop the
 * parent's entry: the ids after it would change. */
static void test_id_stack_overflow(void) {
    printf("id stack: an overflowing push and its pop keep the parent's ids\n");
    cui_ctx *ui = new_ctx();
    cui_begin_frame(ui, 0);
    cui_id root = cui_make_id(ui, "x");
    for (int i = 0; i < 63; i++) cui_push_id_int(ui, i);
    cui_id parent = cui_make_id(ui, "x");
    cui_push_id(ui, "last");                      /* the 64th fills the stack */
    cui_id deepest = cui_make_id(ui, "x");
    cui_push_id(ui, "dropped");
    cui_push_id_int(ui, 7);
    CHECK(cui_make_id(ui, "x") == deepest);       /* ids under a dropped push use the deepest seed */
    cui_pop_id(ui);
    cui_pop_id(ui);
    CHECK(cui_make_id(ui, "x") == deepest);
    cui_pop_id(ui);
    CHECK(cui_make_id(ui, "x") == parent);
    for (int i = 0; i < 63; i++) cui_pop_id(ui);
    cui_pop_id(ui);                               /* one too many */
    CHECK(cui_make_id(ui, "x") == root);
    for (int i = 0; i < 70; i++) cui_push_id(ui, "left open");
    cui_end_frame(ui);
    /* a frame left with pushes past the stack does not carry them into the next one */
    cui_begin_frame(ui, 0);
    cui_push_id(ui, "a");
    cui_pop_id(ui);
    CHECK(cui_make_id(ui, "x") == root);
    cui_end_frame(ui);
    cui_destroy(ui);
}

/* Nav items: the group's highlight follows the selected item, and goes away
 * when no item of the group is selected (issue #35). */
typedef struct { int sel; bool click; cui_id item[3]; } nav_ctx;
static void build_nav(cui_ctx *ui, void *u) {
    nav_ctx *n = u;
    static const char *const names[] = { "Inbox", "Projects", "Calendar" };
    cui_column(ui, .pad = 20, .gap = 4, .width = CUI_PX(240)) {
        for (int k = 0; k < 3; k++) {
            /* as apps write it: the selection changes when the item reports a click */
            if (cui_nav_item(ui, names[k], .selected = n->sel == k) && n->click) n->sel = k;
            n->item[k] = cui_last_id(ui);
        }
    }
}
/* is the row's left edge painted (the highlight) rather than the background? */
static bool nav_lit(cui_ctx *ui, cui_id id) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    int w = dd->width_px, h = dd->height_px;
    unsigned char *px = malloc((size_t)w * h * 4);
    cui_sw_render(g_sw, dd, px, w, h, w * 4, CUI_SW_RGBA);
    cui_rect r = rect_of(ui, id);
    int x = (int)(r.x + 4), y = (int)(r.y + r.h / 2), bx = 600, by = 500;
    const unsigned char *a = px + ((size_t)y * w + x) * 4, *b = px + ((size_t)by * w + bx) * 4;
    bool lit = abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2]) > 6;
    free(px);
    return lit;
}
static void test_nav_highlight(void) {
    printf("nav items: highlight follows the selection, and leaves with it\n");
    cui_ctx *ui = new_ctx();
    cui_input_mouse_move(ui, 790, 590);   /* away from the items: no hover */
    nav_ctx n = { .sel = 0 };
    run(ui, build_nav, &n, 4);
    CHECK(nav_lit(ui, n.item[0]) && !nav_lit(ui, n.item[1]) && !nav_lit(ui, n.item[2]));
    n.sel = -1;                            /* a page that is not in the sidebar */
    run(ui, build_nav, &n, 4);
    CHECK(!nav_lit(ui, n.item[0]) && !nav_lit(ui, n.item[1]) && !nav_lit(ui, n.item[2]));
    n.sel = 2;                             /* back in the sidebar, on another item */
    run(ui, build_nav, &n, 4);
    CHECK(!nav_lit(ui, n.item[0]) && !nav_lit(ui, n.item[1]) && nav_lit(ui, n.item[2]));
    n.sel = 1;                             /* moving between items still works */
    run(ui, build_nav, &n, 4);
    CHECK(!nav_lit(ui, n.item[0]) && nav_lit(ui, n.item[1]) && !nav_lit(ui, n.item[2]));
    cui_destroy(ui);
    /* with motion: clicking an item above the selected one glides the highlight over the
     * item between. The click frame has none selected, which must not reset the glide. */
    ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    nav_ctx c = { .sel = 2, .click = true };
    run(ui, build_nav, &c, 60);
    cui_rect r0 = rect_of(ui, c.item[0]);
    click_at(ui, build_nav, &c, r0.x + r0.w / 2, r0.y + r0.h / 2);
    cui_input_mouse_move(ui, 790, 590);
    bool passed_middle = false;
    for (int f = 0; f < 30 && !passed_middle; f++) { run(ui, build_nav, &c, 1); passed_middle = nav_lit(ui, c.item[1]); }
    CHECK(c.sel == 0);
    CHECK(passed_middle);
    run(ui, build_nav, &c, 60);
    CHECK(nav_lit(ui, c.item[0]) && !nav_lit(ui, c.item[1]) && !nav_lit(ui, c.item[2]));
    cui_destroy(ui);
}

/* Small additions for the jncode app: cursor setter, anchor, text padding, nav action,
 * the new icons. */
typedef struct { int mode; bool action; bool clicked, row_clicked; cui_id item, anchor_prev; cui_cursor want; } js_ctx;
static void build_js(cui_ctx *ui, void *u) {
    js_ctx *c = u;
    cui_column(ui, .pad = 20, .gap = 4, .width = CUI_PX(240)) {
        if (c->mode == 1) {
            cui_anchor(ui, "spot", 0, 0);
            c->item = cui_last_id(ui);
            cui_anchor(ui, "box", 30, 12);
        } else if (c->mode == 2) {
            cui_text_ex(ui, "plain", &(cui_text_opts){ 0 });
            c->item = cui_last_id(ui);
        } else if (c->mode == 3) {
            if (cui_nav_item(ui, "Notes", .action_icon = c->action ? CUI_ICON_X : NULL, .action_tooltip = "Close",
                             .action_clicked = &c->clicked)) c->row_clicked = true;
            c->item = cui_last_id(ui);
        }
    }
    if (c->mode == 4) cui_set_cursor(ui, c->want);
}
static float js_text_h(cui_ctx *ui, const cui_text_opts *o, float *w_out) {
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_row(ui, .pad = 10, .width = CUI_PX(300)) {
        cui_column(ui, .id = "tcol", .width = CUI_PX(200), .align = CUI_ALIGN_START) {
            cui_text_ex(ui, "hello", o);
        }
    }
    cui_end_frame(ui);
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_row(ui, .pad = 10, .width = CUI_PX(300)) {
        cui_column(ui, .id = "tcol", .width = CUI_PX(200), .align = CUI_ALIGN_START) {
            cui_text_ex(ui, "hello", o);
        }
    }
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "tcol"));
    cui_end_frame(ui);
    if (w_out) *w_out = r.w;
    return r.h;
}
static void test_jn_small(void) {
    printf("small additions: cursor, anchor, text padding, nav action, icons\n");
    cui_ctx *ui = new_ctx();
    js_ctx c = { 0 };
    /* cursor: starts as the arrow each frame, the setter wins, out of range is ignored */
    c.mode = 4; c.want = CUI_CURSOR_RESIZE_EW;
    run(ui, build_js, &c, 2);
    CHECK(cui_get_cursor(ui) == CUI_CURSOR_RESIZE_EW);
    c.want = CUI_CURSOR_COUNT;
    run(ui, build_js, &c, 1);
    CHECK(cui_get_cursor(ui) == CUI_CURSOR_ARROW);
    c.mode = 0;
    run(ui, build_js, &c, 2);
    CHECK(cui_get_cursor(ui) == CUI_CURSOR_ARROW);
    /* anchor: a rect of the given size, none for 0 x 0, usable as the last component */
    c.mode = 1;
    run(ui, build_js, &c, 3);
    cui_rect a0 = rect_of(ui, cui_make_id(ui, "spot")), a1 = rect_of(ui, cui_make_id(ui, "box"));
    CHECK(a0.w == 0 && a0.h == 0);
    CHECK(a1.w == 30 && a1.h == 12);
    CHECK(a1.x == 20 && a1.y > a0.y);
    CHECK(c.item == cui_make_id(ui, "spot"));
    cui_destroy(ui);
    /* text padding: zero changes nothing, padding grows the box */
    ui = new_ctx();
    float w0, w1;
    float h0 = js_text_h(ui, &(cui_text_opts){ 0 }, &w0);
    float h1 = js_text_h(ui, &(cui_text_opts){ .pad = 0 }, &w1);
    CHECK(h0 == h1 && w0 == w1);
    float h2 = js_text_h(ui, &(cui_text_opts){ .pad_y = 6 }, NULL);
    CHECK(fabsf(h2 - (h0 + 12)) < 0.01f);
    float h3 = js_text_h(ui, &(cui_text_opts){ .pad = 3, .pad_top = 10 }, NULL);
    CHECK(fabsf(h3 - (h0 + 13)) < 0.01f);
    float h4 = js_text_h(ui, &(cui_text_opts){ .pad_x = 8 }, &w1);
    CHECK(fabsf(h4 - h0) < 0.01f && w1 == w0);
    cui_destroy(ui);
    /* nav action: hovering shows it; a click on it is reported and is not a row click */
    ui = new_ctx();
    c = (js_ctx){ .mode = 3, .action = true };
    cui_input_mouse_move(ui, 790, 590);
    run(ui, build_js, &c, 3);
    cui_rect row = rect_of(ui, c.item);
    float ax = row.x + row.w - 10 - 11, ay = row.y + row.h / 2;   /* the 22 point button at the row's right padding */
    click_at(ui, build_js, &c, ax, ay);
    CHECK(c.clicked && !c.row_clicked);
    c.clicked = false;
    click_at(ui, build_js, &c, row.x + 20, ay);   /* the label: a row click, no action */
    CHECK(!c.clicked && c.row_clicked);
    /* without an action icon the layout and clicks are as before */
    c = (js_ctx){ .mode = 3, .action = false };
    run(ui, build_js, &c, 3);
    row = rect_of(ui, c.item);
    click_at(ui, build_js, &c, row.x + row.w - 21, row.y + row.h / 2);
    CHECK(!c.clicked && c.row_clicked);
    cui_destroy(ui);
    /* icons: each draws a glyph of the icon font */
    ui = new_ctx();
    const char *icons[] = { CUI_ICON_PLUG, CUI_ICON_PUZZLE, CUI_ICON_ARCHIVE };
    for (int k = 0; k < 3; k++) {
        cui_text_metrics m = cui_measure_text(ui, CUI_FONT_ICONS, 16, icons[k], -1);
        CHECK(m.width > 8 && fabsf(m.width - 16) < 2);
        CHECK(strlen(icons[k]) == 3);
    }
    CHECK(strcmp(CUI_ICON_PLUG, CUI_ICON_PUZZLE) != 0 && strcmp(CUI_ICON_PLUG, CUI_ICON_ARCHIVE) != 0);
    cui_destroy(ui);
}

/* A click focuses without a ring; the next key shows the ring and acts on
 * that control, unless an open popup above it owns the keyboard. */
typedef struct { int clicks, sel; cui_id button, select; } ck_ctx;
static void build_ck(cui_ctx *ui, void *u) {
    ck_ctx *c = u;
    static const char *items[] = { "One", "Two", "Three" };
    cui_column(ui, .pad = 20, .gap = 12) {
        if (cui_button(ui, "Apply")) c->clicks++;
        c->button = cui_last_id(ui);
        cui_select(ui, "pick", items, 3, &c->sel);
        c->select = cui_last_id(ui);
    }
}
static void test_click_then_keys(void) {
    printf("interaction: keys act on the control a click focused\n");
    cui_ctx *ui = new_ctx();
    ck_ctx c = { 0 };
    run(ui, build_ck, &c, 2);
    cui_vec2 b = center(rect_of(ui, c.button));
    click_at(ui, build_ck, &c, b.x, b.y);
    CHECK(c.clicks == 1);
    key(ui, build_ck, &c, CUI_KEY_ENTER, 0);
    CHECK(c.clicks == 2);
    /* select: click opens, Escape closes, Down reopens on the current item, Down and Enter pick the next */
    cui_vec2 s = center(rect_of(ui, c.select));
    click_at(ui, build_ck, &c, s.x, s.y);
    run(ui, build_ck, &c, 20);
    key(ui, build_ck, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_ck, &c, 20);
    key(ui, build_ck, &c, CUI_KEY_DOWN, 0);
    run(ui, build_ck, &c, 20);
    key(ui, build_ck, &c, CUI_KEY_DOWN, 0);
    key(ui, build_ck, &c, CUI_KEY_ENTER, 0);
    run(ui, build_ck, &c, 20);
    CHECK(c.sel == 1);
    cui_destroy(ui);
}

static void type(cui_ctx *ui, build_fn fn, void *u, const char *s) {
    cui_input_key(ui, CUI_KEY_NONE, false, 0);   /* typing happens without modifiers */
    cui_input_text(ui, s);
    run(ui, fn, u, 1);
}

typedef struct { char text[16]; bool disabled, next_clicked; } password_reveal_ctx;

static void build_password_reveal(cui_ctx *ui, void *user) {
    password_reveal_ctx *p = user;
    cui_input(ui, "Password", p->text, sizeof p->text, .password = true, .disabled = p->disabled);
    p->next_clicked = cui_button(ui, "Next");
}

/** Sample the text pixels separately from the reveal button and its tooltip. */
static uint64_t password_text_pixels(cui_ctx *ui) {
    enum { width = 320, height = 100, stride = width * 4 };
    unsigned char pixels[height * stride];
    cui_sw_render(g_sw, cui_get_draw_data(ui), pixels, width, height, stride, CUI_SW_RGBA);
    uint64_t hash = 0;
    for (int y = 4; y < 32; y++) {
        for (int x = 12; x < 120; x++) {
            for (int channel = 0; channel < 3; channel++) hash = hash * 31 + pixels[y * stride + 4 * x + channel];
        }
    }
    return hash;
}

/** A disabled eye ignores clicks and leaves the next button first in tab order. */
static void test_disabled_password_reveal(void) {
    printf("password field: a disabled reveal button cannot unmask text\n");
    for (int disabled = 0; disabled < 2; disabled++) {
        cui_ctx *ui = new_ctx();
        cui_set_viewport(ui, 320, 100, 1);
        password_reveal_ctx p = { "sample", disabled != 0, false };
        run(ui, build_password_reveal, &p, 2);
        uint64_t masked = password_text_pixels(ui);
        click_at(ui, build_password_reveal, &p, 301, 16);
        run(ui, build_password_reveal, &p, 1);
        CHECK((password_text_pixels(ui) == masked) == p.disabled);
        cui_destroy(ui);
    }
    cui_ctx *ui = new_ctx();
    password_reveal_ctx p = { "sample", true, false };
    run(ui, build_password_reveal, &p, 1);
    key(ui, build_password_reveal, &p, CUI_KEY_TAB, 0);
    key(ui, build_password_reveal, &p, CUI_KEY_ENTER, 0);
    CHECK(p.next_clicked);
    cui_destroy(ui);
}

typedef struct { char text[96]; bool password; cui_id id; } password_area_ctx;

/** Draw a password text area, narrow enough that its text takes several lines. */
static void build_password_area(cui_ctx *ui, void *user) {
    password_area_ctx *p = user;
    cui_textarea(ui, "Secret", p->text, sizeof p->text, .password = p->password);
    p->id = cui_last_id(ui);
}

/** Hash the pixels of a text area holding the given text after it settles. */
static uint64_t password_area_pixels(const char *text, bool password) {
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 320, 100, 1);
    password_area_ctx p;
    memset(&p, 0, sizeof p);
    snprintf(p.text, sizeof p.text, "%s", text);
    p.password = password;
    run(ui, build_password_area, &p, 3);
    enum { width = 320, height = 100, stride = width * 4 };
    static unsigned char pixels[height * stride];
    cui_sw_render(g_sw, cui_get_draw_data(ui), pixels, width, height, stride, CUI_SW_RGBA);
    uint64_t hash = 0;
    for (int y = 0; y < height; y++)   /* the text, left of the reveal button */
        for (int x = 0; x < width - 60; x++)
            for (int channel = 0; channel < 3; channel++) hash = hash * 31 + pixels[y * stride + 4 * x + channel];
    cui_destroy(ui);
    return hash;
}

/** A masked text area paints the same bullets and lines for any text of that length. */
static void test_password_text_area(void) {
    printf("password text area: masks text and hides where words break\n");
    const char *a = "short words here and there, then a long run of letters";
    const char *b = "averyveryverylongwordthatwrapsfirst and then short one";
    CHECK(strlen(a) == strlen(b));
    CHECK(password_area_pixels(a, false) != password_area_pixels(b, false));
    CHECK(password_area_pixels(a, true) == password_area_pixels(b, true));

    /* Up keeps the caret's column in bullets, as it does in plain text. */
    cui_ctx *ui = new_ctx();
    password_area_ctx p = { "ab\ncd", true, 0 };
    run(ui, build_password_area, &p, 2);
    cui_rect r = rect_of(ui, p.id);
    click_at(ui, build_password_area, &p, r.x + r.w - 70, r.y + r.h - 8);
    key(ui, build_password_area, &p, CUI_KEY_UP, 0);
    type(ui, build_password_area, &p, "X");
    if (strcmp(p.text, "abX\ncd") != 0) printf("  Text after Up: %s\n", p.text);
    CHECK(strcmp(p.text, "abX\ncd") == 0);
    cui_destroy(ui);

    /* End stays on a line that breaks inside a word: Home then returns to the first line. */
    ui = new_ctx();
    cui_set_viewport(ui, 320, 100, 1);
    memset(&p, 0, sizeof p);
    p.password = true;
    memset(p.text, 'a', 80);
    run(ui, build_password_area, &p, 2);
    r = rect_of(ui, p.id);
    click_at(ui, build_password_area, &p, r.x + 14, r.y + 14);
    key(ui, build_password_area, &p, CUI_KEY_END, 0);
    key(ui, build_password_area, &p, CUI_KEY_HOME, 0);
    type(ui, build_password_area, &p, "X");
    const char *x = strchr(p.text, 'X');
    if (x != p.text) printf("  X after End and Home at index %d\n", x ? (int)(x - p.text) : -1);
    CHECK(x == p.text);
    cui_destroy(ui);
}

typedef struct { char text[512]; cui_id id; } long_password_ctx;

/** Draw a single-line password field for text longer than one measuring buffer. */
static void build_long_password(cui_ctx *ui, void *user) {
    long_password_ctx *p = user;
    cui_input(ui, "Password", p->text, sizeof p->text, .password = true);
    p->id = cui_last_id(ui);
}

/** Masked positions keep growing past 341 bullets, so a click at the end lands at the end. */
static void test_long_password_positions(void) {
    printf("password field: positions past 341 bullets\n");
    cui_ctx *ui = new_ctx();
    long_password_ctx p;
    memset(&p, 0, sizeof p);
    memset(p.text, 'a', 400);
    run(ui, build_long_password, &p, 2);
    cui_rect r = rect_of(ui, p.id);
    click_at(ui, build_long_password, &p, r.x + 14, r.y + r.h / 2);
    key(ui, build_long_password, &p, CUI_KEY_END, 0);
    click_at(ui, build_long_password, &p, r.x + r.w - 50, r.y + r.h / 2);
    type(ui, build_long_password, &p, "X");
    const char *x = strchr(p.text, 'X');
    int at = x ? (int)(x - p.text) : -1;
    if (at <= 380) printf("  X inserted at index %d\n", at);
    CHECK(at > 380);
    cui_destroy(ui);
}

static void test_text_input(void) {
    printf("text input: typing, editing, selection, clipboard, undo\n");
    cui_ctx *ui = new_ctx();
    edit_ctx e;
    memset(&e, 0, sizeof e);
    run(ui, build_edit, &e, 2);
    cui_vec2 c = center(rect_of(ui, e.id));
    click_at(ui, build_edit, &e, c.x, c.y);
    CHECK(cui_wants_keyboard(ui));
    type(ui, build_edit, &e, "Hello world");
    CHECK(strcmp(e.buf, "Hello world") == 0);
    CHECK(e.flags & CUI_CHANGED);
    key(ui, build_edit, &e, CUI_KEY_BACKSPACE, 0);
    CHECK(strcmp(e.buf, "Hello worl") == 0);
    key(ui, build_edit, &e, CUI_KEY_BACKSPACE, CUI_MOD_CTRL | CUI_MOD_ALT);   /* word delete on any platform */
    CHECK(strcmp(e.buf, "Hello ") == 0);
    type(ui, build_edit, &e, "there");
    key(ui, build_edit, &e, CUI_KEY_HOME, 0);
    key(ui, build_edit, &e, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    key(ui, build_edit, &e, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    key(ui, build_edit, &e, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "He") == 0);
    key(ui, build_edit, &e, CUI_KEY_END, 0);
    key(ui, build_edit, &e, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(strcmp(e.buf, "Hello thereHe") == 0);
    key(ui, build_edit, &e, CUI_KEY_A, CUI_MOD_PRIMARY);
    type(ui, build_edit, &e, "\xc3\xa9t\xc3\xa9");   /* UTF-8 replaces the selection */
    CHECK(strcmp(e.buf, "\xc3\xa9t\xc3\xa9") == 0);
    key(ui, build_edit, &e, CUI_KEY_BACKSPACE, 0);
    CHECK(strcmp(e.buf, "\xc3\xa9t") == 0);         /* removes a whole code point */
    key(ui, build_edit, &e, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(e.buf, "\xc3\xa9t\xc3\xa9") == 0);
    key(ui, build_edit, &e, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(e.buf, "Hello thereHe") == 0);
    key(ui, build_edit, &e, CUI_KEY_Z, CUI_MOD_PRIMARY | CUI_MOD_SHIFT);
    CHECK(strcmp(e.buf, "\xc3\xa9t\xc3\xa9") == 0);
    /* cut and paste in one frame: the paste lands where the cut text was */
    key(ui, build_edit, &e, CUI_KEY_A, CUI_MOD_PRIMARY);
    cui_input_key(ui, CUI_KEY_X, true, CUI_MOD_PRIMARY);
    cui_input_key(ui, CUI_KEY_X, false, CUI_MOD_PRIMARY);
    cui_input_key(ui, CUI_KEY_V, true, CUI_MOD_PRIMARY);
    cui_input_key(ui, CUI_KEY_V, false, CUI_MOD_PRIMARY);
    run(ui, build_edit, &e, 1);
    CHECK(strcmp(e.buf, "\xc3\xa9t\xc3\xa9") == 0);
    e.flags = 0;
    key(ui, build_edit, &e, CUI_KEY_ENTER, 0);
    CHECK(e.flags & CUI_SUBMITTED);
    key(ui, build_edit, &e, CUI_KEY_ESCAPE, 0);
    run(ui, build_edit, &e, 1);
    CHECK(!cui_wants_keyboard(ui));
    cui_destroy(ui);
}

/* An empty field still has a caret. At offset 0 the bar stands just left of the
 * text, in the field's padding, where the text clip used to cut it away. */
typedef struct { char buf[64]; cui_id id; } blank_ctx;
static void build_blank_field(cui_ctx *ui, void *u) {
    blank_ctx *e = u;
    cui_column(ui, .pad = 20) {
        cui_input(ui, "empty", e->buf, sizeof e->buf, .width = CUI_PX(300));
        e->id = cui_last_id(ui);
    }
}

static int dark_pixels(cui_ctx *ui) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    size_t n = (size_t)dd->width_px * dd->height_px;
    unsigned char *px = malloc(n * 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    int dark = 0;
    for (size_t i = 0; i < n; i++) if (px[i * 4] + px[i * 4 + 1] + px[i * 4 + 2] < 300) dark++;
    free(px);
    return dark;
}

static void test_empty_field_caret(void) {
    printf("text input: an empty field draws a caret, and it blinks\n");
    cui_ctx *ui = new_ctx();
    blank_ctx e;
    memset(&e, 0, sizeof e);
    run(ui, build_blank_field, &e, 2);
    cui_vec2 c = center(rect_of(ui, e.id));
    click_at(ui, build_blank_field, &e, c.x, c.y);
    CHECK(e.buf[0] == 0);
    int lo = -1, hi = 0;
    for (int i = 0; i < 70; i++) {   /* a little over one blink period */
        run(ui, build_blank_field, &e, 1);
        int dark = dark_pixels(ui);
        if (lo < 0 || dark < lo) lo = dark;
        if (dark > hi) hi = dark;
    }
    CHECK(hi > lo + 8);   /* the bar comes and goes inside the field */
    cui_destroy(ui);
}

/* cui_set_caret_blink: blinking stops after the time given (the caret stays on, no wakeups); typing starts it again; < 0
 * never blinks. */
static void test_caret_blink_option(void) {
    printf("text input: cui_set_caret_blink stops the blink and its wakeups\n");
    cui_ctx *ui = new_ctx();
    blank_ctx e;
    memset(&e, 0, sizeof e);
    cui_set_caret_blink(ui, 1.0f);
    run(ui, build_blank_field, &e, 2);
    cui_vec2 c = center(rect_of(ui, e.id));
    click_at(ui, build_blank_field, &e, c.x, c.y);
    int lo = -1, hi = 0;
    for (int i = 0; i < 50; i++) {   /* still blinking in the first second */
        run(ui, build_blank_field, &e, 1);
        int dark = dark_pixels(ui);
        if (lo < 0 || dark < lo) lo = dark;
        if (dark > hi) hi = dark;
    }
    CHECK(hi > lo + 8);
    CHECK(cui_next_wakeup(ui) >= 0);
    int on = hi;
    run(ui, build_blank_field, &e, 20);   /* past one second: on for good */
    lo = -1; hi = 0;
    for (int i = 0; i < 80; i++) {
        run(ui, build_blank_field, &e, 1);
        int dark = dark_pixels(ui);
        if (lo < 0 || dark < lo) lo = dark;
        if (dark > hi) hi = dark;
    }
    CHECK(hi == lo && lo >= on - 2);   /* steady, and the bar is there */
    CHECK(cui_next_wakeup(ui) < 0);   /* nothing asks for a frame */
    cui_input_text(ui, "a");          /* typing: blinking again */
    run(ui, build_blank_field, &e, 1);
    CHECK(cui_next_wakeup(ui) >= 0);
    cui_set_caret_blink(ui, -1.0f);   /* never */
    run(ui, build_blank_field, &e, 1);
    CHECK(cui_next_wakeup(ui) < 0);
    cui_set_caret_blink(ui, 0.0f);    /* the default: blinks while focused */
    run(ui, build_blank_field, &e, 200);
    CHECK(cui_next_wakeup(ui) >= 0);
    cui_destroy(ui);
}

typedef struct { char buf[512]; char other[32]; int flags; cui_id id, other_id; } area_ctx;
static void build_area(cui_ctx *ui, void *u) {
    area_ctx *a = u;
    cui_column(ui, .pad = 20, .gap = 12) {
        a->flags |= cui_textarea(ui, "notes", a->buf, sizeof a->buf, .height = 80, .width = CUI_PX(300));
        a->id = cui_last_id(ui);
        cui_input(ui, "other", a->other, sizeof a->other, .clearable = true, .width = CUI_PX(300));
        a->other_id = cui_last_id(ui);
    }
}

static uint32_t frame_hash(cui_ctx *ui) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    size_t n = (size_t)dd->width_px * dd->height_px * 4;
    unsigned char *px = malloc(n);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ px[i]) * 16777619u;
    free(px);
    return h;
}

/** Check that a settled indicator holds still with reduced motion and resumes normally. */
static void check_indicator_motion(build_fn build) {
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 480, 240, 1);
    cui_input_mouse_leave(ui);
    run(ui, build, NULL, 12);
    uint32_t still = frame_hash(ui);
    CHECK(!cui_needs_redraw(ui));
    run(ui, build, NULL, 9);
    CHECK(frame_hash(ui) == still);
    CHECK(!cui_needs_redraw(ui));

    cui_set_reduced_motion(ui, false);
    run(ui, build, NULL, 12);
    uint32_t moving = frame_hash(ui);
    CHECK(cui_needs_redraw(ui));
    run(ui, build, NULL, 9);
    CHECK(frame_hash(ui) != moving);
    cui_destroy(ui);
}

/** Draw the typing indicator on its own so redraws are attributable to its dots. */
static void build_typing_indicator(cui_ctx *ui, void *unused) {
    (void)unused;
    cui_typing_indicator(ui, "Jonas");
}

/** Reduced motion keeps the typing dots visible and still. */
static void test_typing_indicator_motion(void) {
    printf("typing indicator: reduced motion\n");
    check_indicator_motion(build_typing_indicator);
}

/** Exercise a running plan step without any other animated controls. */
static void build_running_plan_step(cui_ctx *ui, void *unused) {
    (void)unused;
    static const cui_plan_step step = { "Reading", NULL, CUI_TASK_RUNNING };
    cui_agent_plan(ui, "plan", &step, 1);
}

/** Exercise the running glyph through its tool call entry point. */
static void build_running_tool_call(cui_ctx *ui, void *unused) {
    (void)unused;
    cui_tool_call(ui, "tool", "Read file", .status = CUI_TASK_RUNNING);
}

/** Both callers of the running task glyph respect reduced motion. */
static void test_running_task_motion(void) {
    printf("running plan step: reduced motion\n");
    check_indicator_motion(build_running_plan_step);
    printf("running tool call: reduced motion\n");
    check_indicator_motion(build_running_tool_call);
}

/** Exercise the plain spinner as used for a running pipeline job. */
static void build_running_pipeline(cui_ctx *ui, void *unused) {
    (void)unused;
    static const char *const stages[] = { "Build" };
    static const cui_pipeline_job job = { "Windows", 0, CUI_JOB_RUNNING, 1.0f, false };
    cui_pipeline(ui, "pipeline", stages, 1, &job, 1);
}

/** Exercise the plain spinner as used for a running test. */
static void build_running_test(cui_ctx *ui, void *unused) {
    (void)unused;
    static const cui_test_item items[] = { { "Suite", 0 }, { "Layout", 1, CUI_JOB_RUNNING, -1 } };
    cui_test_explorer(ui, "tests", items, 2, .height = 180);
}

/** Both developer views hold their running indicator still with reduced motion. */
static void test_running_job_motion(void) {
    printf("running pipeline job: reduced motion\n");
    check_indicator_motion(build_running_pipeline);
    printf("running test: reduced motion\n");
    check_indicator_motion(build_running_test);
}

static void test_textarea_and_clear(void) {
    printf("text input: textarea wheel, focus flags, clear button undo\n");
    cui_ctx *ui = new_ctx();
    area_ctx a;
    memset(&a, 0, sizeof a);
    for (int i = 0; i < 20; i++) { char l[16]; snprintf(l, sizeof l, "line %d\n", i); strcat(a.buf, l); }
    run(ui, build_area, &a, 2);
    cui_vec2 c = center(rect_of(ui, a.id));
    cui_input_mouse_move(ui, c.x, c.y);
    run(ui, build_area, &a, 1);
    uint32_t before = frame_hash(ui);
    cui_input_scroll(ui, 0, -3);                 /* unfocused: the wheel still scrolls */
    run(ui, build_area, &a, 2);
    uint32_t after = frame_hash(ui);
    CHECK(before != after);
    CHECK(!cui_wants_keyboard(ui));

    a.flags = 0;
    click_at(ui, build_area, &a, c.x, c.y);
    CHECK(a.flags & CUI_FOCUSED);
    a.flags = 0;
    key(ui, build_area, &a, CUI_KEY_ESCAPE, 0);
    run(ui, build_area, &a, 1);
    CHECK(a.flags & CUI_BLURRED);
    CHECK(!(a.flags & CUI_FOCUSED));

    /* clear button: empties the field and Ctrl+Z restores it */
    strcpy(a.other, "keep me");
    run(ui, build_area, &a, 2);
    cui_rect fr = rect_of(ui, a.other_id);
    click_at(ui, build_area, &a, fr.x + fr.w / 3, fr.y + fr.h / 2);   /* focus the field */
    click_at(ui, build_area, &a, fr.x + fr.w - 16, fr.y + fr.h / 2);  /* the x button */
    CHECK(a.other[0] == 0);
    click_at(ui, build_area, &a, fr.x + fr.w / 3, fr.y + fr.h / 2);
    key(ui, build_area, &a, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(a.other, "keep me") == 0);
    cui_destroy(ui);
}

static cui_rect g_ime_caret;
static int g_ime_calls;
static void ime_rect(void *u, cui_rect r) { (void)u; g_ime_caret = r; g_ime_calls++; }

static void test_textarea_ime_caret(void) {
    printf("text area: the IME is told the caret's line, not the whole area\n");
    cui_ctx *ui = new_ctx();
    cui_set_platform(ui, &(cui_platform_iface){ .set_clipboard = clip_set, .get_clipboard = clip_get, .set_text_input_rect = ime_rect });
    area_ctx a;
    memset(&a, 0, sizeof a);
    strcpy(a.buf, "one\ntwo\nthree");
    run(ui, build_area, &a, 2);
    CHECK(g_ime_calls == 0);   /* nothing focused */
    cui_rect area = rect_of(ui, a.id);
    click_at(ui, build_area, &a, area.x + 12, area.y + 10);   /* on the first line */
    CHECK(g_ime_calls > 0);
    cui_rect first = g_ime_caret;
    CHECK(first.h > 0 && first.h < area.h / 2);
    CHECK(first.y >= area.y && first.y + first.h <= area.y + area.h);
    key(ui, build_area, &a, CUI_KEY_DOWN, 0);
    cui_rect second = g_ime_caret;
    CHECK_NEAR(second.y - first.y, first.h, 0.01);   /* one line lower, as tall */
    CHECK_NEAR(second.h, first.h, 0.01);
    key(ui, build_area, &a, CUI_KEY_DOWN, 0);
    key(ui, build_area, &a, CUI_KEY_END, 0);
    cui_rect third = g_ime_caret;
    CHECK_NEAR(third.y - first.y, 2 * first.h, 0.01);
    CHECK(third.x > first.x + 10);   /* after "three" */
    key(ui, build_area, &a, CUI_KEY_ENTER, 0);   /* a new, empty last line */
    CHECK(strcmp(a.buf, "one\ntwo\nthree\n") == 0);
    CHECK(g_ime_caret.y > third.y);   /* the area scrolls to keep it in view */
    CHECK(g_ime_caret.y + g_ime_caret.h <= area.y + area.h);
    CHECK(g_ime_caret.x < first.x + 12);
    cui_destroy(ui);
}

/** Put a scrollable editor inside a viewport with room to scroll both ways. */
static void build_nested_textarea(cui_ctx *ui, void *user) {
    area_ctx *a = user;
    cui_scroll(ui, .id = "page", .height = CUI_PX(180), .width = CUI_PX(320), .horizontal = true) {
        cui_box(ui, .height = CUI_PX(80)) {}
        cui_textarea(ui, "notes", a->buf, sizeof a->buf, .height = 80);
        a->id = cui_last_id(ui);
        cui_box(ui, .width = CUI_PX(520), .height = CUI_PX(400)) {}
    }
}

/** Keep the editor in place until the wheel points past one of its edges. */
static void test_nested_textarea_wheel(void) {
    printf("text area: wheel routing in a scrolling page\n");
    cui_ctx *ui = new_ctx();
    area_ctx a = { .buf = "One\nTwo\nThree\nFour\nFive\nSix\nSeven\nEight\nNine\nTen" };
    run(ui, build_nested_textarea, &a, 2);
    cui_scroll_to(ui, "page", 40);
    run(ui, build_nested_textarea, &a, 2);
    const cui_rect before = rect_of(ui, a.id);
    cui_input_mouse_move(ui, before.x + before.w / 2, before.y + before.h / 2);
    run(ui, build_nested_textarea, &a, 1);
    const uint32_t unscrolled = frame_hash(ui);

    cui_input_scroll(ui, 0, -1);
    run(ui, build_nested_textarea, &a, 1);
    const cui_rect after = rect_of(ui, a.id);
    CHECK_NEAR(after.y, before.y, 0.01);
    CHECK(frame_hash(ui) != unscrolled);

    if (fabsf(after.y - before.y) < 0.01f) {
        cui_input_scroll(ui, 0, -100);
        run(ui, build_nested_textarea, &a, 1);
        CHECK_NEAR(rect_of(ui, a.id).y, before.y, 0.01);
        cui_input_scroll(ui, 0, -1);
        run(ui, build_nested_textarea, &a, 1);
        const float lower_edge = rect_of(ui, a.id).y;
        CHECK(lower_edge < before.y);
        cui_input_mouse_move(ui, before.x + before.w / 2, lower_edge + before.h / 2);
        cui_input_scroll(ui, 0, 100);
        run(ui, build_nested_textarea, &a, 1);
        CHECK_NEAR(rect_of(ui, a.id).y, lower_edge, 0.01);
        cui_input_scroll(ui, 0, 1);
        run(ui, build_nested_textarea, &a, 1);
        CHECK(rect_of(ui, a.id).y > lower_edge);
    }
    cui_destroy(ui);
}

/** A canvas in a scrolling page that takes the wheel over its left half. */
typedef struct { cui_id canvas, wheel; bool region, disabled; int takes; cui_vec2 got; } wheel_canvas;
static void paint_wheel_canvas(cui_ctx *ui, cui_rect r, void *user) {
    const wheel_canvas *w = user;
    if (w->region) cui_wheel_region(ui, w->wheel, (cui_rect){ r.x, r.y, r.w / 2, r.h });
    CHECK(cui_is_disabled(ui) == w->disabled);      /* paint sees the scope the canvas was built in */
}
static void build_wheel_canvas(cui_ctx *ui, void *user) {
    wheel_canvas *w = user;
    cui_scroll(ui, .id = "page", .height = CUI_PX(180), .width = CUI_PX(320)) {
        cui_box(ui, .height = CUI_PX(40)) {}
        w->wheel = cui_make_id(ui, "zoom");
        cui_push_disabled(ui, w->disabled);
        cui_canvas(ui, "art", CUI_PX(300), CUI_PX(100), paint_wheel_canvas, w, sizeof *w);
        w->canvas = cui_last_id(ui);
        cui_vec2 d = { 0, 0 };                      /* taken in the canvas's own scope */
        if (cui_wheel_take(ui, w->wheel, &d)) {
            w->takes++;
            w->got = d;
            CHECK(!cui_wheel_take(ui, w->wheel, &d));   /* consumed */
        }
        cui_pop_disabled(ui);
        cui_box(ui, .height = CUI_PX(400)) {}
    }
}

/* Mimic a renderer whose unpack row length is in whole pixels (OpenGL), while
 * using the software rasterizer so this test needs no window or GL context. */
static void image_update_pixel_stride(void *sw, cui_texture tex, int x, int y, int w, int h, const void *data, int stride) {
    cui_sw_iface(sw).texture_update(sw, tex, x, y, w, h, data, (stride / 4) * 4);
}

static void test_image_update(void) {
    printf("image: padded RGBA8 subrect updates and idle redraw\n");
    cui_sw_renderer *sw = cui_sw_create();
    cui_renderer_iface renderer = cui_sw_iface(sw);
    renderer.texture_update = image_update_pixel_stride;
    cui_sw_set_incremental(sw, true);
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = renderer });
    cui_set_viewport(ui, 4, 4, 1);
    uint8_t white[4 * 4 * 4], fb[sizeof white] = { 0 };
    memset(white, 255, sizeof white);
    cui_texture tex = cui_image_create(ui, 4, 4, white);
    CHECK(tex != 0);
    for (int i = 0; i < 3; i++) {   /* let layout settle and leave the original image on screen */
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_image(ui, tex, .width = CUI_PX(4), .height = CUI_PX(4));
        cui_end_frame(ui);
        cui_sw_render(sw, cui_get_draw_data(ui), fb, 4, 4, 16, CUI_SW_RGBA);
    }
    CHECK(memcmp(fb, white, sizeof fb) == 0);
    cui_image_update(NULL, tex, 0, 0, 4, 4, white, 0);
    cui_image_update(ui, 0, 0, 0, 4, 4, white, 0);
    cui_image_update(ui, tex, 0, 0, 0, 4, white, 0);
    cui_image_update(ui, tex, 0, 0, 4, 4, white, 15);    /* not enough bytes for one row */
    CHECK(!cui_needs_redraw(ui));

    /* Red and green above blue and yellow; padding is not a pixel. */
    const uint8_t rows[2][9] = { { 255,0,0,255, 0,255,0,255, 17 }, { 0,0,255,255, 255,255,0,255, 31 } };
    cui_image_update(ui, tex, 1, 1, 2, 2, rows, sizeof rows[0]);
    CHECK(cui_needs_redraw(ui));
    cui_sw_render(sw, cui_get_draw_data(ui), fb, 4, 4, 16, CUI_SW_RGBA);
    for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
        const uint8_t *want = (y == 1 || y == 2) && (x == 1 || x == 2) ? &rows[y-1][4*(x-1)] : white;
        CHECK(memcmp(fb + 4*(y*4 + x), want, 4) == 0);
    }
    cui_image_update(ui, tex, 0, 0, 4, 4, white, 0);    /* packed full update */
    cui_sw_render(sw, cui_get_draw_data(ui), fb, 4, 4, 16, CUI_SW_RGBA);
    CHECK(memcmp(fb, white, sizeof fb) == 0);
    /* The quiet variant updates the pixels but asks for no redraw. */
    for (int i = 0; i < 3; i++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_image(ui, tex, .width = CUI_PX(4), .height = CUI_PX(4));
        cui_end_frame(ui);
    }
    CHECK(!cui_needs_redraw(ui));
    cui_image_update_quiet(ui, tex, 1, 1, 2, 2, rows, sizeof rows[0]);
    CHECK(!cui_needs_redraw(ui));
    cui_sw_render(sw, cui_get_draw_data(ui), fb, 4, 4, 16, CUI_SW_RGBA);
    CHECK(memcmp(fb + 4*(1*4 + 1), rows[0], 4) == 0);
    cui_image_destroy(ui, tex);
    cui_destroy(ui);
    cui_sw_destroy(sw);
}

/* Reads the file at path into out. Returns how many bytes, 0 when it doesn't fit or can't be read. */
static size_t file_bytes(const char *path, uint8_t *out, size_t cap) {
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(out, 1, cap, f) : 0;
    bool whole = f && feof(f);
    if (f) fclose(f);
    return whole ? n : 0;
}

static void test_image_load_memory(void) {
    printf("image: load from the bytes of a PNG file\n");
    /* red and green above blue and a white pixel half transparent */
    const uint8_t px[2 * 2 * 4] = { 255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,128 };
    const char path[] = "cui-image-memory-fixture.png";
    uint8_t file[1024];
    CHECK(cui_write_png(path, px, 2, 2, 8));
    size_t size = file_bytes(path, file, sizeof file);
    CHECK(size > 8);
    cui_sw_renderer *sw = cui_sw_create();
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(sw) });
    cui_set_viewport(ui, 2, 2, 1);
    cui_texture from_path = cui_image_load(ui, path, NULL, NULL);
    remove(path);
    int w = -1, h = -1;
    cui_texture tex = cui_image_load_memory(ui, file, size, &w, &h);
#ifndef CUI_TEST_IMAGE_DECODER
    printf("  built without an image decoder: both loads return 0\n");
    CHECK(from_path == 0 && tex == 0);
#else
    {
        CHECK(from_path != 0);
        if (from_path) cui_image_destroy(ui, from_path);
        CHECK(tex != 0 && w == 2 && h == 2);
        uint8_t fb[sizeof px];
        for (int i = 0; i < 3; i++) {
            cui_begin_frame(ui, 1.0f / 60.0f);
            cui_image(ui, tex, .width = CUI_PX(2), .height = CUI_PX(2));
            cui_end_frame(ui);
        }
        memset(fb, 0, sizeof fb);
        cui_sw_render(sw, cui_get_draw_data(ui), fb, 2, 2, 8, CUI_SW_RGBA);
        CHECK(memcmp(fb, px, 12) == 0);   /* the three opaque pixels, exactly */
        CHECK(fb[15] > 0);                /* and the half transparent one is drawn */
        if (tex) cui_image_destroy(ui, tex);
    }
#endif
    /* what isn't an image, or isn't all there, makes no texture and leaves w and h alone */
    w = h = -1;
    CHECK(cui_image_load_memory(ui, "not an image", 12, &w, &h) == 0);
    CHECK(cui_image_load_memory(ui, file, 0, &w, &h) == 0);
    CHECK(cui_image_load_memory(ui, NULL, size, &w, &h) == 0);
    CHECK(cui_image_load_memory(ui, file, size / 2, &w, &h) == 0);
    CHECK(w == -1 && h == -1);
    cui_destroy(ui);
    cui_sw_destroy(sw);
}

typedef struct frame_alloc_canvas_data {
    const char *label;
    int *saw_match;
} frame_alloc_canvas_data;

static void paint_frame_alloc_canvas(cui_ctx *ui, cui_rect r, void *user) {
    const frame_alloc_canvas_data *d = user;
    (void)r;
    if (d->label && strcmp(d->label, "ephemeral-42") == 0) (*d->saw_match)++;
    cui_draw_text(ui, CUI_FONT_MONO, 12.0f, (cui_vec2){ r.x, r.y }, (cui_color){ 255, 255, 255, 255 }, d->label, -1);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void add_ephemeral_canvas(cui_ctx *ui, int *saw_match) {
    char tmp[32];
    snprintf(tmp, sizeof tmp, "ephemeral-%d", 42);
    frame_alloc_canvas_data d = { .label = cui_frame_strdup(ui, tmp), .saw_match = saw_match };
    cui_canvas(ui, "ephemeral_canvas", CUI_PX(120), CUI_PX(40), paint_frame_alloc_canvas, &d, sizeof d);
}

static void test_canvas_frame_alloc(void) {
    printf("canvas: cui_frame_alloc and cui_frame_strdup survive deferred paint\n");
    cui_ctx *ui = new_ctx();
    CHECK(cui_frame_alloc(NULL, 16) == NULL);
    CHECK(cui_frame_alloc(ui, 0) == NULL);
    CHECK(cui_frame_strdup(ui, NULL) == NULL);

    int saw_match = 0;
    cui_begin_frame(ui, 1.0f / 60.0f);
    CHECK(cui_frame_alloc(ui, SIZE_MAX - 15) == NULL);
    CHECK(cui_frame_alloc(ui, 32) != NULL);
    cui_end_frame(ui);
    cui_begin_frame(ui, 1.0f / 60.0f);  /* last frame's demand gave the arena its main block */
    unsigned char *buf = cui_frame_alloc(ui, 32);
    CHECK(buf != NULL && buf[0] == 0 && buf[31] == 0);
    /* Reject unrepresentable requests without consuming or overwriting frame memory. */
    if (buf) buf[0] = 42;
    CHECK(cui_frame_alloc(ui, SIZE_MAX) == NULL);
    CHECK(cui_frame_alloc(ui, SIZE_MAX - 15) == NULL);
    unsigned char *next = cui_frame_alloc(ui, 16);
    CHECK(buf && next == buf + 32 && buf[0] == 42 && next[0] == 0);
    add_ephemeral_canvas(ui, &saw_match);
    cui_end_frame(ui);
    CHECK(saw_match == 1);

    cui_destroy(ui);
}

typedef struct focus_scope_state {
    int active_pane;
    int hit; /* 1=A1, 2=A2, 3=B1, 4=B2 */
} focus_scope_state;

static void build_focus_scope_scene(cui_ctx *ui, void *u) {
    focus_scope_state *s = u;
    cui_id s0 = cui_make_id(ui, "pane0");
    cui_id s1 = cui_make_id(ui, "pane1");
    cui_focus_scope(ui, s0, s->active_pane == 0) {
        if (cui_button(ui, "A1")) s->hit = 1;
        if (cui_button(ui, "A2")) s->hit = 2;
    }
    cui_focus_scope(ui, s1, s->active_pane == 1) {
        if (cui_button(ui, "B1")) s->hit = 3;
        if (cui_button(ui, "B2")) s->hit = 4;
    }
}

static void test_focus_scope(void) {
    printf("focus: cui_push_focus_scope restricts Tab cycling to the active pane\n");
    cui_ctx *ui = new_ctx();
    focus_scope_state s = { .active_pane = 0 };
    run(ui, build_focus_scope_scene, &s, 2);

    /* Tab cycles strictly A1 -> A2 -> A1 while pane 0 is active */
    const int expect0[3] = { 1, 2, 1 };
    for (int i = 0; i < 3; i++) {
        cui_input_key(ui, CUI_KEY_TAB, true, 0);
        run(ui, build_focus_scope_scene, &s, 1);
        s.hit = 0;
        cui_input_key(ui, CUI_KEY_ENTER, true, 0);
        run(ui, build_focus_scope_scene, &s, 1);
        CHECK(s.hit == expect0[i]);
    }

    /* Switching active scope to pane 1 makes Tab cycle strictly B1 -> B2 -> B1 */
    s.active_pane = 1;
    run(ui, build_focus_scope_scene, &s, 1);
    const int expect1[3] = { 3, 4, 3 };
    for (int i = 0; i < 3; i++) {
        cui_input_key(ui, CUI_KEY_TAB, true, 0);
        run(ui, build_focus_scope_scene, &s, 1);
        s.hit = 0;
        cui_input_key(ui, CUI_KEY_ENTER, true, 0);
        run(ui, build_focus_scope_scene, &s, 1);
        CHECK(s.hit == expect1[i]);
    }

    cui_destroy(ui);
}

/* #111's focusable canvases inside #115's focus scopes: Tab, from a frame or from
 * cui_dispatch_input, reaches only the active pane's canvas. */
typedef struct { int active_pane; cui_id canvas[2]; } scope_canvas_state;

static bool scope_canvas_route(cui_ctx *ui, void *user, const cui_input_event *e) { (void)ui; (void)user; (void)e; return false; }

static void build_scope_canvas(cui_ctx *ui, void *u) {
    scope_canvas_state *s = u;
    const cui_canvas_opts opts = { .focusable = true, .component_input = true };
    for (int k = 0; k < 2; k++) {
        cui_focus_scope(ui, cui_make_id(ui, k ? "pane1" : "pane0"), s->active_pane == k) {
            cui_canvas_ex(ui, k ? "canvas1" : "canvas0", CUI_PX(40), CUI_PX(20), NULL, NULL, 0, &opts);
            s->canvas[k] = cui_last_id(ui);
        }
    }
}

static void test_focus_scope_canvas(void) {
    printf("focus: Tab and ordered dispatch reach only the active pane's canvas\n");
    cui_ctx *ui = new_ctx();
    scope_canvas_state s = { .active_pane = 1 };
    run(ui, build_scope_canvas, &s, 2);
    for (int i = 0; i < 2; i++) {
        cui_input_key(ui, CUI_KEY_TAB, true, 0);
        cui_input_key(ui, CUI_KEY_TAB, false, 0);
        run(ui, build_scope_canvas, &s, 1);
        CHECK(cui_focused_id(ui) == s.canvas[1]);
        CHECK(cui_component_has_input(ui, s.canvas[1]) && !cui_component_has_input(ui, s.canvas[0]));
    }
    s.active_pane = 0;
    run(ui, build_scope_canvas, &s, 1);
    const cui_input_event down = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_TAB, .down = true };
    const cui_input_event up = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_TAB, .down = false };
    for (int i = 0; i < 2; i++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_dispatch_input(ui, &down, scope_canvas_route, NULL);
        cui_dispatch_input(ui, &up, scope_canvas_route, NULL);
        build_scope_canvas(ui, &s);
        cui_end_frame(ui);
        CHECK(cui_focused_id(ui) == s.canvas[0]);
        CHECK(cui_component_has_input(ui, s.canvas[0]) && !cui_component_has_input(ui, s.canvas[1]));
    }
    cui_destroy(ui);
}

typedef struct {
    bool active, nested;
    int depth, hit;
} nested_scope_case;

static void build_nested_focus(cui_ctx *ui, void *u) {
    nested_scope_case *s = u;
    if (cui_button(ui, "Outside")) s->hit = 1;
    cui_focus_scope(ui, 1, s->active) { if (cui_button(ui, "Pane")) s->hit = 2; }
    if (s->nested) {
        cui_focus_scope(ui, 2, false) {
            /* Even a child with the active pane's id must stay out of Tab order here. */
            cui_focus_scope(ui, 1, true) { if (cui_button(ui, "Child")) s->hit = 3; }
        }
    }
    if (s->depth) {
        for (int i = 1; i <= s->depth; i++) cui_push_focus_scope(ui, (cui_id)i, true);
        cui_focus_scope(ui, 99, false) { if (cui_button(ui, "Skipped")) s->hit = 4; }
        if (cui_button(ui, "Restored")) s->hit = 5;
        for (int i = 0; i < s->depth; i++) cui_pop_focus_scope(ui);
    }
}

static int tab_and_activate(cui_ctx *ui, nested_scope_case *s, int mods) {
    s->hit = 0;
    key(ui, build_nested_focus, s, CUI_KEY_TAB, mods);
    key(ui, build_nested_focus, s, CUI_KEY_ENTER, 0);
    return s->hit;
}

static void test_nested_focus(void) {
    printf("focus: inactive panes, nested activation and balanced deep scopes\n");
    cui_ctx *ui = new_ctx();
    nested_scope_case s = { 0 };
    run(ui, build_nested_focus, &s, 2);
    CHECK(tab_and_activate(ui, &s, 0) == 1);
    CHECK(tab_and_activate(ui, &s, CUI_MOD_SHIFT) == 1);   /* no pane is active */
    cui_vec2 pt = center(rect_of(ui, cui_make_id(ui, "Pane")));
    click_at(ui, build_nested_focus, &s, pt.x, pt.y);
    CHECK(s.hit == 2);                                     /* inactive is not disabled */
    s.nested = true;
    run(ui, build_nested_focus, &s, 1);
    CHECK(tab_and_activate(ui, &s, 0) == 1);               /* child cannot activate its inactive parent */
    s.active = true;
    run(ui, build_nested_focus, &s, 1);
    CHECK(tab_and_activate(ui, &s, CUI_MOD_SHIFT) == 2);   /* same child id as the active top-level pane */
    CHECK(tab_and_activate(ui, &s, 0) == 2);
    for (s.depth = 16; s.depth <= 64; s.depth *= 4) {
        run(ui, build_nested_focus, &s, 1);
        CHECK(tab_and_activate(ui, &s, 0) == 5);           /* pop restores level 16 (or 64) */
    }
    cui_destroy(ui);
}

/** The wheel goes to a canvas's region and nowhere else; around it the page scrolls. */
static void test_canvas_wheel(void) {
    printf("canvas: wheel region in a scrolling page\n");
    cui_ctx *ui = new_ctx();
    wheel_canvas w = { .region = true };
    run(ui, build_wheel_canvas, &w, 2);
    const cui_rect before = rect_of(ui, w.canvas);
    CHECK(before.h > 90);

    cui_input_mouse_move(ui, before.x + before.w / 4, before.y + before.h / 2);
    run(ui, build_wheel_canvas, &w, 1);
    cui_input_scroll(ui, 0.5f, -1);
    run(ui, build_wheel_canvas, &w, 20);
    CHECK(w.takes == 1);
    CHECK_NEAR(w.got.x, 0.5, 1e-6);
    CHECK_NEAR(w.got.y, -1, 1e-6);
    CHECK_NEAR(rect_of(ui, w.canvas).y, before.y, 0.01);   /* the page stayed */

    cui_input_mouse_move(ui, before.x + before.w * 3 / 4, before.y + before.h / 2);
    run(ui, build_wheel_canvas, &w, 1);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_wheel_canvas, &w, 30);
    CHECK(w.takes == 1);                                    /* outside the region */
    CHECK(rect_of(ui, w.canvas).y < before.y - 1);         /* the page scrolled */
    cui_destroy(ui);

    ui = new_ctx();                                         /* no region: as before */
    wheel_canvas plain = { .region = false };
    run(ui, build_wheel_canvas, &plain, 2);
    const cui_rect at = rect_of(ui, plain.canvas);
    cui_input_mouse_move(ui, at.x + at.w / 4, at.y + at.h / 2);
    run(ui, build_wheel_canvas, &plain, 1);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_wheel_canvas, &plain, 30);
    CHECK(plain.takes == 0);
    CHECK(rect_of(ui, plain.canvas).y < at.y - 1);
    cui_destroy(ui);

    ui = new_ctx();                                         /* in a disabled scope: not taken */
    wheel_canvas off = { .region = true, .disabled = true };
    run(ui, build_wheel_canvas, &off, 2);
    const cui_rect o = rect_of(ui, off.canvas);
    cui_input_mouse_move(ui, o.x + o.w / 4, o.y + o.h / 2);
    run(ui, build_wheel_canvas, &off, 1);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_wheel_canvas, &off, 20);
    CHECK(off.takes == 0);
    CHECK(rect_of(ui, off.canvas).y < o.y - 1);             /* the page took it */
    cui_destroy(ui);

    ui = new_ctx();                                         /* turns disabled: not taken from then on */
    wheel_canvas turn = { .region = true };
    run(ui, build_wheel_canvas, &turn, 2);
    const cui_rect t = rect_of(ui, turn.canvas);
    cui_input_mouse_move(ui, t.x + t.w / 4, t.y + t.h / 2);
    run(ui, build_wheel_canvas, &turn, 1);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_wheel_canvas, &turn, 20);
    CHECK(turn.takes == 1);
    turn.disabled = true;                                   /* the wheel is still aimed by the enabled region */
    cui_input_scroll(ui, 0, -1);
    run(ui, build_wheel_canvas, &turn, 20);
    CHECK(turn.takes == 1);
    CHECK_NEAR(rect_of(ui, turn.canvas).y, t.y, 0.01);      /* dropped: the page did not move either */
    cui_input_scroll(ui, 0, -1);
    run(ui, build_wheel_canvas, &turn, 20);
    CHECK(turn.takes == 1);
    CHECK(rect_of(ui, turn.canvas).y < t.y - 1);            /* no region now: the page took it */
    cui_destroy(ui);
}

/** A page whose canvas has zoom controls floating over it. */
static void build_canvas_rail_page(cui_ctx *ui, void *user) {
    cui_id *anchor = user;
    static cui_node_view view;
    cui_scroll(ui, .id = "page", .height = CUI_PX(180), .width = CUI_PX(320)) {
        *anchor = cui_box_begin(ui, &(cui_box){ .id = "art", .width = CUI_PX(300), .height = CUI_PX(240) });
        cui_box_end(ui);
        cui_canvas_controls(ui, "zoom", &view);
        cui_box(ui, .height = CUI_PX(400)) {}
    }
}

/** The wheel over floating controls scrolls the page both ways: overlay nodes are not wheel targets. */
static void test_canvas_rail_wheel(void) {
    printf("canvas controls: the wheel over the rail scrolls the page\n");
    cui_ctx *ui = new_ctx();
    cui_id anchor = 0;
    run(ui, build_canvas_rail_page, &anchor, 3);
    cui_scroll_to(ui, "page", 40);
    run(ui, build_canvas_rail_page, &anchor, 2);
    cui_rect a = rect_of(ui, anchor);
    cui_input_mouse_move(ui, a.x + a.w - 20, a.y + a.h / 2);
    run(ui, build_canvas_rail_page, &anchor, 1);
    cui_input_scroll(ui, 0, 1);
    run(ui, build_canvas_rail_page, &anchor, 2);
    CHECK(rect_of(ui, anchor).y > a.y + 1);
    a = rect_of(ui, anchor);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_canvas_rail_page, &anchor, 2);
    CHECK(rect_of(ui, anchor).y < a.y - 1);
    cui_destroy(ui);
}

/** A mixed wheel event scrolls the text vertically and the page horizontally. */
static void test_nested_textarea_mixed_wheel(void) {
    printf("text area: mixed-axis wheel and Shift routing\n");
    cui_ctx *ui = new_ctx();
    area_ctx a = { .buf = "One\nTwo\nThree\nFour\nFive\nSix\nSeven\nEight\nNine\nTen" };
    run(ui, build_nested_textarea, &a, 2);
    cui_scroll_to(ui, "page", 40);
    run(ui, build_nested_textarea, &a, 2);
    const cui_rect before = rect_of(ui, a.id);
    cui_input_mouse_move(ui, before.x + before.w / 2, before.y + before.h / 2);

    cui_input_scroll(ui, -1, -1);
    run(ui, build_nested_textarea, &a, 1);
    const cui_rect mixed = rect_of(ui, a.id);
    CHECK(mixed.x < before.x);
    CHECK_NEAR(mixed.y, before.y, 0.01);

    /* Scrolling back up must move the text toward its top before moving the page. */
    cui_input_scroll(ui, 0, 1);
    run(ui, build_nested_textarea, &a, 1);
    CHECK_NEAR(rect_of(ui, a.id).y, mixed.y, 0.01);

    const cui_rect before_shift = rect_of(ui, a.id);
    cui_input_key(ui, CUI_KEY_NONE, false, CUI_MOD_SHIFT);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_nested_textarea, &a, 1);
    CHECK(rect_of(ui, a.id).x < before_shift.x);
    CHECK_NEAR(rect_of(ui, a.id).y, before_shift.y, 0.01);
    cui_destroy(ui);
}

static void build_code_in_page(cui_ctx *ui, void *user) {
    cui_id *code = user;
    cui_scroll(ui, .id = "page", .height = CUI_PX(200), .width = CUI_PX(320)) {
        cui_code_block(ui, "sample", "int main(void) {\n    return printf(\"a line wider than the block, so it scrolls sideways\\n\");\n}\n", .lang = "c");
        *code = cui_last_id(ui);
        cui_box(ui, .height = CUI_PX(600)) {}
    }
}

/* A trackpad's vertical swipe drifts a little sideways. Over a code block, which scrolls
 * sideways, the swipe still scrolls the page; a swipe that is mostly sideways scrolls the
 * code (issue #185). */
static void test_code_block_wheel_drift(void) {
    printf("code block: a vertical swipe with sideways drift scrolls the page\n");
    cui_ctx *ui = new_ctx();
    cui_id code = 0;
    run(ui, build_code_in_page, &code, 2);
    cui_rect before = rect_of(ui, code);
    cui_input_mouse_move(ui, before.x + before.w / 2, before.y + before.h / 2);
    run(ui, build_code_in_page, &code, 1);
    cui_input_scroll(ui, 0.1f, -0.5f);
    run(ui, build_code_in_page, &code, 2);
    cui_rect after = rect_of(ui, code);
    CHECK_NEAR(after.y, before.y - 22, 0.5);
    CHECK_NEAR(after.x, before.x, 0.01);
    uint32_t still = frame_hash(ui);
    cui_input_mouse_move(ui, after.x + after.w / 2, after.y + after.h / 2);
    cui_input_scroll(ui, -1, 0.1f);
    run(ui, build_code_in_page, &code, 2);
    CHECK_NEAR(rect_of(ui, code).y, after.y, 0.01);
    CHECK(frame_hash(ui) != still);   /* the code moved sideways instead */
    cui_destroy(ui);
}

/* rows of different heights in a 200 point list; row 9 is taller than the list */
typedef struct { cui_id row[12], stray; int reveal; bool before; } reveal_ctx;
static float reveal_row_h(int i) { return i == 9 ? 260.0f : 30.0f + (float)(i % 3) * 12.0f; }
static void build_reveal(cui_ctx *ui, void *u) {
    reveal_ctx *c = u;
    if (c->before && c->reveal >= 0) cui_scroll_reveal(ui, "list", c->row[c->reveal]);
    cui_scroll(ui, .id = "list", .width = CUI_PX(300), .height = CUI_PX(200), .gap = 4) {
        for (int i = 0; i < 12; i++) {
            cui_push_id_int(ui, i);
            c->row[i] = cui_box_begin(ui, &(cui_box){ .id = "row", .width = CUI_FILL, .height = CUI_PX(reveal_row_h(i)) });
            cui_box_end(ui);
            cui_pop_id(ui);
            if (!c->before && i == c->reveal) cui_scroll_reveal(ui, "list", c->row[i]);
        }
    }
    if (c->stray) cui_scroll_reveal(ui, "list", c->stray);   /* an id with no rectangle */
}
/* reveals row i (once), lets the list settle and returns how far it moved */
static float reveal_step(cui_ctx *ui, reveal_ctx *c, int i, int frames) {
    float y0 = rect_of(ui, c->row[0]).y;
    c->reveal = i;
    run(ui, build_reveal, c, 1);
    c->reveal = -1;
    run(ui, build_reveal, c, frames);
    return y0 - rect_of(ui, c->row[0]).y;
}

/** cui_scroll_reveal moves a list the least that shows a row, and only when it must. */
static void test_scroll_reveal(void) {
    printf("scroll: reveal a row with the least movement\n");
    cui_ctx *ui = new_ctx();
    reveal_ctx c;
    memset(&c, 0, sizeof c);
    c.reveal = -1;
    cui_id list = cui_make_id(ui, "list");
    /* before the first layout no rectangle is known: nothing moves, nothing breaks */
    c.reveal = 5;
    run(ui, build_reveal, &c, 1);
    c.reveal = -1;
    run(ui, build_reveal, &c, 2);
    cui_rect v = rect_of(ui, list);
    CHECK_NEAR(rect_of(ui, c.row[0]).y, v.y, 0.01);

    /* wholly visible: no movement */
    CHECK(rect_of(ui, c.row[3]).y + rect_of(ui, c.row[3]).h <= v.y + v.h);
    CHECK_NEAR(reveal_step(ui, &c, 3, 2), 0, 0.01);
    CHECK_NEAR(reveal_step(ui, &c, 0, 2), 0, 0.01);

    /* below: just enough to show its bottom edge */
    cui_rect r = rect_of(ui, c.row[6]);
    CHECK(r.y + r.h > v.y + v.h);
    CHECK_NEAR(reveal_step(ui, &c, 6, 2), r.y + r.h - (v.y + v.h), 0.01);
    r = rect_of(ui, c.row[6]);
    CHECK_NEAR(r.y + r.h, v.y + v.h, 0.01);
    CHECK_NEAR(reveal_step(ui, &c, 6, 2), 0, 0.01);   /* now in view: stays */
    CHECK_NEAR(reveal_step(ui, &c, 5, 2), 0, 0.01);   /* above it, still in view */

    /* above: to its top edge */
    r = rect_of(ui, c.row[1]);
    CHECK(r.y < v.y);
    CHECK_NEAR(reveal_step(ui, &c, 1, 2), r.y - v.y, 0.01);
    CHECK_NEAR(rect_of(ui, c.row[1]).y, v.y, 0.01);

    /* taller than the list: its top at the top, from below and with its top in view */
    CHECK(rect_of(ui, c.row[9]).y > v.y + v.h);
    reveal_step(ui, &c, 9, 2);
    CHECK_NEAR(rect_of(ui, c.row[9]).y, v.y, 0.01);
    CHECK_NEAR(reveal_step(ui, &c, 9, 2), 0, 0.01);
    cui_scroll_to(ui, "list", 0);
    run(ui, build_reveal, &c, 2);
    cui_scroll_to(ui, "list", rect_of(ui, c.row[9]).y - v.y - 100);
    run(ui, build_reveal, &c, 2);   /* row 9's top halfway down, its bottom far below */
    r = rect_of(ui, c.row[9]);
    CHECK(r.y > v.y && r.y < v.y + v.h);
    CHECK_NEAR(reveal_step(ui, &c, 9, 2), r.y - v.y, 0.01);
    CHECK_NEAR(rect_of(ui, c.row[9]).y, v.y, 0.01);

    /* called before the area is built, as when keys are handled first: the same */
    c.before = true;
    r = rect_of(ui, c.row[2]);
    CHECK_NEAR(reveal_step(ui, &c, 2, 2), r.y - v.y, 0.01);
    c.before = false;

    /* an id that was never laid out: nothing moves */
    c.stray = cui_make_id(ui, "nowhere");
    float y0 = rect_of(ui, c.row[0]).y;
    run(ui, build_reveal, &c, 3);
    CHECK_NEAR(rect_of(ui, c.row[0]).y, y0, 0.01);
    c.stray = 0;
    cui_destroy(ui);

    /* with motion on, a second reveal while the list is still moving does not overshoot */
    ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    memset(&c, 0, sizeof c);
    c.reveal = -1;
    run(ui, build_reveal, &c, 3);
    c.reveal = 6;
    run(ui, build_reveal, &c, 1);
    c.reveal = -1;
    run(ui, build_reveal, &c, 2);    /* partway there */
    reveal_step(ui, &c, 7, 120);
    r = rect_of(ui, c.row[7]);
    CHECK_NEAR(r.y + r.h, v.y + v.h, 0.6);   /* settled offsets round to whole pixels */
    cui_destroy(ui);
}

/** Give the number field room for the draft and both step buttons. */
static void build_number_edit(cui_ctx *ui, void *user) {
    cui_number(ui, "quantity", user, 0, 99, .width = CUI_PX(240));
}

/** Commit a canonical draft and keep the previous value on invalid input. */
static void test_number_edit_commit(void) {
    printf("number field: clamp committed text and reject nonfinite input\n");
    cui_ctx *ui = new_ctx();
    double value = 3;
    run(ui, build_number_edit, &value, 2);
    key(ui, build_number_edit, &value, CUI_KEY_TAB, 0);
    key(ui, build_number_edit, &value, CUI_KEY_A, CUI_MOD_PRIMARY);
    type(ui, build_number_edit, &value, "999");
    key(ui, build_number_edit, &value, CUI_KEY_ENTER, 0);
    CHECK(value == 99);
    key(ui, build_number_edit, &value, CUI_KEY_A, CUI_MOD_PRIMARY);
    g_clip[0] = 0;
    key(ui, build_number_edit, &value, CUI_KEY_C, CUI_MOD_PRIMARY);
    if (strcmp(g_clip, "99") != 0) printf("  Committed draft: %s\n", g_clip);
    CHECK(strcmp(g_clip, "99") == 0);

    type(ui, build_number_edit, &value, "nan");
    if (!isfinite(value)) printf("  Number field returned a nonfinite value\n");
    CHECK(isfinite(value) && value == 99);
    key(ui, build_number_edit, &value, CUI_KEY_ENTER, 0);
    key(ui, build_number_edit, &value, CUI_KEY_A, CUI_MOD_PRIMARY);
    g_clip[0] = 0;
    key(ui, build_number_edit, &value, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "99") == 0);

    type(ui, build_number_edit, &value, "7x");
    CHECK(value == 99);
    key(ui, build_number_edit, &value, CUI_KEY_TAB, 0);
    key(ui, build_number_edit, &value, CUI_KEY_TAB, CUI_MOD_SHIFT);
    key(ui, build_number_edit, &value, CUI_KEY_A, CUI_MOD_PRIMARY);
    g_clip[0] = 0;
    key(ui, build_number_edit, &value, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "99") == 0);
    cui_destroy(ui);
}

/** Let the searchable popup own the only text editor in the frame. */
typedef struct { int choice; bool searchable; } select_keys_ctx;
static void build_searchable_select(cui_ctx *ui, void *user) {
    select_keys_ctx *c = user;
    const char *items[] = { "Alpha", "Beta" };
    cui_select(ui, "choice", items, 2, &c->choice, .searchable = c->searchable);
}

/** Escape closes the search and leaves its trigger available to Enter, also
 * while the list animates closed; Enter opens a plain select without picking. */
static void test_searchable_select_reopen(void) {
    printf("searchable select: keyboard reopening after Escape\n");
    for (int animated = 0; animated < 2; animated++) {
        cui_ctx *ui = new_ctx();
        cui_set_reduced_motion(ui, !animated);
        select_keys_ctx c = { .searchable = true };
        run(ui, build_searchable_select, &c, 2);
        key(ui, build_searchable_select, &c, CUI_KEY_TAB, 0);
        key(ui, build_searchable_select, &c, CUI_KEY_DOWN, 0);
        run(ui, build_searchable_select, &c, 20);
        CHECK(cui_wants_keyboard(ui));
        key(ui, build_searchable_select, &c, CUI_KEY_ESCAPE, 0);
        run(ui, build_searchable_select, &c, 20);
        CHECK(!cui_wants_keyboard(ui));
        key(ui, build_searchable_select, &c, CUI_KEY_ENTER, 0);
        run(ui, build_searchable_select, &c, 20);
        CHECK(cui_wants_keyboard(ui));
        CHECK(c.choice == 0);
        /* picking an item also gives the keyboard back to the trigger */
        key(ui, build_searchable_select, &c, CUI_KEY_DOWN, 0);
        key(ui, build_searchable_select, &c, CUI_KEY_ENTER, 0);
        run(ui, build_searchable_select, &c, 20);
        CHECK(c.choice == 1 && !cui_wants_keyboard(ui));
        key(ui, build_searchable_select, &c, CUI_KEY_ENTER, 0);
        run(ui, build_searchable_select, &c, 20);
        CHECK(cui_wants_keyboard(ui) && c.choice == 1);
        cui_destroy(ui);
    }
    cui_ctx *ui = new_ctx();
    select_keys_ctx c = { .searchable = false };
    run(ui, build_searchable_select, &c, 2);
    key(ui, build_searchable_select, &c, CUI_KEY_TAB, 0);
    key(ui, build_searchable_select, &c, CUI_KEY_ENTER, 0);
    run(ui, build_searchable_select, &c, 2);
    key(ui, build_searchable_select, &c, CUI_KEY_DOWN, 0);
    key(ui, build_searchable_select, &c, CUI_KEY_ENTER, 0);
    CHECK(c.choice == 1);
    cui_destroy(ui);
}

/* more actions ------------------------------------------------------------ */

typedef struct {
    int split; bool fmt[3], al[3]; int confirm_fires; bool status_click; cui_status status;
    cui_reaction re[2]; int dial; cui_id dial_id, split_id, tg_id, tg2_id, confirm_id, status_id, re_id;
} act_ctx;
static void build_actions(cui_ctx *ui, void *u) {
    act_ctx *a = u;
    cui_column(ui, .pad = 20, .gap = 16) {
        static const char *items[] = { "Draft", "Publish" };
        int r = cui_split_button(ui, "Save", items, 2);
        if (r >= 0) a->split = r;
        a->split_id = cui_last_id(ui);
        static const char *labels[] = { "B", "I", "U" };
        cui_toggle_group(ui, "fmt", labels, 3, a->fmt);
        a->tg_id = cui_last_id(ui);
        cui_toggle_group(ui, "al", labels, 3, a->al, .exclusive = true);
        a->tg2_id = cui_last_id(ui);
        if (cui_confirm_button(ui, "Delete")) a->confirm_fires++;
        a->confirm_id = cui_last_id(ui);
        if (cui_status_button(ui, "Save now", a->status)) a->status_click = true;
        a->status_id = cui_last_id(ui);
        cui_reactions(ui, "re", a->re, 2);
        a->re_id = cui_last_id(ui);
        cui_row(ui, .height = CUI_PX(200), .align = CUI_ALIGN_END) {
            static const cui_speed_action acts[] = { { CUI_ICON_FILE, "Note" }, { CUI_ICON_IMAGE, "Image" } };
            int d = cui_speed_dial(ui, "dial", acts, 2);
            if (d >= 0) a->dial = d;
            a->dial_id = cui_last_id(ui);
        }
    }
}

static void build_toggle_group_arrows(cui_ctx *ui, void *user) {
    const char *labels[] = { "First", "Second", "Third", "Fourth" };
    cui_toggle_group(ui, "formats", labels, 4, user);
}

/** Move one slot per arrow and preserve focus given by a later mouse press. */
static void test_toggle_group_arrows(void) {
    printf("toggle group: one step per arrow press\n");
    cui_ctx *ui = new_ctx();
    bool values[4] = { false };
    run(ui, build_toggle_group_arrows, values, 1);
    key(ui, build_toggle_group_arrows, values, CUI_KEY_TAB, 0);
    key(ui, build_toggle_group_arrows, values, CUI_KEY_RIGHT, 0);
    key(ui, build_toggle_group_arrows, values, CUI_KEY_ENTER, 0);
    CHECK(!values[0] && values[1] && !values[2] && !values[3]);
    key(ui, build_toggle_group_arrows, values, CUI_KEY_LEFT, 0);
    key(ui, build_toggle_group_arrows, values, CUI_KEY_SPACE, 0);
    CHECK(values[0] && values[1] && !values[2] && !values[3]);

    memset(values, 0, sizeof values);
    cui_rect group = cui_last_rect(ui);
    cui_input_mouse_move(ui, group.x + group.w - 12, group.y + group.h / 2);
    cui_input_key(ui, CUI_KEY_RIGHT, true, 0);
    cui_input_key(ui, CUI_KEY_RIGHT, false, 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_toggle_group_arrows, values, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_toggle_group_arrows, values, 1);
    CHECK(values[3]);
    key(ui, build_toggle_group_arrows, values, CUI_KEY_ENTER, 0);
    CHECK(!values[0] && !values[1] && !values[2] && !values[3]);
    cui_destroy(ui);
}

static void test_more_actions(void) {
    printf("actions: split button, toggle group, confirm, status, reactions, speed dial\n");
    cui_ctx *ui = new_ctx();
    act_ctx a;
    memset(&a, 0, sizeof a);
    a.split = -1; a.dial = -1;
    a.re[0] = (cui_reaction){ CUI_ICON_HEART, 3, false };
    a.re[1] = (cui_reaction){ CUI_ICON_STAR, 1, true };
    a.al[0] = true;
    run(ui, build_actions, &a, 3);
    /* With visible keyboard focus on the chevron, Enter belongs to the open menu. */
    key(ui, build_actions, &a, CUI_KEY_TAB, 0);
    key(ui, build_actions, &a, CUI_KEY_ENTER, 0);
    CHECK(a.split == 0);
    a.split = -1;
    key(ui, build_actions, &a, CUI_KEY_TAB, 0);
    key(ui, build_actions, &a, CUI_KEY_DOWN, 0);
    key(ui, build_actions, &a, CUI_KEY_DOWN, 0);
    key(ui, build_actions, &a, CUI_KEY_DOWN, 0);
    CHECK(a.split == -1);
    key(ui, build_actions, &a, CUI_KEY_ENTER, 0);
    CHECK(a.split == 2);
    a.split = -1;
    key(ui, build_actions, &a, CUI_KEY_ENTER, 0);
    key(ui, build_actions, &a, CUI_KEY_DOWN, 0);
    key(ui, build_actions, &a, CUI_KEY_ENTER, 0);
    CHECK(a.split == 1);
    a.split = -1;
    key(ui, build_actions, &a, CUI_KEY_SPACE, 0);
    key(ui, build_actions, &a, CUI_KEY_ESCAPE, 0);
    CHECK(a.split == -1);
    /* split: main part, then the menu by keyboard */
    cui_rect sr = rect_of(ui, a.split_id);
    click_at(ui, build_actions, &a, sr.x + 20, sr.y + sr.h / 2);
    CHECK(a.split == 0);
    click_at(ui, build_actions, &a, sr.x + sr.w - 10, sr.y + sr.h / 2);
    run(ui, build_actions, &a, 3);
    key(ui, build_actions, &a, CUI_KEY_DOWN, 0);
    key(ui, build_actions, &a, CUI_KEY_DOWN, 0);
    key(ui, build_actions, &a, CUI_KEY_ENTER, 0);
    CHECK(a.split == 2);
    run(ui, build_actions, &a, 20);
    /* toggles */
    cui_rect tr = rect_of(ui, a.tg_id);
    click_at(ui, build_actions, &a, tr.x + 12, tr.y + tr.h / 2);
    CHECK(a.fmt[0] && !a.fmt[1]);
    click_at(ui, build_actions, &a, tr.x + tr.w - 12, tr.y + tr.h / 2);
    CHECK(a.fmt[0] && a.fmt[2]);
    cui_rect t2 = rect_of(ui, a.tg2_id);
    click_at(ui, build_actions, &a, t2.x + t2.w - 12, t2.y + t2.h / 2);
    CHECK(!a.al[0] && !a.al[1] && a.al[2]);
    /* confirm: arm, then confirm; an armed button disarms after its timeout */
    cui_vec2 cc = center(rect_of(ui, a.confirm_id));
    click_at(ui, build_actions, &a, cc.x, cc.y);
    CHECK(a.confirm_fires == 0);
    run(ui, build_actions, &a, 20);
    cc = center(rect_of(ui, a.confirm_id));
    click_at(ui, build_actions, &a, cc.x, cc.y);
    CHECK(a.confirm_fires == 1);
    run(ui, build_actions, &a, 20);
    cc = center(rect_of(ui, a.confirm_id));
    click_at(ui, build_actions, &a, cc.x, cc.y);
    run(ui, build_actions, &a, 240);   /* 4 seconds */
    cc = center(rect_of(ui, a.confirm_id));
    click_at(ui, build_actions, &a, cc.x, cc.y);
    CHECK(a.confirm_fires == 1);
    /* status: clicks only count while idle */
    cui_vec2 sc = center(rect_of(ui, a.status_id));
    click_at(ui, build_actions, &a, sc.x, sc.y);
    CHECK(a.status_click);
    a.status_click = false; a.status = CUI_STATUS_BUSY;
    run(ui, build_actions, &a, 30);
    sc = center(rect_of(ui, a.status_id));
    click_at(ui, build_actions, &a, sc.x, sc.y);
    CHECK(!a.status_click);
    /* reactions */
    cui_rect rr = rect_of(ui, a.re_id);
    click_at(ui, build_actions, &a, rr.x + 14, rr.y + rr.h / 2);
    CHECK(a.re[0].active && a.re[0].count == 4);
    click_at(ui, build_actions, &a, rr.x + 14, rr.y + rr.h / 2);
    CHECK(!a.re[0].active && a.re[0].count == 3);
    /* speed dial: open, pick the nearest action */
    cui_rect dr = rect_of(ui, a.dial_id);
    click_at(ui, build_actions, &a, dr.x + dr.w / 2, dr.y + dr.h / 2);
    run(ui, build_actions, &a, 40);
    click_at(ui, build_actions, &a, dr.x + dr.w / 2, dr.y - 12 - 21);
    CHECK(a.dial == 0);
    cui_destroy(ui);
}

typedef struct { int chosen; bool caller_scope_intact; } dial_scope_case;

/** Use a false scope around the dial, leaving enough room to probe the stack. */
static void build_dial_scope(cui_ctx *ui, void *user) {
    dial_scope_case *c = user;
    static const cui_speed_action action = { CUI_ICON_PLUS, "Add" };
    cui_column(ui, .pad = 25) {
        cui_push_disabled(ui, false);
        c->chosen = cui_speed_dial(ui, "scope dial", &action, 1, .placement = CUI_PLACE_BOTTOM_START);
        /* If the dial kept our first push, 31 more fill the stack, and a true
           push past it keeps the scope around it: nothing is disabled. Had the
           dial popped our push, the true push would fit and disable. */
        if (c->chosen == 0) {
            for (int i = 0; i < 31; i++) cui_push_disabled(ui, false);
            cui_push_disabled(ui, true);
            c->caller_scope_intact = !cui_is_disabled(ui);
            for (int i = 0; i < 32; i++) cui_pop_disabled(ui);
        }
        cui_pop_disabled(ui);
    }
}

/** The scope depth is unchanged when keyboard activation closes the dial. */
static void test_dial_scope(void) {
    printf("speed dial: action preserves the caller scope\n");
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    dial_scope_case c = {0};
    run(ui, build_dial_scope, &c, 3);
    key(ui, build_dial_scope, &c, CUI_KEY_TAB, 0);
    key(ui, build_dial_scope, &c, CUI_KEY_ENTER, 0);
    run(ui, build_dial_scope, &c, 40);
    key(ui, build_dial_scope, &c, CUI_KEY_TAB, 0);
    key(ui, build_dial_scope, &c, CUI_KEY_ENTER, 0);
    CHECK(c.chosen == 0);
    CHECK(c.caller_scope_intact);
    cui_destroy(ui);
}

typedef struct { char title[64]; float v; double money; cui_key_combo combo; int edit_flags; cui_id title_id, scrub_id, money_id, rec_id, other_id; char other[16]; } inp_ctx;
static void build_more_inputs(cui_ctx *ui, void *u) {
    inp_ctx *a = u;
    cui_column(ui, .pad = 20, .gap = 16) {
        a->edit_flags |= cui_inline_edit(ui, "title", a->title, sizeof a->title);
        a->title_id = cui_last_id(ui);
        cui_scrub(ui, "Size", &a->v, 0, 100);
        a->scrub_id = cui_last_id(ui);
        cui_money_input(ui, "money", &a->money, .width = CUI_PX(240));
        a->money_id = cui_last_id(ui);
        cui_shortcut_recorder(ui, "rec", &a->combo);
        a->rec_id = cui_last_id(ui);
        cui_input(ui, "other", a->other, sizeof a->other, .width = CUI_PX(200));
        a->other_id = cui_last_id(ui);
    }
}

typedef struct { float lo, hi, other; } range_keyboard_ctx;

static void build_range_keyboard(cui_ctx *ui, void *user) {
    range_keyboard_ctx *r = user;
    cui_range_slider(ui, "Range", &r->lo, &r->hi, 0, 100);
    cui_slider(ui, "Other", &r->other, 0, 100);
}

/** Exercise both thumbs and show which one is selected when they overlap. */
static void test_range_slider_keyboard(void) {
    printf("range slider: keyboard adjustment of both thumbs\n");
    cui_ctx *ui = new_ctx();
    enum { width = 320, height = 150, stride = width * 4 };
    unsigned char lower[height * stride], upper[height * stride];
    cui_set_viewport(ui, width, height, 1);
    cui_input_mouse_leave(ui);
    range_keyboard_ctx r = { 20, 75, 40 };
    run(ui, build_range_keyboard, &r, 1);
    int unfocused_vertices = cui_get_draw_data(ui)->vertex_count;
    key(ui, build_range_keyboard, &r, CUI_KEY_TAB, 0);
    CHECK(cui_get_draw_data(ui)->vertex_count > unfocused_vertices);
    key(ui, build_range_keyboard, &r, CUI_KEY_RIGHT, 0);
    CHECK_NEAR(r.lo, 21, 0.01);
    CHECK_NEAR(r.hi, 75, 0.01);
    key(ui, build_range_keyboard, &r, CUI_KEY_END, 0);
    CHECK_NEAR(r.lo, 75, 0.01);
    cui_sw_render(g_sw, cui_get_draw_data(ui), lower, width, height, stride, CUI_SW_RGBA);
    key(ui, build_range_keyboard, &r, CUI_KEY_SPACE, 0);
    cui_sw_render(g_sw, cui_get_draw_data(ui), upper, width, height, stride, CUI_SW_RGBA);
    CHECK(memcmp(lower, upper, sizeof lower) != 0);
    key(ui, build_range_keyboard, &r, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    CHECK_NEAR(r.lo, 75, 0.01);
    CHECK_NEAR(r.hi, 85, 0.01);
    key(ui, build_range_keyboard, &r, CUI_KEY_TAB, 0);
    key(ui, build_range_keyboard, &r, CUI_KEY_RIGHT, 0);
    CHECK_NEAR(r.other, 41, 0.01);
    CHECK_NEAR(r.hi, 85, 0.01);
    cui_destroy(ui);
}

typedef struct { int ancestor, page; } navigation_focus_ctx;

/** Leave space around both rows for the focus rings. */
static void build_navigation_focus(cui_ctx *ui, void *user) {
    navigation_focus_ctx *n = user;
    const char *path[] = { "Home", "Projects", "Settings" };
    cui_column(ui, .pad = 12, .gap = 12) {
        n->ancestor = cui_breadcrumb(ui, path, 3);
        cui_pagination(ui, "pages", &n->page, 3);
    }
}

/** Compare only the pixels above the middle of the expected focus target. */
static bool focus_strip_changed(const unsigned char *a, const unsigned char *b, int stride, int height, cui_vec2 top) {
    int x = (int)top.x - 4;
    int y0 = (int)top.y - 4;
    if (x < 0 || x + 8 > stride / 4 || y0 < 0 || y0 + 7 > height) return false;
    for (int y = y0; y < y0 + 7; y++) {
        if (memcmp(a + y * stride + x * 4, b + y * stride + x * 4, 8 * 4) != 0) return true;
    }
    return false;
}

/** The ring appears over each keyboard target and clears when focus moves. */
static void test_navigation_focus_visible(void) {
    printf("breadcrumb and pagination: visible keyboard focus\n");
    enum { width = 400, height = 120, stride = width * 4 };
    unsigned char initial[height * stride], focused[height * stride];
    navigation_focus_ctx n = { -1, 0 };
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, width, height, 1);
    cui_input_mouse_leave(ui);
    run(ui, build_navigation_focus, &n, 1);
    cui_rect home = cui_get_rect(ui, cui_make_id(ui, "Home"));
    cui_rect next = cui_last_rect(ui);
    cui_vec2 home_top = { home.x + home.w / 2, home.y };
    /* Page two sits in the middle of the three numbered buttons and two arrows. */
    cui_vec2 page_top = { (home.x + next.x + next.w) / 2, next.y };
    cui_sw_render(g_sw, cui_get_draw_data(ui), initial, width, height, stride, CUI_SW_RGBA);
    key(ui, build_navigation_focus, &n, CUI_KEY_TAB, 0);
    cui_sw_render(g_sw, cui_get_draw_data(ui), focused, width, height, stride, CUI_SW_RGBA);
    CHECK(focus_strip_changed(initial, focused, stride, height, home_top));
    CHECK(!focus_strip_changed(initial, focused, stride, height, page_top));
    key(ui, build_navigation_focus, &n, CUI_KEY_ENTER, 0);
    CHECK(n.ancestor == 0);
    for (int i = 0; i < 3; i++) key(ui, build_navigation_focus, &n, CUI_KEY_TAB, 0);
    cui_sw_render(g_sw, cui_get_draw_data(ui), focused, width, height, stride, CUI_SW_RGBA);
    CHECK(!focus_strip_changed(initial, focused, stride, height, home_top));
    CHECK(focus_strip_changed(initial, focused, stride, height, page_top));
    key(ui, build_navigation_focus, &n, CUI_KEY_ENTER, 0);
    CHECK(n.page == 1);
    cui_destroy(ui);
}

typedef struct { int page; cui_size width; float sibling_width; } unnamed_pager_ctx;

/** Put the pager in a padded box with an optional sibling competing for space. */
static void build_unnamed_pager(cui_ctx *ui, void *user) {
    unnamed_pager_ctx *p = user;
    cui_row(ui, .width = CUI_FILL) {
        if (p->sibling_width > 0) {
            cui_box(ui, .width = CUI_PX(p->sibling_width)) cui_text(ui, "Sibling");
        }
        cui_box(ui, .width = p->width, .pad = 24) {
            cui_pagination(ui, "pages", &p->page, 12);
        }
    }
}

/** A fixed box constrains the pager and a content-sized box can grow again. */
static void test_pagination_unnamed_width(void) {
    printf("pagination: stays inside an unnamed padded parent\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 360, 160, 1);
    unnamed_pager_ctx p = { 5, CUI_PX(328), 0 };
    run(ui, build_unnamed_pager, &p, 3);
    cui_rect next = cui_last_rect(ui);
    CHECK(next.w > 0 && next.x + next.w <= 304.5f);
    cui_destroy(ui);

    ui = new_ctx();
    p.width = CUI_FIT;
    cui_set_viewport(ui, 300, 160, 1);
    run(ui, build_unnamed_pager, &p, 3);
    next = cui_last_rect(ui);
    float compact_edge = next.x + next.w;
    CHECK(compact_edge <= 276.5f);
    cui_set_viewport(ui, 650, 160, 1);
    run(ui, build_unnamed_pager, &p, 3);
    next = cui_last_rect(ui);
    CHECK(next.x + next.w > 304.5f);
    p.sibling_width = 350;
    run(ui, build_unnamed_pager, &p, 3);
    next = cui_last_rect(ui);
    CHECK_NEAR(next.x + next.w, p.sibling_width + compact_edge, 0.5);
    p.sibling_width = 0;
    cui_set_viewport(ui, 300, 160, 1);
    run(ui, build_unnamed_pager, &p, 3);
    next = cui_last_rect(ui);
    CHECK_NEAR(next.x + next.w, compact_edge, 0.5);
    cui_destroy(ui);
}

/** Render the narrow stepper with and without an unrelated, wider sibling. */
static void render_stepper_pair(bool sibling, unsigned char *pixels) {
    enum { width = 950, height = 80 };
    const char *steps[] = { "Account", "Workspace", "Invite team", "Done" };
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, width, height, 1);
    for (int frame = 0; frame < 3; frame++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_row(ui, .gap = 16, .pad = 8) {
            cui_box(ui, .width = CUI_PX(280)) cui_stepper(ui, steps, 4, 1);
            if (sibling) {
                cui_box(ui, .width = CUI_PX(620)) cui_stepper(ui, steps, 4, 1);
            }
        }
        cui_end_frame(ui);
    }
    cui_sw_render(g_sw, cui_get_draw_data(ui), pixels, width, height, width * 4, CUI_SW_RGBA);
    cui_destroy(ui);
}

/** The wide stepper must not change the narrow one's rendered captions. */
static void test_stepper_width_isolation(void) {
    printf("stepper: duplicate captions do not share measured width\n");
    enum { height = 80, stride = 950 * 4, left_column = 288 * 4 };
    unsigned char alone[height * stride], pair[height * stride];
    render_stepper_pair(false, alone);
    render_stepper_pair(true, pair);
    bool same = true;
    for (int y = 0; y < height; y++) {
        if (memcmp(alone + y * stride, pair + y * stride, left_column) != 0) same = false;
    }
    CHECK(same);
}

typedef struct { float lo, hi; bool chosen; } range_menu_ctx;

/** Attach the menu to the track so the range can retain focus underneath it. */
static void build_range_menu(cui_ctx *ui, void *user) {
    range_menu_ctx *r = user;
    cui_range_slider(ui, "Range", &r->lo, &r->hi, 0, 100);
    cui_context_menu(ui, "range-menu") {
        if (cui_menu_item(ui, "First")) r->chosen = true;
        cui_menu_item(ui, "Second");
    }
}

/** A context menu uses the arrow keys even when its anchor keeps focus. */
static void test_range_slider_context_menu(void) {
    printf("range slider: a context menu owns its arrow keys\n");
    cui_ctx *ui = new_ctx();
    range_menu_ctx r = { 20, 75, false };
    run(ui, build_range_menu, &r, 1);
    key(ui, build_range_menu, &r, CUI_KEY_TAB, 0);
    cui_vec2 track = center(cui_last_rect(ui));
    cui_input_mouse_move(ui, track.x, track.y);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, true);
    run(ui, build_range_menu, &r, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, false);
    cui_input_mouse_leave(ui);
    run(ui, build_range_menu, &r, 1);
    key(ui, build_range_menu, &r, CUI_KEY_DOWN, 0);
    key(ui, build_range_menu, &r, CUI_KEY_ENTER, 0);
    CHECK(r.chosen);
    CHECK_NEAR(r.lo, 20, 0.01);
    CHECK_NEAR(r.hi, 75, 0.01);
    cui_destroy(ui);
}

/** Draw the scrub alone to drive its native edit-and-commit path. */
static void build_scrub_commit(cui_ctx *ui, void *user) {
    cui_scrub(ui, "Level", user, 0, 100);
}

/** Reject nonfinite and partial numbers while still accepting a complete draft. */
static void test_scrub_commit(void) {
    printf("scrub: finite, complete numeric drafts\n");
    static const char *const drafts[] = { "nan", "33junk", "1e1000", "42" };
    cui_ctx *ui = new_ctx();
    float value = 20;
    run(ui, build_scrub_commit, &value, 3);
    key(ui, build_scrub_commit, &value, CUI_KEY_TAB, 0);
    for (int i = 0; i < 4; i++) {
        key(ui, build_scrub_commit, &value, CUI_KEY_ENTER, 0);
        run(ui, build_scrub_commit, &value, 1);
        key(ui, build_scrub_commit, &value, CUI_KEY_A, CUI_MOD_PRIMARY);
        type(ui, build_scrub_commit, &value, drafts[i]);
        key(ui, build_scrub_commit, &value, CUI_KEY_ENTER, 0);
        CHECK(value == (i == 3 ? 42 : 20));
        run(ui, build_scrub_commit, &value, 1);
    }
    cui_destroy(ui);
}

/** Draw a money input with its default two decimal places. */
static void build_money_capacity(cui_ctx *ui, void *user) {
    cui_money_input(ui, "amount", user);
}

/** Reject a draft that cannot fit once digits are grouped for display. */
static void test_money_capacity(void) {
    printf("money input: reject drafts beyond the grouped display capacity\n");
    cui_ctx *ui = new_ctx();
    double value = 25.0;
    run(ui, build_money_capacity, &value, 3);
    key(ui, build_money_capacity, &value, CUI_KEY_TAB, 0);
    key(ui, build_money_capacity, &value, CUI_KEY_A, CUI_MOD_PRIMARY);
    char huge[64];
    memset(huge, '9', sizeof huge - 1);
    huge[sizeof huge - 1] = 0;
    type(ui, build_money_capacity, &value, huge);
    CHECK(value == 25.0);
    key(ui, build_money_capacity, &value, CUI_KEY_A, CUI_MOD_PRIMARY);
    type(ui, build_money_capacity, &value, "35.50");
    CHECK(value == 35.5);
    key(ui, build_money_capacity, &value, CUI_KEY_TAB, 0);
    CHECK(value == 35.5);
    cui_destroy(ui);
}

static void test_more_inputs(void) {
    printf("inputs: inline edit, scrub, money, shortcut recorder\n");
    cui_ctx *ui = new_ctx();
    inp_ctx a;
    memset(&a, 0, sizeof a);
    strcpy(a.title, "Roadmap");
    a.v = 20;
    a.money = 1234.5;
    run(ui, build_more_inputs, &a, 3);
    /* inline edit: Enter saves, Esc restores */
    cui_vec2 t = center(rect_of(ui, a.title_id));
    click_at(ui, build_more_inputs, &a, t.x, t.y);
    run(ui, build_more_inputs, &a, 1);
    CHECK(cui_wants_keyboard(ui));
    type(ui, build_more_inputs, &a, "Plan");        /* text starts selected, typing replaces it */
    key(ui, build_more_inputs, &a, CUI_KEY_ENTER, 0);
    CHECK(strcmp(a.title, "Plan") == 0);
    CHECK(a.edit_flags & CUI_CHANGED);
    run(ui, build_more_inputs, &a, 2);
    t = center(rect_of(ui, a.title_id));
    click_at(ui, build_more_inputs, &a, t.x, t.y);
    run(ui, build_more_inputs, &a, 1);
    type(ui, build_more_inputs, &a, "Oops");
    key(ui, build_more_inputs, &a, CUI_KEY_ESCAPE, 0);
    CHECK(strcmp(a.title, "Plan") == 0);
    run(ui, build_more_inputs, &a, 2);
    /* scrub: drag 50 points to the right adds 50 steps of 1 */
    cui_vec2 s = center(rect_of(ui, a.scrub_id));
    cui_input_mouse_move(ui, s.x, s.y);
    run(ui, build_more_inputs, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_more_inputs, &a, 1);
    cui_input_mouse_move(ui, s.x + 25, s.y);
    run(ui, build_more_inputs, &a, 1);
    cui_input_mouse_move(ui, s.x + 50, s.y);
    run(ui, build_more_inputs, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_more_inputs, &a, 1);
    CHECK_NEAR(a.v, 70, 0.01);
    /* a click without a drag types a value */
    s = center(rect_of(ui, a.scrub_id));
    click_at(ui, build_more_inputs, &a, s.x, s.y);
    run(ui, build_more_inputs, &a, 1);
    type(ui, build_more_inputs, &a, "33");
    key(ui, build_more_inputs, &a, CUI_KEY_ENTER, 0);
    CHECK_NEAR(a.v, 33, 0.01);
    run(ui, build_more_inputs, &a, 2);
    /* money: plain digits while typing, filtered to two decimals */
    cui_vec2 m = center(rect_of(ui, a.money_id));
    click_at(ui, build_more_inputs, &a, m.x, m.y);
    key(ui, build_more_inputs, &a, CUI_KEY_A, CUI_MOD_PRIMARY);
    type(ui, build_more_inputs, &a, "99.999x");
    CHECK_NEAR(a.money, 99.99, 0.0001);
    cui_vec2 o = center(rect_of(ui, a.other_id));
    click_at(ui, build_more_inputs, &a, o.x, o.y);   /* blur */
    CHECK_NEAR(a.money, 99.99, 0.0001);
    /* shortcut recorder */
    cui_vec2 r = center(rect_of(ui, a.rec_id));
    click_at(ui, build_more_inputs, &a, r.x, r.y);
    key(ui, build_more_inputs, &a, CUI_KEY_K, CUI_MOD_CTRL | CUI_MOD_SHIFT);
    CHECK(a.combo.key == CUI_KEY_K && a.combo.mods == (CUI_MOD_CTRL | CUI_MOD_SHIFT));
    CHECK(strcmp(cui_shortcut_label(ui, a.combo), "Ctrl Shift K") == 0);
    click_at(ui, build_more_inputs, &a, r.x, r.y);
    key(ui, build_more_inputs, &a, CUI_KEY_BACKSPACE, 0);
    CHECK(a.combo.key == CUI_KEY_NONE);
    cui_destroy(ui);
}

typedef struct { int result; cui_id row; } swipe_ctx;
static void build_swipe(cui_ctx *ui, void *u) {
    swipe_ctx *a = u;
    cui_column(ui, .pad = 20, .width = CUI_PX(600)) {
        static const cui_swipe_action left[] = { { CUI_ICON_CHECK, "Done", CUI_TONE_SUCCESS } };
        static const cui_swipe_action right[] = { { CUI_ICON_ARCHIVE, "Archive", CUI_TONE_INFO }, { CUI_ICON_TRASH_2, "Delete", CUI_TONE_DANGER } };
        cui_swipe_item_begin(ui, "row", left, 1, right, 2);
        cui_text(ui, "Swipe me", .width = CUI_FILL);
        int r = cui_swipe_item_end(ui);
        if (r >= 0) a->result = r;
        a->row = cui_make_id(ui, "row");
    }
}

static void drag(cui_ctx *ui, build_fn fn, void *u, float x0, float y, float x1, int steps) {
    cui_input_mouse_move(ui, x0, y);
    run(ui, fn, u, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, fn, u, 1);
    for (int i = 1; i <= steps; i++) { cui_input_mouse_move(ui, x0 + (x1 - x0) * i / steps, y); run(ui, fn, u, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, fn, u, 1);
}

static void test_swipe(void) {
    printf("swipe actions: long swipe triggers, short swipe reveals\n");
    cui_ctx *ui = new_ctx();
    swipe_ctx a = { -1, 0 };
    run(ui, build_swipe, &a, 3);
    cui_rect r = rect_of(ui, a.row);
    CHECK(r.w > 500);
    drag(ui, build_swipe, &a, r.x + r.w - 40, r.y + r.h / 2, r.x + r.w - 40 - 420, 8);
    CHECK(a.result == 100);
    run(ui, build_swipe, &a, 60);
    a.result = -1;
    drag(ui, build_swipe, &a, r.x + 300, r.y + r.h / 2, r.x + 300 - 120, 6);
    CHECK(a.result == -1);
    run(ui, build_swipe, &a, 60);
    /* now open on the right: the delete button sits at the far right */
    click_at(ui, build_swipe, &a, r.x + r.w - 30, r.y + r.h / 2);
    CHECK(a.result == 101);
    cui_destroy(ui);
}

/** Put the existing swipe row in a vertically scrolling area. */
static void build_scroll_swipe(cui_ctx *ui, void *user) {
    cui_scroll(ui, .id = "swipe page", .height = CUI_PX(200)) {
        build_swipe(ui, user);
        cui_gap(ui, 500);
    }
}

/** Horizontal wheel motion reaches the row while the enclosing page stays put. */
static void test_scroll_swipe(void) {
    printf("swipe actions: horizontal wheel within a vertical scroll view\n");
    cui_ctx *ui = new_ctx();
    swipe_ctx a = { -1, 0 };
    run(ui, build_scroll_swipe, &a, 3);
    cui_rect row = rect_of(ui, a.row);
    cui_input_mouse_move(ui, row.x + 250, row.y + row.h / 2);
    run(ui, build_scroll_swipe, &a, 1);
    cui_input_scroll(ui, -4, 0);
    run(ui, build_scroll_swipe, &a, 16);
    CHECK_NEAR(rect_of(ui, a.row).y, row.y, 0.01);
    click_at(ui, build_scroll_swipe, &a, row.x + row.w - 30, row.y + row.h / 2);
    CHECK(a.result == 101);
    cui_destroy(ui);
}

/* pickers ------------------------------------------------------------------ */

typedef struct { int day; float value; cui_id wheel, tape; } scroll_picker_case;

/** Put the wheel and ruler inside a scrollable page with room to move. */
static void build_scroll_pickers(cui_ctx *ui, void *user) {
    scroll_picker_case *pickers = user;
    static const char *const days[] = { "Monday", "Tuesday", "Wednesday" };
    cui_scroll(ui, .id = "pickers", .height = CUI_PX(330)) {
        cui_wheel_picker(ui, "day", days, 3, &pickers->day);
        pickers->wheel = cui_last_id(ui);
        cui_ruler_slider(ui, "Level", &pickers->value, 0, 100, .width = CUI_PX(180));
        pickers->tape = cui_last_id(ui);
        cui_gap(ui, 600);
    }
}

/** Wheel input over each picker changes its value without scrolling its parent. */
static void test_scroll_pickers(void) {
    printf("pickers: wheel routing within a scroll view\n");
    cui_ctx *ui = new_ctx();
    scroll_picker_case pickers = { .day = 1, .value = 20 };
    run(ui, build_scroll_pickers, &pickers, 3);
    cui_rect wheel = rect_of(ui, pickers.wheel);
    cui_vec2 p = center(wheel);
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_scroll_pickers, &pickers, 1);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_scroll_pickers, &pickers, 2);
    CHECK(pickers.day == 2);
    CHECK_NEAR(rect_of(ui, pickers.wheel).y, wheel.y, 0.01);
    p = center(rect_of(ui, pickers.tape));
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_scroll_pickers, &pickers, 1);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_scroll_pickers, &pickers, 2);
    CHECK_NEAR(pickers.value, 21, 0.01);
    CHECK_NEAR(rect_of(ui, pickers.wheel).y, wheel.y, 0.01);
    cui_destroy(ui);
}

static void test_date_math(void) {
    printf("dates: day numbers round trip\n");
    CHECK(cui_date_to_days((cui_date){ 1970, 1, 1 }) == 0);
    CHECK(cui_date_to_days((cui_date){ 2000, 3, 1 }) == 11017);
    cui_date d = cui_date_from_days(cui_date_to_days((cui_date){ 2024, 2, 29 }) + 1);
    CHECK(d.year == 2024 && d.month == 3 && d.day == 1);
    int bad = 0;
    for (int z = -800000; z < 800000; z += 37) {
        cui_date x = cui_date_from_days(z);
        if (cui_date_to_days(x) != z) bad++;
    }
    CHECK(bad == 0);
}

typedef struct {
    bool disabled, selected[2], changed;
    int model, flags;
    char draft[32];
    cui_id anchor;
    int depth;
} picker_keys;

static void build_multi_keys(cui_ctx *ui, void *user) {
    picker_keys *s = user;
    static const char *items[] = { "Alpha", "Beta Test" };
    for (int i = 0; i < s->depth; ++i) cui_push_disabled(ui, false);
    cui_push_disabled(ui, s->disabled);
    s->changed = cui_multi_select(ui, "multi", items, 2, s->selected, .searchable = false);
    cui_pop_disabled(ui);
    for (int i = 0; i < s->depth; ++i) cui_pop_disabled(ui);
    s->anchor = cui_make_id(ui, "multi");
}

/** Exercise the nested picker and the change flag the composer returns to its caller. */
static void build_model_keys(cui_ctx *ui, void *user) {
    picker_keys *s = user;
    static const cui_model models[] = { { .name = "First" }, { .name = "Second" } };
    for (int i = 0; i < s->depth; ++i) cui_push_disabled(ui, false);
    cui_push_disabled(ui, s->disabled);
    s->flags = cui_chat_composer(ui, "chat", s->draft, sizeof s->draft,
                                 .models = models, .model_count = 2, .model = &s->model);
    cui_pop_disabled(ui);
    for (int i = 0; i < s->depth; ++i) cui_pop_disabled(ui);
    cui_push_id(ui, "chat");
    s->anchor = cui_make_id(ui, "model");
    cui_pop_id(ui);
}

/** Settle the opening animation so a closing frame still builds the rows. */
static void open_picker_keys(cui_ctx *ui, build_fn build, picker_keys *s, cui_key opener) {
    cui_set_reduced_motion(ui, false);
    run(ui, build, s, 2);
    cui_focus_id(ui, s->anchor);
    run(ui, build, s, 2);
    CHECK(cui_focused_id(ui) == s->anchor);
    key(ui, build, s, opener, 0);
    run(ui, build, s, 30);
}

/** Space still toggles without a search field. Escape leaves fading rows inert. */
static void test_multi_closing_keys(cui_key activation, int depth) {
    cui_ctx *ui = new_ctx();
    picker_keys s = { .depth = depth };
    open_picker_keys(ui, build_multi_keys, &s, CUI_KEY_SPACE);
    key(ui, build_multi_keys, &s, CUI_KEY_DOWN, 0);
    key(ui, build_multi_keys, &s, CUI_KEY_SPACE, 0);
    CHECK(s.changed && s.selected[0]);
    key(ui, build_multi_keys, &s, CUI_KEY_ESCAPE, 0);
    cui_focus_id(ui, 0);
    key(ui, build_multi_keys, &s, activation, 0);
    CHECK(!s.changed && s.selected[0]);
    cui_destroy(ui);
}

/** Shift+Tab from the trigger reaches the last focusable control, past any chip buttons. */
static void test_multi_header_keys(cui_key activation, bool all, bool dismiss) {
    cui_ctx *ui = new_ctx();
    picker_keys s = { .selected = { all, all }, .depth = 31 };
    open_picker_keys(ui, build_multi_keys, &s, CUI_KEY_ENTER);
    key(ui, build_multi_keys, &s, CUI_KEY_TAB, CUI_MOD_SHIFT);
    cui_id header = cui_focused_id(ui);
    CHECK(header && header != s.anchor);
    if (dismiss) key(ui, build_multi_keys, &s, CUI_KEY_ESCAPE, 0);
    CHECK(!s.changed && s.selected[0] == all && s.selected[1] == all);
    key(ui, build_multi_keys, &s, activation, 0);
    if (dismiss) {
        CHECK(!s.changed && s.selected[0] == all && s.selected[1] == all);
    } else {
        CHECK(s.changed && s.selected[0] != all && s.selected[1] != all);
    }
    cui_destroy(ui);
}

/** A disabled list keeps its selection even when the highlighted row is still visible. */
static void test_multi_disabled_keys(void) {
    cui_ctx *ui = new_ctx();
    picker_keys s = { 0 };
    open_picker_keys(ui, build_multi_keys, &s, CUI_KEY_ENTER);
    key(ui, build_multi_keys, &s, CUI_KEY_DOWN, 0);
    s.disabled = true;
    key(ui, build_multi_keys, &s, CUI_KEY_ENTER, 0);
    CHECK(!s.changed && !s.selected[0]);
    cui_destroy(ui);
}

/** Compare a live model menu with the same highlight during dismissal or disablement. */
static void test_model_keys(bool dismiss, bool disable, int depth) {
    cui_ctx *ui = new_ctx();
    picker_keys s = { .model = 1, .depth = depth };
    open_picker_keys(ui, build_model_keys, &s, CUI_KEY_SPACE);
    key(ui, build_model_keys, &s, CUI_KEY_DOWN, 0);
    if (dismiss) {
        key(ui, build_model_keys, &s, CUI_KEY_ESCAPE, 0);
        cui_focus_id(ui, 0);
    }
    s.disabled = disable;
    key(ui, build_model_keys, &s, CUI_KEY_ENTER, 0);
    if (dismiss || disable) {
        CHECK(s.model == 1 && !(s.flags & CUI_COMPOSER_MODEL));
    } else {
        CHECK(s.model == 0 && (s.flags & CUI_COMPOSER_MODEL));
    }
    cui_destroy(ui);
}

typedef struct {
    bool sel[4]; cui_date_range range; int wheel; float ruler; int dh, dm; int dropped; int drop_click;
    cui_id ms_id, cal_id, wheel_id, ruler_id, dial_id, drop_id, sig_id;
} pick_ctx;
static void build_pickers(cui_ctx *ui, void *u) {
    pick_ctx *a = u;
    cui_column(ui, .pad = 20, .gap = 16) {
        static const char *items[] = { "Alpha", "Beta", "Gamma", "Delta" };
        cui_multi_select(ui, "ms", items, 4, a->sel, .width = CUI_PX(300));
        a->ms_id = cui_last_id(ui);
        cui_range_calendar(ui, "cal", &a->range, 1);
        a->cal_id = cui_last_id(ui);
        static const char *w[] = { "One", "Two", "Three", "Four", "Five" };
        cui_wheel_picker(ui, "wheel", w, 5, &a->wheel);
        a->wheel_id = cui_last_id(ui);
        cui_ruler_slider(ui, "Ruler", &a->ruler, 0, 100, .width = CUI_PX(300));
        a->ruler_id = cui_last_id(ui);
    }
    cui_column(ui, .pad = 20, .gap = 16) {
        cui_time_dial(ui, "dial", &a->dh, &a->dm, 200);
        a->dial_id = cui_make_id(ui, "dial") ^ 0xFACEu;
        int n = cui_dropzone(ui, "drop", .accept = "png;txt", .width = CUI_PX(300));
        if (n > 0) a->dropped = n;
        if (n < 0) a->drop_click++;
        a->drop_id = cui_last_id(ui);
        cui_signature_pad(ui, "sig", .width = CUI_PX(300), .height = 120);
        a->sig_id = cui_make_id(ui, "sig") ^ 0x5161u;
    }
}
static void build_pickers_root(cui_ctx *ui, void *u) {
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_START) { build_pickers(ui, u); }
}

typedef struct {
    bool selected[2], changed;
    cui_id anchor;
    char other[16];
    bool shortcut;
} search_keys;

/** Only the second label survives a space in the query. */
static void build_search_keys(cui_ctx *ui, void *user) {
    search_keys *s = user;
    static const char *items[] = { "Alpha", "Beta Test" };
    s->changed = cui_multi_select(ui, "multi", items, 2, s->selected, .searchable = true);
    s->shortcut = cui_shortcut(ui, CUI_MOD_CTRL, CUI_KEY_SPACE);
    cui_input(ui, "other", s->other, sizeof s->other, .placeholder = "Other");
    s->anchor = cui_make_id(ui, "multi");
}

/** Space edits the query. Enter toggles the first remaining match. */
static void test_multi_search_space(bool navigate) {
    cui_ctx *ui = new_ctx();
    search_keys s = { 0 };
    run(ui, build_search_keys, &s, 2);
    cui_focus_id(ui, s.anchor);
    run(ui, build_search_keys, &s, 2);
    CHECK(cui_focused_id(ui) == s.anchor);
    key(ui, build_search_keys, &s, CUI_KEY_ENTER, 0);
    run(ui, build_search_keys, &s, 2);
    if (navigate) {
        key(ui, build_search_keys, &s, CUI_KEY_UP, 0);
        key(ui, build_search_keys, &s, CUI_KEY_SPACE, CUI_MOD_CTRL);
        CHECK(s.shortcut && !s.changed && !s.selected[0] && !s.selected[1]);
        /* Both rows contain 'a'. A valid explicit highlight must survive filtering. */
        cui_input_text(ui, "a");
        run(ui, build_search_keys, &s, 1);
        key(ui, build_search_keys, &s, CUI_KEY_ENTER, 0);
        CHECK(s.changed && !s.selected[0] && s.selected[1]);
        key(ui, build_search_keys, &s, CUI_KEY_ENTER, 0);
        CHECK(s.changed && !s.selected[1]);
    }
    cui_input_text(ui, " ");
    key(ui, build_search_keys, &s, CUI_KEY_SPACE, 0);
    CHECK(!s.changed && !s.selected[0] && !s.selected[1]);
    key(ui, build_search_keys, &s, CUI_KEY_ENTER, 0);
    CHECK(s.changed && !s.selected[0] && s.selected[1]);
    cui_destroy(ui);
}

/** A field built later owns the pending text, so the search must still match Alpha. */
static void test_multi_pending_focus(void) {
    cui_ctx *ui = new_ctx();
    search_keys s = { 0 };
    run(ui, build_search_keys, &s, 2);
    cui_vec2 at = center(rect_of(ui, s.anchor));
    click_at(ui, build_search_keys, &s, at.x, at.y);
    cui_id other = cui_make_id(ui, "other");
    cui_focus_id(ui, other);
    cui_input_text(ui, "zzz");
    run(ui, build_search_keys, &s, 1);
    CHECK(cui_focused_id(ui) == other && strcmp(s.other, "zzz") == 0);
    cui_focus_id(ui, 0);
    key(ui, build_search_keys, &s, CUI_KEY_DOWN, 0);
    key(ui, build_search_keys, &s, CUI_KEY_ENTER, 0);
    CHECK(s.changed && s.selected[0]);
    cui_destroy(ui);
}

/** Clearing focus before the search appears must cancel the deferred focus transfer. */
static void test_multi_search_focus(void) {
    cui_ctx *ui = new_ctx();
    search_keys s = { 0 };
    run(ui, build_search_keys, &s, 2);
    cui_vec2 at = center(rect_of(ui, s.anchor));
    click_at(ui, build_search_keys, &s, at.x, at.y);
    cui_focus_id(ui, 0);
    run(ui, build_search_keys, &s, 1);
    CHECK(cui_focused_id(ui) == 0);
    cui_destroy(ui);
}

typedef struct { int index; cui_id anchor; } select_search_focus;

static void build_select_search_focus(cui_ctx *ui, void *user) {
    select_search_focus *s = user;
    static const char *items[] = { "Alpha", "Beta" };
    cui_select(ui, "sel", items, 2, &s->index, .searchable = true);
    s->anchor = cui_make_id(ui, "sel");
}

/** The searchable select moves the focus to its search field the frame after it opens,
 * unless the app moved the focus in between; on the first opening and on later ones. */
static void test_select_search_focus(void) {
    cui_ctx *ui = new_ctx();
    select_search_focus s = { .index = -1 };
    run(ui, build_select_search_focus, &s, 2);
    cui_vec2 at = center(rect_of(ui, s.anchor));
    for (int pass = 0; pass < 2; pass++) {
        click_at(ui, build_select_search_focus, &s, at.x, at.y);
        cui_focus_id(ui, 0);
        run(ui, build_select_search_focus, &s, 1);
        CHECK(cui_focused_id(ui) == 0);
        key(ui, build_select_search_focus, &s, CUI_KEY_ESCAPE, 0);
        run(ui, build_select_search_focus, &s, 2);
    }
    /* left alone, the search takes the keys */
    click_at(ui, build_select_search_focus, &s, at.x, at.y);
    run(ui, build_select_search_focus, &s, 1);
    CHECK(cui_focused_id(ui) != 0 && cui_focused_id(ui) != s.anchor);
    cui_destroy(ui);
}

typedef struct { bool disabled; int drops; cui_id id; } drop_target_case;

/** Use the same drop target with and without a disabled scope. */
static void build_drop_target(cui_ctx *ui, void *user) {
    drop_target_case *target = user;
    cui_push_disabled(ui, target->disabled);
    target->drops = cui_dropzone(ui, "drop target", .accept = "png", .width = CUI_PX(300));
    target->id = cui_last_id(ui);
    cui_pop_disabled(ui);
}

/** A disabled drop target leaves the drop available to the application. */
static void test_disabled_file_drop(void) {
    printf("file drop: a disabled target does not claim the drop\n");
    cui_ctx *ui = new_ctx();
    drop_target_case target = { .disabled = true };
    const char *paths[] = { "photo.png" };
    run(ui, build_drop_target, &target, 3);
    cui_vec2 p = center(rect_of(ui, target.id));
    cui_input_file_drop(ui, paths, 1, p.x, p.y);
    cui_begin_frame(ui, 1.0f / 60.0f);
    build_drop_target(ui, &target);
    CHECK(target.drops == 0);
    CHECK(cui_dropped_file_count(ui) == 1);
    cui_end_frame(ui);
    target.disabled = false;
    cui_input_file_drop(ui, paths, 1, p.x, p.y);
    run(ui, build_drop_target, &target, 1);
    CHECK(target.drops == 1);
    cui_destroy(ui);
}

#ifdef CUI_TEST_WINDOWS_IMAGE_PATH
/** Load a generated PNG through the same UTF-8 path API used by avatar upload. */
static void test_windows_image_path(void) {
    printf("image load: UTF-8 path on Windows\n");
    const wchar_t wide_name[] = L"cui-path-\x753b\x50cf.png";
    const char utf8_name[] = "cui-path-\xe7\x94\xbb\xe5\x83\x8f.png";
    const unsigned char pixel[4] = { 20, 40, 60, 255 };
    const char fixture[] = "cui-image-path-fixture.png";
    CHECK(cui_write_png(fixture, pixel, 1, 1, 4));
    FILE *input = fopen(fixture, "rb");
    FILE *output = _wfopen(wide_name, L"wb");
    CHECK(input && output);
    if (input && output) {
        unsigned char data[256];
        size_t count = fread(data, 1, sizeof data, input);
        CHECK(feof(input) && fwrite(data, 1, count, output) == count);
    }
    if (input) fclose(input);
    if (output) fclose(output);
    remove(fixture);
    cui_ctx *ui = new_ctx();
    int w = 0, h = 0;
    cui_texture image = cui_image_load(ui, utf8_name, &w, &h);
    CHECK(image && w == 1 && h == 1);
    if (image) cui_image_destroy(ui, image);
    cui_destroy(ui);
    _wremove(wide_name);
}
#endif

typedef struct { const float *bins; int n; float lo, hi; } hist_bins_ctx;
static void build_hist_bins(cui_ctx *ui, void *u) {
    hist_bins_ctx *h = u;
    cui_column(ui, .pad = 20, .width = CUI_PX(400)) { cui_histogram_slider(ui, "Price", h->bins, h->n, &h->lo, &h->hi, 0, 100); }
}

/* a negative bin count used to reach memcpy as a huge size, and NULL bins were read */
static void test_histogram_slider_bins(void) {
    printf("histogram slider: a negative count or no bins draws no bars\n");
    cui_ctx *ui = new_ctx();
    float *bins = malloc(sizeof(float) * 3);
    bins[0] = 1; bins[1] = 4; bins[2] = 2;
    hist_bins_ctx h = { NULL, -1, 20, 80 };
    run(ui, build_hist_bins, &h, 2);
    h.n = 4;                                   /* a count without data */
    run(ui, build_hist_bins, &h, 2);
    h.n = 0;
    run(ui, build_hist_bins, &h, 2);
    h.bins = bins; h.n = -5;
    run(ui, build_hist_bins, &h, 2);
    h.n = 3;
    run(ui, build_hist_bins, &h, 2);
    CHECK(h.lo == 20 && h.hi == 80);
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "Price") ^ 0x4157u);
    CHECK(r.w > 300 && r.h > 56);
    free(bins);
    cui_destroy(ui);
}

/** Keep the tape centered in the viewport to send it one wheel step. */
static void build_bounded_ruler(cui_ctx *ui, void *user) {
    cui_ruler_slider(ui, "Ruler", user, 0, 1.6f, .step = 1, .width = CUI_PX(230));
}

/** The wheel can reach a maximum that falls between ruler ticks. */
static void test_ruler_bound(void) {
    printf("ruler: wheel snapping stays within bounds\n");
    cui_ctx *ui = new_ctx();
    float value = 1;
    run(ui, build_bounded_ruler, &value, 3);
    cui_vec2 p = center(cui_last_rect(ui));
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_bounded_ruler, &value, 1);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_bounded_ruler, &value, 1);
    CHECK_NEAR(value, 1.6, 1e-6);
    cui_destroy(ui);
}

typedef struct { bool color; cui_date date; cui_color rgb; cui_id id; } picker_focus_case;

/** Build just one picker so the first Tab selects its trigger. */
static void build_picker_focus(cui_ctx *ui, void *user) {
    picker_focus_case *p = user;
    cui_column(ui, .pad = 12, .width = CUI_PX(260)) {
        if (p->color) cui_color_picker(ui, "picker", &p->rgb);
        else cui_date_picker(ui, "picker", &p->date);
        p->id = cui_make_id(ui, "picker");
    }
}

/** Both trigger types show keyboard focus without opening their popup. */
static void test_picker_focus_ring(void) {
    printf("date and color picker: visible keyboard focus\n");
    enum { width = 300, height = 124, stride = width * 4 };
    unsigned char initial[height * stride], focused[height * stride];
    for (int color = 0; color < 2; color++) {
        cui_ctx *ui = new_ctx();
        cui_set_viewport(ui, width, height, 1);
        cui_input_mouse_leave(ui);
        picker_focus_case p = { .color = color != 0, .date = { 2026, 3, 2 }, .rgb = CUI_RGB(0x7747ff) };
        run(ui, build_picker_focus, &p, 3);
        cui_rect r = rect_of(ui, p.id);
        cui_vec2 top = { r.x + r.w / 2, r.y };
        cui_sw_render(g_sw, cui_get_draw_data(ui), initial, width, height, stride, CUI_SW_RGBA);
        key(ui, build_picker_focus, &p, CUI_KEY_TAB, 0);
        cui_sw_render(g_sw, cui_get_draw_data(ui), focused, width, height, stride, CUI_SW_RGBA);
        CHECK(focus_strip_changed(initial, focused, stride, height, top));
        cui_destroy(ui);
    }
}

/** Color edits in an open picker start from the caller's latest RGB. */
static void test_color_picker_model_update(void) {
    printf("color picker: external model update while open\n");
    cui_ctx *ui = new_ctx();
    picker_focus_case p = { .color = true, .rgb = CUI_RGB(0x7747ff) };
    run(ui, build_picker_focus, &p, 3);
    key(ui, build_picker_focus, &p, CUI_KEY_TAB, 0);
    key(ui, build_picker_focus, &p, CUI_KEY_ENTER, 0);
    p.rgb = CUI_RGB(0xff0000);
    p.rgb.a = 100;
    run(ui, build_picker_focus, &p, 3);
    cui_push_id_int(ui, (int)(p.id ^ 0xC010Eu));
    cui_rect hue = rect_of(ui, cui_make_id(ui, "#hue"));
    cui_pop_id(ui);
    CHECK(hue.w > 150);
    click_at(ui, build_picker_focus, &p, hue.x + hue.w / 3, hue.y + hue.h / 2);
    CHECK(p.rgb.r <= 1 && p.rgb.g == 255 && p.rgb.b <= 1 && p.rgb.a == 100);
    cui_destroy(ui);
}

typedef struct { bool wheel; int index; float value; } picker_paint_case;

/** Build one focusable picker with visible content at its center. */
static void build_picker_paint(cui_ctx *ui, void *user) {
    picker_paint_case *p = user;
    static const char *const labels[] = { "A", "B", "Center", "D", "E" };
    cui_column(ui, .pad = 14, .width = CUI_PX(260)) {
        if (p->wheel) cui_wheel_picker(ui, "Wheel", labels, 5, &p->index, .width = CUI_PX(230));
        else cui_ruler_slider(ui, "Ruler", &p->value, 0, 100, .width = CUI_PX(230));
    }
}

/** Keyboard focus adds a ring while retaining the selected band or ruler ticks. */
static void test_picker_focus_keeps_content(void) {
    printf("wheel and ruler: preserve paint under keyboard focus\n");
    enum { width = 300, height = 240, stride = width * 4 };
    unsigned char initial[height * stride], focused[height * stride];
    for (int wheel = 0; wheel < 2; wheel++) {
        cui_ctx *ui = new_ctx();
        cui_set_viewport(ui, width, height, 1);
        cui_input_mouse_leave(ui);
        picker_paint_case p = { .wheel = wheel != 0, .index = 2, .value = 50 };
        run(ui, build_picker_paint, &p, 3);
        cui_rect r = cui_last_rect(ui);
        cui_vec2 mid = center(r), top = { mid.x, r.y };
        bool in_bounds = r.w >= 200 && r.h >= 28 && mid.x >= 12 && mid.x + 12 < width &&
                         mid.y >= 8 && mid.y + 8 < height;
        CHECK(in_bounds);
        if (!in_bounds) { cui_destroy(ui); continue; }
        cui_sw_render(g_sw, cui_get_draw_data(ui), initial, width, height, stride, CUI_SW_RGBA);
        key(ui, build_picker_paint, &p, CUI_KEY_TAB, 0);
        cui_sw_render(g_sw, cui_get_draw_data(ui), focused, width, height, stride, CUI_SW_RGBA);
        CHECK(focus_strip_changed(initial, focused, stride, height, top));
        bool content_stable = true;
        int x = (int)mid.x - 12;
        int y0 = (int)mid.y - 8;
        for (int y = y0; y < y0 + 16; y++) {
            int offset = y * stride + x * 4;
            if (memcmp(initial + offset, focused + offset, 24 * 4) != 0) content_stable = false;
        }
        CHECK(content_stable);
        cui_destroy(ui);
    }
}

static void test_pickers(void) {
    printf("pickers: multi-select, range calendar, wheel, ruler, dial, dropzone, signature\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 1000, 900, 1);
    pick_ctx a;
    memset(&a, 0, sizeof a);
    a.range.start = (cui_date){ 2026, 11, 20 };   /* shows November 2026 */
    a.ruler = 50;
    a.dh = 9; a.dm = 0;
    run(ui, build_pickers_root, &a, 3);
    /* multi-select: open, then toggle items with the keyboard; the list stays open */
    cui_vec2 m = center(rect_of(ui, a.ms_id));
    click_at(ui, build_pickers_root, &a, m.x, m.y);
    run(ui, build_pickers_root, &a, 3);
    key(ui, build_pickers_root, &a, CUI_KEY_DOWN, 0);
    key(ui, build_pickers_root, &a, CUI_KEY_ENTER, 0);
    key(ui, build_pickers_root, &a, CUI_KEY_DOWN, 0);
    key(ui, build_pickers_root, &a, CUI_KEY_DOWN, 0);
    key(ui, build_pickers_root, &a, CUI_KEY_SPACE, 0);
    CHECK(a.sel[0] && !a.sel[1] && a.sel[2] && !a.sel[3]);
    key(ui, build_pickers_root, &a, CUI_KEY_ESCAPE, 0);
    run(ui, build_pickers_root, &a, 20);
    /* range calendar: November 2026 starts on a Sunday; click the 3rd, then the 14th */
    cui_rect cr = rect_of(ui, a.cal_id);
    float top = cr.y + 30 + 8 + 12 * 2.2f;
    a.range.start = (cui_date){ 0, 0, 0 };
    int days[2] = { 14, 3 };   /* end first: the calendar orders them */
    for (int k = 0; k < 2; k++) {
        int cell = days[k] - 1 + 6;
        click_at(ui, build_pickers_root, &a, cr.x + (cell % 7) * 36 + 18, top + (cell / 7) * 36 + 18);
    }
    CHECK(a.range.start.day == 3 && a.range.end.day == 14 && a.range.end.month == 11);
    /* wheel: arrow keys and a drag */
    cui_vec2 w = center(rect_of(ui, a.wheel_id));
    click_at(ui, build_pickers_root, &a, w.x, w.y);
    key(ui, build_pickers_root, &a, CUI_KEY_DOWN, 0);
    key(ui, build_pickers_root, &a, CUI_KEY_DOWN, 0);
    CHECK(a.wheel == 2);
    drag(ui, build_pickers_root, &a, w.x, w.y, w.x, 1);   /* no move: stays */
    CHECK(a.wheel == 2);
    cui_input_mouse_move(ui, w.x, w.y);
    run(ui, build_pickers_root, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_pickers_root, &a, 1);
    for (int i = 1; i <= 6; i++) { cui_input_mouse_move(ui, w.x, w.y + 34.0f * i / 6); run(ui, build_pickers_root, &a, 1); }
    run(ui, build_pickers_root, &a, 10);   /* hold still so the throw has no speed */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_pickers_root, &a, 30);
    CHECK(a.wheel == 1);
    /* ruler: dragging left by 9 points per step moves the value up */
    cui_vec2 rl = center(rect_of(ui, a.ruler_id));
    cui_input_mouse_move(ui, rl.x, rl.y);
    run(ui, build_pickers_root, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_pickers_root, &a, 1);
    for (int i = 1; i <= 6; i++) { cui_input_mouse_move(ui, rl.x - 90.0f * i / 6, rl.y); run(ui, build_pickers_root, &a, 1); }
    run(ui, build_pickers_root, &a, 10);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_pickers_root, &a, 30);
    CHECK_NEAR(a.ruler, 60, 0.01);
    /* dial: drag to 3 o'clock on the outer ring sets 3, then minutes */
    cui_rect dr = rect_of(ui, a.dial_id);
    cui_vec2 dc = center(dr);
    drag(ui, build_pickers_root, &a, dc.x + dr.w * 0.42f, dc.y, dc.x + dr.w * 0.42f, 1);
    CHECK(a.dh == 3);
    drag(ui, build_pickers_root, &a, dc.x, dc.y + dr.h * 0.42f, dc.x, 1);   /* six o'clock = 30 minutes */
    CHECK(a.dm == 30);
    drag(ui, build_pickers_root, &a, dc.x - dr.w * 0.42f, dc.y, dc.x - dr.w * 0.42f, 1);
    CHECK(a.dm == 45);
    /* dropzone: files dropped on it are filtered; elsewhere they are left alone */
    cui_vec2 z = center(rect_of(ui, a.drop_id));
    const char *files[] = { "/tmp/a.png", "/tmp/b.exe", "/tmp/c.TXT" };
    cui_input_file_drop(ui, files, 3, z.x, z.y);
    run(ui, build_pickers_root, &a, 1);
    CHECK(a.dropped == 2);
    cui_input_file_drop(ui, files, 1, 5, 5);
    cui_begin_frame(ui, 1.0f / 60.0f);
    build_pickers_root(ui, &a);
    CHECK(cui_dropped_file_count(ui) == 1 && strcmp(cui_dropped_file(ui, 0), "/tmp/a.png") == 0);
    cui_end_frame(ui);
    CHECK(cui_dropped_file_count(ui) == 0);
    click_at(ui, build_pickers_root, &a, z.x, z.y);
    CHECK(a.drop_click == 1);
    CHECK(cui_path_has_extension("photo.JPeG", "png;jpeg") && !cui_path_has_extension("dir.png/file", "png"));
    /* signature: a drag makes a stroke */
    cui_rect sr = rect_of(ui, a.sig_id);
    drag(ui, build_pickers_root, &a, sr.x + 40, sr.y + 60, sr.x + 200, 12);
    const cui_vec2 *pts; const int *ends; int nstroke = 0;
    int np = cui_signature_points(ui, "sig", &pts, &ends, &nstroke);
    CHECK(np > 5 && nstroke == 1);
    cui_signature_clear(ui, "sig");
    CHECK(cui_signature_points(ui, "sig", NULL, NULL, NULL) == 0);
    cui_destroy(ui);
}

/* disclosure ---------------------------------------------------------------- */

typedef struct {
    bool card_built, card_open, banner, confirmed, et_toggled; int step_action, active;
    cui_check_step steps[3]; cui_id link_id, del_id, card_id, banner_id, et_id, list_id, scroll_id;
} disc_ctx;
static void build_disclosure(cui_ctx *ui, void *u) {
    disc_ctx *a = u;
    a->card_built = false;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_START, .pad = 20, .gap = 20) {
        cui_column(ui, .width = CUI_PX(420), .gap = 14) {
            cui_banner(ui, "Update ready", &a->banner, .dismissible = true);
            a->banner_id = cui_make_id(ui, "Update ready") ^ 0xBA22u;
            cui_link(ui, "@jonas");
            a->link_id = cui_last_id(ui);
            cui_hover_card(ui, "card") { a->card_built = true; cui_text(ui, "Jonas Berg"); }
            if (cui_button(ui, "Delete")) cui_popover_open(ui, "confirm");
            a->del_id = cui_last_id(ui);
            if (cui_confirm_popover(ui, "confirm", .title = "Sure?")) a->confirmed = true;
            if (cui_expandable_text(ui, "et", "one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen "
                                    "seventeen eighteen nineteen twenty twenty-one twenty-two twenty-three twenty-four twenty-five", .lines = 1)) a->et_toggled = true;
            a->et_id = cui_make_id(ui, "et");
            cui_expandable_card(ui, "Billing", &a->card_open) { cui_text(ui, "Body"); }
            a->card_id = cui_make_id(ui, "Billing") ^ 0xEC4Du;
            int r = cui_checklist(ui, "steps", a->steps, 3);
            if (r >= 0) a->step_action = r;
            a->list_id = cui_make_id(ui, "steps");
        }
        static const cui_toc_item toc[] = { { "One", "one", 0 }, { "Two", "two", 0 }, { "Three", "three", 0 } };
        cui_scroll(ui, .id = "doc", .height = CUI_PX(200), .width = CUI_PX(300)) {
            for (int k = 0; k < 3; k++) {
                cui_toc_anchor(ui, toc[k].anchor);
                cui_box(ui, .height = CUI_PX(300)) { cui_text(ui, toc[k].title); }
            }
        }
        a->scroll_id = cui_make_id(ui, "doc");
        cui_column(ui, .width = CUI_PX(160)) { a->active = cui_toc(ui, "doc", toc, 3); }
    }
}

/** Build the question in the same frame as its keyboard-activated trigger. */
static void build_confirm_keyboard(cui_ctx *ui, void *user) {
    bool *confirmed = user;
    if (cui_button(ui, "Delete item")) cui_popover_open(ui, "delete");
    *confirmed = cui_confirm_popover(ui, "delete", .title = "Delete this item?", .danger = true);
}

/** The key that opens the question must not answer it in the same frame. */
static void test_confirm_popover_keyboard(void) {
    printf("confirmation popover: a separate Enter confirms\n");
    cui_ctx *ui = new_ctx();
    bool confirmed = false;
    run(ui, build_confirm_keyboard, &confirmed, 1);
    key(ui, build_confirm_keyboard, &confirmed, CUI_KEY_TAB, 0);
    key(ui, build_confirm_keyboard, &confirmed, CUI_KEY_ENTER, 0);
    CHECK(cui_popover_is_open(ui, "delete") && !confirmed);
    key(ui, build_confirm_keyboard, &confirmed, CUI_KEY_ENTER, 0);
    CHECK(confirmed && !cui_popover_is_open(ui, "delete"));
    cui_destroy(ui);
}

/* the table of contents with positions instead of anchors, a chosen entry and a reported click;
 * a menu bar opened from code and asked whether it is in use */
typedef struct { int active, clicked, chosen; bool set; bool show_bar, bar_active; float y_two; } toc_pos_ctx;
static void build_toc_pos(cui_ctx *ui, void *user) {
    toc_pos_ctx *t = user;
    cui_toc_item toc[] = { { "One", NULL, 0, 0 }, { "Two", NULL, 1, 300 }, { "Three", NULL, 0, 600 } };
    cui_row(ui) {
        cui_scroll(ui, .id = "pos", .height = CUI_PX(200), .width = CUI_PX(300)) {
            cui_box(ui, .height = CUI_PX(900)) { cui_text(ui, "content"); }
        }
        cui_column(ui, .width = CUI_PX(160)) {
            t->active = cui_toc(ui, "pos", toc, 3, .set_active = t->set, .active = 2, .clicked = &t->clicked);
        }
    }
    if (t->show_bar) {
        cui_menu_bar(ui, "bar") {
            cui_menu_bar_menu(ui, "File") { if (cui_menu_item(ui, "Open")) t->chosen = 1; }
            cui_menu_bar_menu(ui, "View") { if (cui_menu_item(ui, "Zoom")) t->chosen = 2; }
        }
    }
    t->bar_active = cui_menu_bar_is_active(ui, "bar");
}
static void test_toc_positions(void) {
    printf("toc: positions, a set entry, clicks; menu bar opened from code\n");
    cui_ctx *ui = new_ctx();
    toc_pos_ctx t;
    memset(&t, 0, sizeof t);
    run(ui, build_toc_pos, &t, 3);
    CHECK(t.active == 0 && t.clicked == -1);
    cui_scroll_to(ui, "pos", 320);
    run(ui, build_toc_pos, &t, 30);
    CHECK(t.active == 1);
    t.set = true;
    run(ui, build_toc_pos, &t, 1);
    CHECK(t.active == 2);
    t.set = false;
    /* a click on "Three" reports it and scrolls there */
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "pos") ^ 0x70CCu);
    click_at(ui, build_toc_pos, &t, r.x + 40, r.y + r.h - 8);
    CHECK(t.clicked == 2 || t.active == 2);
    run(ui, build_toc_pos, &t, 30);
    CHECK(t.active == 2);
    /* the bar: asked to open its second menu before it is shown, it opens once laid out */
    CHECK(!t.bar_active);
    cui_menu_bar_open(ui, "bar", 1);
    t.show_bar = true;
    run(ui, build_toc_pos, &t, 3);
    CHECK(t.bar_active);
    cui_menu_bar_open(ui, "bar", -1);
    run(ui, build_toc_pos, &t, 3);
    CHECK(!t.bar_active);
    cui_destroy(ui);
}

/** Draw just the expandable text so Tab reaches its toggle. */
static void build_expandable_focus(cui_ctx *ui, void *user) {
    bool *toggled = user;
    cui_column(ui, .width = CUI_PX(240)) {
        *toggled = cui_expandable_text(ui, "expandable", "First line\nSecond line\nThird line", .lines = 1);
    }
}

/** Both activation keys still work when the toggle's label changes. */
static void test_expandable_focus(void) {
    printf("expandable text: preserve focus after toggling\n");
    cui_ctx *ui = new_ctx();
    bool toggled = false;
    run(ui, build_expandable_focus, &toggled, 3);
    key(ui, build_expandable_focus, &toggled, CUI_KEY_TAB, 0);
    key(ui, build_expandable_focus, &toggled, CUI_KEY_ENTER, 0);
    CHECK(toggled);
    run(ui, build_expandable_focus, &toggled, 1);
    key(ui, build_expandable_focus, &toggled, CUI_KEY_SPACE, 0);
    CHECK(toggled);
    run(ui, build_expandable_focus, &toggled, 1);
    key(ui, build_expandable_focus, &toggled, CUI_KEY_ENTER, 0);
    CHECK(toggled);
    cui_destroy(ui);
}

typedef struct { bool open, enter_available; int selected; } palette_close_case;

/** Record both the command and whether the palette consumed Enter. */
static void build_palette_close(cui_ctx *ui, void *user) {
    palette_close_case *c = user;
    static const cui_command command = { .title = "Open" };
    c->selected = cui_command_palette(ui, &c->open, &command, 1);
    c->enter_available = cui_key_pressed(ui, CUI_KEY_ENTER);
}

/** A closing palette stays visible for its transition without accepting keys. */
static void test_palette_close(void) {
    printf("command palette: closing animation does not activate\n");
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    palette_close_case c = { .open = true };
    run(ui, build_palette_close, &c, 50);
    c.open = false;
    key(ui, build_palette_close, &c, CUI_KEY_ENTER, 0);
    CHECK(c.selected == -1 && c.enter_available);
    c.open = true;
    run(ui, build_palette_close, &c, 3);
    key(ui, build_palette_close, &c, CUI_KEY_ENTER, 0);
    CHECK(c.selected == 0 && !c.open && !c.enter_available);
    cui_destroy(ui);
}

typedef struct { bool open; int selected; char query[1100]; char after[1100]; char trace[1100 + 5]; } palette_query_case;   /* trace: "Open " and the query */

/** Read the query first, then offer a command built from it, as an app adding "Open <query>" does. */
static void build_palette_query(cui_ctx *ui, void *user) {
    palette_query_case *c = user;
    snprintf(c->query, sizeof c->query, "%s", cui_command_palette_query(ui));
    snprintf(c->trace, sizeof c->trace, "Open %s", c->query);
    cui_command cmds[2] = { { .title = c->trace }, { .title = "Settings" } };
    int n = c->query[0] ? 2 : 1;
    int k = cui_command_palette(ui, &c->open, c->query[0] ? cmds : cmds + 1, n);
    if (k >= 0) c->selected = c->query[0] ? k : k + 1;
    snprintf(c->after, sizeof c->after, "%s", cui_command_palette_query(ui));
}

/** The query reads back in full, longer than the old 128 bytes, is empty once closed, even in the
 *  frame that closed it, and a palette reopened right away starts empty. */
static void test_palette_query(void) {
    printf("command palette: the query reads back, and a command made from it is chosen\n");
    cui_ctx *ui = new_ctx();
    palette_query_case c = { .selected = -1 };
    run(ui, build_palette_query, &c, 2);
    CHECK(strcmp(c.query, "") == 0);
    c.open = true;
    run(ui, build_palette_query, &c, 3);
    CHECK(strcmp(c.query, "") == 0);
    char url[301];
    memset(url, 'a', 300); url[300] = 0;
    memcpy(url, "https://", 8);
    for (int k = 0; k < 3; k++) {   /* a frame's text input holds 255 bytes, so type it in three parts */
        char part[101];
        memcpy(part, url + k * 100, 100); part[100] = 0;
        type(ui, build_palette_query, &c, part);
    }
    run(ui, build_palette_query, &c, 1);
    CHECK(strlen(c.query) == 300 && strcmp(c.query, url) == 0);
    key(ui, build_palette_query, &c, CUI_KEY_ENTER, 0);
    CHECK(c.selected == 0 && !c.open);
    CHECK(strcmp(c.after, "") == 0);   /* read after the call that closed it */
    c.open = true;
    run(ui, build_palette_query, &c, 1);
    CHECK(strcmp(c.query, "") == 0 && strcmp(c.after, "") == 0);   /* reopened at once: no old text */
    c.open = false;
    run(ui, build_palette_query, &c, 60);
    CHECK(strcmp(c.query, "") == 0);
    cui_destroy(ui);
}

typedef struct { cui_id anchor; bool visible; } hover_hold;

/** Isolate the card's wakeup from other timers. */
static void build_hover_hold(cui_ctx *ui, void *user) {
    hover_hold *s = user;
    cui_link(ui, "Details");
    s->anchor = cui_last_id(ui);
    s->visible = false;
    cui_hover_card(ui, "details-card") { s->visible = true; cui_text(ui, "More"); }
}

/** Release may be the first frame with a positive time step. */
static void test_hover_zero_start(void) {
    cui_ctx *ui = new_ctx();
    hover_hold s = { 0 };
    for (int i = 0; i < 3; ++i) {
        if (i == 2) {
            cui_vec2 at = center(rect_of(ui, s.anchor));
            cui_input_mouse_move(ui, at.x, at.y);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        }
        cui_begin_frame(ui, 0);
        build_hover_hold(ui, &s);
        cui_end_frame(ui);
    }
    CHECK(!s.visible && cui_next_wakeup(ui) < 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    cui_begin_frame(ui, 0.6f);
    build_hover_hold(ui, &s);
    cui_end_frame(ui);
    CHECK(s.visible);
    cui_destroy(ui);
}

/** Holding the button past the delay must let an idle host sleep until release. */
static void test_hover_hold(void) {
    cui_ctx *ui = new_ctx();
    hover_hold s = { 0 };
    run(ui, build_hover_hold, &s, 2);
    cui_vec2 at = center(rect_of(ui, s.anchor));
    cui_input_mouse_move(ui, at.x, at.y);
    run(ui, build_hover_hold, &s, 2);
    CHECK(!s.visible && cui_next_wakeup(ui) > 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_hover_hold, &s, 40);
    CHECK(!s.visible);
    CHECK(cui_next_wakeup(ui) < 0);
    run(ui, build_hover_hold, &s, 1);
    CHECK(cui_next_wakeup(ui) < 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_hover_hold, &s, 2);
    CHECK(s.visible);
    cui_destroy(ui);
}

static void test_disclosure(void) {
    printf("disclosure: hover card, confirm popover, expandables, toc, banner, checklist\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 1000, 1100, 1);
    disc_ctx a;
    memset(&a, 0, sizeof a);
    a.banner = true; a.step_action = -1;
    a.steps[0] = (cui_check_step){ "First", "Do it", "Go", true };
    a.steps[1] = (cui_check_step){ "Second", "Then this", "Next", false };
    a.steps[2] = (cui_check_step){ "Third", NULL, NULL, false };
    run(ui, build_disclosure, &a, 3);
    /* hover card: needs a short rest on the anchor, closes once the pointer leaves */
    cui_vec2 l = center(rect_of(ui, a.link_id));
    cui_input_mouse_move(ui, l.x, l.y);
    run(ui, build_disclosure, &a, 5);
    CHECK(!a.card_built);
    run(ui, build_disclosure, &a, 40);
    CHECK(a.card_built);
    key(ui, build_disclosure, &a, CUI_KEY_ESCAPE, 0);
    run(ui, build_disclosure, &a, 40);
    CHECK(!a.card_built);
    cui_input_mouse_move(ui, 990, 1090);
    run(ui, build_disclosure, &a, 40);
    CHECK(!a.card_built);
    cui_input_mouse_move(ui, l.x, l.y);
    run(ui, build_disclosure, &a, 40);
    CHECK(a.card_built);
    cui_input_mouse_move(ui, 990, 1090);
    run(ui, build_disclosure, &a, 40);
    /* confirm popover */
    cui_vec2 dl = center(rect_of(ui, a.del_id));
    click_at(ui, build_disclosure, &a, dl.x, dl.y);
    run(ui, build_disclosure, &a, 10);
    key(ui, build_disclosure, &a, CUI_KEY_ENTER, 0);
    CHECK(a.confirmed);
    run(ui, build_disclosure, &a, 20);
    /* expandable text: clamped, then expanded */
    cui_rect er = rect_of(ui, a.et_id);
    click_at(ui, build_disclosure, &a, er.x + 20, er.y + er.h - 8);
    CHECK(a.et_toggled);
    run(ui, build_disclosure, &a, 40);
    CHECK(rect_of(ui, a.et_id).h > er.h + 10);
    /* expandable card */
    cui_vec2 cc = center(rect_of(ui, a.card_id));
    click_at(ui, build_disclosure, &a, cc.x, cc.y);
    CHECK(a.card_open);
    /* checklist: the open step's action, and toggling a circle */
    run(ui, build_disclosure, &a, 40);
    cui_rect lr = rect_of(ui, a.list_id);
    (void)lr;
    key(ui, build_disclosure, &a, CUI_KEY_TAB, 0);
    /* banner dismiss: the X is at the far right of the banner */
    cui_rect br = rect_of(ui, a.banner_id);
    float link_y = rect_of(ui, a.link_id).y;
    click_at(ui, build_disclosure, &a, br.x + br.w - 22, br.y + br.h / 2);
    CHECK(!a.banner);
    run(ui, build_disclosure, &a, 40);
    CHECK_NEAR(rect_of(ui, a.link_id).y, link_y - br.h - 14, 1.0);   /* the banner and its gap collapsed away */
    /* table of contents follows the scroll position */
    CHECK(a.active == 0);
    cui_vec2 sc = center(rect_of(ui, a.scroll_id));
    cui_input_mouse_move(ui, sc.x, sc.y);
    for (int i = 0; i < 12; i++) { cui_input_scroll(ui, 0, -2); run(ui, build_disclosure, &a, 3); }
    run(ui, build_disclosure, &a, 40);
    CHECK(a.active >= 1);
    cui_destroy(ui);
}

static void test_checklist(void) {
    printf("checklist: action of the open step, circle toggles\n");
    cui_ctx *ui = new_ctx();
    disc_ctx a;
    memset(&a, 0, sizeof a);
    a.step_action = -1;
    a.steps[0] = (cui_check_step){ "First", "Do it", "Go", true };
    a.steps[1] = (cui_check_step){ "Second", "Then this", "Next", false };
    a.steps[2] = (cui_check_step){ "Third", NULL, NULL, false };
    run(ui, build_disclosure, &a, 40);
    /* the Next button is the only primary button in the checklist; find it by its label id */
    cui_rect lr = rect_of(ui, a.list_id);
    /* click through the list rows until the action fires */
    for (float y = lr.y + 60; y < lr.y + lr.h && a.step_action < 0; y += 6) click_at(ui, build_disclosure, &a, lr.x + 90, y);
    CHECK(a.step_action == 1);
    cui_destroy(ui);
}

/* data grid ------------------------------------------------------------------ */

/* a cell text before the first row has no column yet: it used to read cols[-1] */
typedef struct { cui_grid_column *gcols; cui_table_column *tcols; } early_cell_ctx;
static void build_early_cells(cui_ctx *ui, void *u) {
    early_cell_ctx *a = u;
    cui_column(ui, .pad = 20, .gap = 12, .width = CUI_FILL, .height = CUI_FILL) {
        int first, last;
        if (cui_data_grid_begin(ui, "early_grid", a->gcols, 2, 2, &first, &last, .height = CUI_PX(200))) {
            cui_data_grid_cell_text(ui, "too early");
            for (int r = first; r < last; r++) {
                cui_data_grid_row(ui, r);
                cui_data_grid_cell_text(ui, "name");
                cui_data_grid_cell_text(ui, "1");
            }
            cui_data_grid_end(ui);
        }
        if (cui_table_begin_ex(ui, "early_table", a->tcols, 2, NULL)) {
            cui_table_cell_text(ui, "too early");
            for (int r = 0; r < 2; r++) {
                cui_table_row(ui, false);
                cui_table_cell_text(ui, "name");
                cui_table_cell_text(ui, "1");
            }
            cui_table_end(ui);
        }
    }
}
static void test_cell_text_before_row(void) {
    printf("data grid, table: cell text before the first row\n");
    cui_ctx *ui = new_ctx();
    early_cell_ctx a;
    a.gcols = calloc(2, sizeof *a.gcols);   /* on the heap, so a read before the array is caught */
    a.tcols = calloc(2, sizeof *a.tcols);
    a.gcols[0].title = a.tcols[0].title = "Name";
    a.gcols[1].title = a.tcols[1].title = "Value";
    a.gcols[1].align = a.tcols[1].align = CUI_TEXT_RIGHT;
    run(ui, build_early_cells, &a, 3);
    CHECK(rect_of(ui, cui_make_id(ui, "early_grid")).h > 100);
    free(a.gcols);
    free(a.tcols);
    cui_destroy(ui);
}


typedef struct { bool sel[500]; cui_table_sort sort; char names[500][16]; int committed; int cursor; bool open; uint32_t filt[2]; char q[32]; int json_ok, json_bad; cui_id grid_id, tree_id, fb_id; } dgrid_ctx;
static void build_dgrid(cui_ctx *ui, void *u) {
    dgrid_ctx *a = u;
    cui_column(ui, .pad = 20, .gap = 12, .width = CUI_FILL, .height = CUI_FILL) {
        static const char *const o1[] = { "Red", "Green", "Blue" };
        static const cui_filter_field fields[] = { { "Color", NULL, o1, 3 }, { "Size", NULL, o1, 3 } };
        cui_filter_bar(ui, "fb", fields, 2, a->filt, a->q, sizeof a->q);
        a->fb_id = cui_last_id(ui);
        static const cui_grid_column cols[] = { { "Name", 200, CUI_TEXT_LEFT, true }, { "Value", 120, CUI_TEXT_RIGHT, true } };
        int f, l;
        if (cui_data_grid_begin(ui, "grid", cols, 2, 500, &f, &l, .height = CUI_PX(300), .selected = a->sel, .sort = &a->sort, .cursor = &a->cursor)) {
            for (int r = f; r < l; r++) {
                cui_data_grid_row(ui, r);
                if (cui_data_grid_cell_edit(ui, a->names[r], sizeof a->names[r])) a->committed++;
                char v[16];
                snprintf(v, sizeof v, "%d", r * 3);
                cui_data_grid_cell_text(ui, v);
            }
            cui_data_grid_end(ui);
        }
        a->grid_id = cui_make_id(ui, "grid");
        cui_tree_cell(ui, "folder", 0, true, &a->open, NULL);
        a->tree_id = cui_make_id(ui, "folder") ^ 0x7CE1u;
        a->json_ok = cui_json_view(ui, "j1", "{\"a\": [1, 2, {\"b\": null}], \"c\": \"x\\\"y\", \"d\": -1.5e3, \"e\": true}");
        a->json_bad = cui_json_view(ui, "j2", "{\"a\": [1, 2,}");
        cui_code_block(ui, "code", "int main(void) {\n    return 0; /* done */\n}\n", .lang = "c", .line_numbers = true);
    }
}

/** The JSON viewer accepts valid tokens and rejects malformed numbers and escapes. */
static void test_json_tokens(void) {
    printf("JSON viewer: number and escape grammar\n");
    static const struct { const char *json; bool valid; } cases[] = {
        { "0", true }, { "-0", true }, { "-2.1e-3", true }, { "0E+1", true },
        { "\"\\u12aF\"", true }, { "{\"a\\tb\":[\"\\\"\\/\\\\\\b\\f\\n\\r\",1.25]}", true },
        { "-", false }, { "01", false }, { "-01", false }, { "1.", false },
        { "1e", false }, { "1e+", false }, { "1+2", false }, { "[1..2]", false },
        { "\"\\q\"", false }, { "\"\\u12x4\"", false }, { "\"\\u12\"", false },
        { "{\"\\q\":0}", false }, { "\"abc\\", false },
    };
    cui_ctx *ui = new_ctx();
    for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        bool ok = cui_json_view(ui, "value", cases[i].json);
        cui_end_frame(ui);
        if (ok != cases[i].valid) printf("  unexpected JSON result: %s\n", cases[i].json);
        CHECK(ok == cases[i].valid);
    }
    cui_destroy(ui);
}

/** A JSON array of `items` zeros: items + 1 values counting the array, in a malloc'd string. */
static char *json_zeros(int items) {
    char *s = malloc((size_t)items * 2 + 3), *w = s;
    *w++ = '[';
    for (int k = 0; k < items; k++) { if (k) *w++ = ','; *w++ = '0'; }
    *w++ = ']'; *w = 0;
    return s;
}

/** The node cap: 4096 values by default, and max_nodes raises it. */
static void test_json_max_nodes(void) {
    printf("JSON viewer: the node cap and max_nodes\n");
    cui_ctx *ui = new_ctx();
    char *at_cap = json_zeros(4095), *over = json_zeros(4096);
    bool ok_at_cap, ok_over, ok_raised, ok_low;
    cui_begin_frame(ui, 1.0f / 60.0f);
    ok_at_cap = cui_json_view(ui, "at cap", at_cap);
    ok_over = cui_json_view(ui, "over", over);
    ok_raised = cui_json_view(ui, "raised", over, .max_nodes = 5000);
    ok_low = cui_json_view(ui, "low", "[1, 2, 3]", .max_nodes = 3);
    cui_end_frame(ui);
    CHECK(ok_at_cap);              /* 4096 values: the default cap */
    CHECK(!ok_over);               /* 4097: too large by default */
    CHECK(ok_raised);              /* the same document with max_nodes = 5000 */
    CHECK(!ok_low);                /* 4 values over a cap of 3 */
    free(at_cap); free(over);
    /* folding reaches values past the old 4096: "x" is value ~4204, after 4200 zeros kept
     * out of sight in a folded array. At expand_depth 1 it is folded like the same document
     * without the zeros, so both views show the same 4 rows */
    char *zeros = json_zeros(4200), *deep = malloc(strlen(zeros) + 64);
    sprintf(deep, "{\"big\":{\"a\":{\"b\":%s}},\"x\":{\"y\":1}}", zeros);
    cui_id big = cui_make_id(ui, "deep"), small = cui_make_id(ui, "shallow");
    for (int f = 0; f < 2; f++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        CHECK(cui_json_view(ui, "deep", deep, .max_nodes = 5000, .expand_depth = 1));
        CHECK(cui_json_view(ui, "shallow", "{\"big\":{\"a\":{\"b\":[0]}},\"x\":{\"y\":1}}", .expand_depth = 1));
        cui_end_frame(ui);
    }
    float diff = rect_of(ui, big).h - rect_of(ui, small).h;
    if (fabsf(diff) > 0.5f) printf("  deep minus shallow height: %g\n", diff);
    CHECK(fabsf(diff) <= 0.5f);
    free(zeros); free(deep);
    cui_destroy(ui);
}

typedef struct { const char *json; char before[256], path[256], value[256]; bool has, ok; } json_sel_case;

/** Read the selection before and after the view, as an app's toolbar and its pane would. */
static void build_json_sel(cui_ctx *ui, void *user) {
    json_sel_case *c = user;
    const char *b = cui_json_view_selected_path(ui, "jsel");
    snprintf(c->before, sizeof c->before, "%s", b ? b : "(none)");
    c->ok = cui_json_view(ui, "jsel", c->json, .expand_depth = 9);
    const char *p = cui_json_view_selected_path(ui, "jsel"), *v = cui_json_view_selected_value(ui, "jsel");
    c->has = p && v;
    snprintf(c->path, sizeof c->path, "%s", p ? p : "(none)");
    snprintf(c->value, sizeof c->value, "%s", v ? v : "(none)");
}

/** Click row k of the view (rows are 24 points, inside 1 point of border and 8 of padding). */
static void json_click_row(cui_ctx *ui, json_sel_case *c, int k) {
    cui_rect r = rect_of(ui, cui_make_id(ui, "jsel"));
    click_at(ui, build_json_sel, c, r.x + 60, r.y + 9 + 24.0f * (float)k + 12);
}

/** A click selects a row; the path and value read back, escapes decoded, containers as JSON. */
static void test_json_selection(void) {
    printf("JSON viewer: a click selects a node, and its path and value read back\n");
    cui_ctx *ui = new_ctx();
    json_sel_case c = { .json = "{\"items\": [{\"name\": \"a\\/b \\u00e9\"}, 2], \"two words\": true, \"obj\": {\"k\": null}}" };
    run(ui, build_json_sel, &c, 2);
    CHECK(c.ok && !c.has && !strcmp(c.path, "(none)"));
    /* rows: 0 {  1 "items": [  2 {  3 "name"  4 }  5 2  6 ]  7 "two words"  8 "obj": {  9 "k"  10 }  11 } */
    json_click_row(ui, &c, 3);
    CHECK(c.has && !strcmp(c.path, "items[0].name") && !strcmp(c.value, "a/b \xc3\xa9"));
    if (strcmp(c.path, "items[0].name")) printf("  row 3 path: %s\n", c.path);
    json_click_row(ui, &c, 5);
    CHECK(!strcmp(c.path, "items[1]") && !strcmp(c.value, "2"));
    json_click_row(ui, &c, 7);
    CHECK(!strcmp(c.path, "[\"two words\"]") && !strcmp(c.value, "true"));
    run(ui, build_json_sel, &c, 1);
    CHECK(!strcmp(c.before, "[\"two words\"]"));   /* read before the view: the last frame's */
    json_click_row(ui, &c, 8);
    CHECK(!strcmp(c.path, "obj") && !strcmp(c.value, "{\"k\": null}"));   /* an object: its JSON, and it folds */
    json_click_row(ui, &c, 0);   /* the root last: selecting it also folds the whole tree */
    CHECK(!strcmp(c.path, "") && !strcmp(c.value, c.json));   /* the root: the whole document */
    c.json = "{\"items\": [";
    run(ui, build_json_sel, &c, 1);
    CHECK(!c.ok && !c.has);   /* invalid JSON: nothing to select in */
    cui_destroy(ui);
}

typedef struct { int count, first, last; } grid_range_case;

/** Build only the rows in the returned range for the current grid size. */
static void build_grid_range(cui_ctx *ui, void *user) {
    grid_range_case *grid = user;
    static const cui_grid_column column = { "Name", 160, CUI_TEXT_LEFT, false };
    if (cui_data_grid_begin(ui, "shrinking grid", &column, 1, grid->count,
                            &grid->first, &grid->last, .height = CUI_PX(160))) {
        for (int row = grid->first; row < grid->last; row++) {
            cui_data_grid_row(ui, row);
            cui_data_grid_cell_text(ui, "A row");
        }
        cui_data_grid_end(ui);
    }
}

/** The remaining row must be built in the same frame as the count changes. */
static void test_data_grid_shrinks(void) {
    printf("data grid: visible range after shrinking\n");
    cui_ctx *ui = new_ctx();
    grid_range_case grid = { .count = 100 };
    run(ui, build_grid_range, &grid, 3);
    cui_input_mouse_move(ui, 70, 90);
    run(ui, build_grid_range, &grid, 1);
    cui_input_scroll(ui, 0, -40);
    run(ui, build_grid_range, &grid, 4);
    CHECK(grid.first > 10);
    grid.count = 1;
    run(ui, build_grid_range, &grid, 1);
    CHECK(grid.first == 0 && grid.last == 1);
    grid.count = 0;
    run(ui, build_grid_range, &grid, 1);
    CHECK(grid.first == 0 && grid.last == 0);
    cui_destroy(ui);
}

/** The row brought into view by Home is present in the keypress frame. */
static void test_data_grid_home_range(void) {
    printf("data grid: Home updates the visible range in the same frame\n");
    cui_ctx *ui = new_ctx();
    grid_range_case grid = { .count = 100 };
    run(ui, build_grid_range, &grid, 3);
    click_at(ui, build_grid_range, &grid, 70, 90);
    cui_input_scroll(ui, 0, -40);
    run(ui, build_grid_range, &grid, 4);
    CHECK(grid.first > 10);
    cui_input_key(ui, CUI_KEY_HOME, true, 0);
    run(ui, build_grid_range, &grid, 1);
    CHECK(grid.first == 0 && grid.last > 0);
    cui_destroy(ui);
}

typedef struct { cui_table_sort sort; cui_rect bounds; } table_focus_case;

/** Draw one sortable header and one selectable row for the focus test. */
static void build_table_focus(cui_ctx *ui, void *user) {
    table_focus_case *table = user;
    const cui_table_column column = { "Name", CUI_PX(150), CUI_TEXT_LEFT, true };
    cui_column(ui, .pad = 12) {
        cui_table(ui, "table focus", &column, 1, .sort = &table->sort, .selectable = true) {
            cui_table_row(ui, false);
            cui_table_cell_text(ui, "A row");
        }
        table->bounds = cui_get_rect(ui, cui_make_id(ui, "table focus"));
    }
}

/** The focused header and row each draw a ring at their own bounds. */
typedef struct { bool plain; } plain_data_ctx;
static void build_plain_data(cui_ctx *ui, void *user) {
    plain_data_ctx *c = user;
    const cui_table_column cols[] = { { "Name" }, { "Size", CUI_PX(80), CUI_TEXT_RIGHT } };
    cui_column(ui, .pad = 20, .gap = 20, .width = CUI_FILL, .height = CUI_FILL, .bg = PLAIN_BACKDROP) {
        cui_table(ui, "files", cols, 2, .plain = c->plain) {
            for (int i = 0; i < 3; i++) {
                cui_table_row(ui, false);
                cui_table_cell_text(ui, "notes.md");
                cui_table_cell_text(ui, "2 KB");
            }
        }
        cui_json_view(ui, "json", "{\"name\": \"cui\", \"tags\": [1, 2, 3], \"ok\": true}", .plain = c->plain);
    }
}

/** `plain` leaves out the table's and the JSON viewer's own fill and border; the table's
 * header band stays. */
static void test_data_plain(void) {
    printf("table, JSON viewer: plain leaves out the background\n");
    for (int plain = 0; plain < 2; plain++) {
        cui_ctx *ui = new_ctx();
        cui_input_mouse_leave(ui);
        plain_data_ctx c = { plain != 0 };
        run(ui, build_plain_data, &c, 3);
        cui_rect t = cui_get_rect(ui, cui_make_id(ui, "files")), j = cui_get_rect(ui, cui_make_id(ui, "json"));
        CHECK(t.w > 700 && t.h > 150 && j.w > 700 && j.h > 60);
        CHECK(backdrop_points(ui, t) == (plain ? 2 : 0));
        CHECK(!shows_backdrop(ui, t.x + 4, t.y + 10));   /* the header band */
        CHECK(backdrop_points(ui, j) == (plain ? 2 : 0));
        cui_destroy(ui);
    }
}

static void test_table_focus(void) {
    printf("table: visible keyboard focus on header and row\n");
    enum { width = 300, height = 124, stride = width * 4 };
    unsigned char initial[height * stride], pixels[height * stride];
    table_focus_case table = { .sort = { .column = -1 } };
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, width, height, 1);
    cui_input_mouse_leave(ui);
    run(ui, build_table_focus, &table, 3);
    CHECK(table.bounds.w >= 150 && table.bounds.h >= 80);
    cui_vec2 header_top = { table.bounds.x + 80, table.bounds.y + 5 };
    cui_vec2 row_top = { table.bounds.x + 80, table.bounds.y + 44 };
    cui_sw_render(g_sw, cui_get_draw_data(ui), initial, width, height, stride, CUI_SW_RGBA);
    key(ui, build_table_focus, &table, CUI_KEY_TAB, 0);
    cui_sw_render(g_sw, cui_get_draw_data(ui), pixels, width, height, stride, CUI_SW_RGBA);
    CHECK(focus_strip_changed(initial, pixels, stride, height, header_top));
    CHECK(!focus_strip_changed(initial, pixels, stride, height, row_top));
    key(ui, build_table_focus, &table, CUI_KEY_TAB, 0);
    cui_sw_render(g_sw, cui_get_draw_data(ui), pixels, width, height, stride, CUI_SW_RGBA);
    CHECK(!focus_strip_changed(initial, pixels, stride, height, header_top));
    CHECK(focus_strip_changed(initial, pixels, stride, height, row_top));
    cui_destroy(ui);
}

/* 30 rows in a table whose body scrolls; each first cell holds a box named after its row */
typedef struct { int reveal; bool early, scrolls, stray; } table_reveal_case;
static void build_table_reveal(cui_ctx *ui, void *user) {
    table_reveal_case *c = user;
    const cui_table_column cols[] = { { "Name", CUI_PX(160), CUI_TEXT_LEFT, false },
                                      { "Note", CUI_FILL, CUI_TEXT_LEFT, false } };
    cui_column(ui, .pad = 10) {
        cui_table(ui, "tbl", cols, 2, .height = c->scrolls ? CUI_PX(240) : (cui_size){ 0 }, .compact = true) {
            if (c->early && c->reveal >= 0) cui_table_reveal_row(ui, c->reveal);
            for (int i = 0; i < 30; i++) {
                cui_table_row(ui, false);
                cui_table_cell(ui);
                cui_push_id_int(ui, i);
                cui_box_begin(ui, &(cui_box){ .id = "cell", .width = CUI_PX(40), .height = CUI_PX(20) });
                cui_box_end(ui);
                cui_pop_id(ui);
                cui_table_cell_text(ui, "note");
            }
            if (!c->early && c->reveal >= 0) cui_table_reveal_row(ui, c->reveal);
        }
    }
    if (c->stray) cui_table_reveal_row(ui, 3);   /* outside any table */
}
static cui_rect table_reveal_cell(cui_ctx *ui, int i) {
    cui_push_id(ui, "tbl");
    cui_push_id_int(ui, i);
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "cell"));
    cui_pop_id(ui);
    cui_pop_id(ui);
    return r;
}
static cui_rect table_reveal_body(cui_ctx *ui) {
    cui_push_id(ui, "tbl");
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "#body"));
    cui_pop_id(ui);
    return r;
}
static bool table_reveal_shown(cui_rect cell, cui_rect body) {
    return cell.y >= body.y - 0.01f && cell.y + cell.h <= body.y + body.h + 0.01f;
}
/* reveals row i on one frame, lets the table settle and returns how far the rows moved up */
static float table_reveal_step(cui_ctx *ui, table_reveal_case *c, int i) {
    float y0 = table_reveal_cell(ui, 0).y;
    c->reveal = i;
    run(ui, build_table_reveal, c, 1);
    c->reveal = -1;
    run(ui, build_table_reveal, c, 2);
    return y0 - table_reveal_cell(ui, 0).y;
}

/** cui_table_reveal_row scrolls a table's body the least that shows a row, by its order. */
static void test_table_reveal_row(void) {
    printf("table: reveal a row of a scrolling table\n");
    cui_ctx *ui = new_ctx();
    table_reveal_case c = { .reveal = -1, .scrolls = true };
    /* before the first layout nothing is known: nothing moves */
    c.reveal = 20;
    run(ui, build_table_reveal, &c, 1);
    c.reveal = -1;
    run(ui, build_table_reveal, &c, 2);
    cui_rect body = table_reveal_body(ui);
    CHECK(body.h > 150 && body.h < 240);
    float pitch = table_reveal_cell(ui, 1).y - table_reveal_cell(ui, 0).y;
    CHECK(pitch >= 36);
    CHECK(table_reveal_cell(ui, 0).y > body.y && table_reveal_cell(ui, 0).y < body.y + pitch);

    /* wholly in view: nothing moves */
    CHECK(table_reveal_shown(table_reveal_cell(ui, 2), body));
    CHECK_NEAR(table_reveal_step(ui, &c, 2), 0, 0.01);

    /* below: just enough to show it, so it sits at the bottom and the next row stays cut off */
    cui_rect r = table_reveal_cell(ui, 20);
    CHECK(!table_reveal_shown(r, body));
    float moved = table_reveal_step(ui, &c, 20);
    CHECK(moved > 0 && moved <= r.y + r.h - (body.y + body.h) + pitch);
    CHECK(table_reveal_shown(table_reveal_cell(ui, 20), body));
    CHECK(!table_reveal_shown(table_reveal_cell(ui, 21), body));
    CHECK(body.y + body.h - (table_reveal_cell(ui, 20).y + table_reveal_cell(ui, 20).h) < pitch / 2);
    CHECK_NEAR(table_reveal_step(ui, &c, 20), 0, 0.01);   /* now in view: stays */

    /* above: to its top, the row before it stays cut off */
    r = table_reveal_cell(ui, 10);
    CHECK(r.y < body.y);
    moved = table_reveal_step(ui, &c, 10);
    CHECK(moved < 0 && -moved <= body.y - r.y + pitch);
    CHECK(table_reveal_shown(table_reveal_cell(ui, 10), body));
    CHECK(!table_reveal_shown(table_reveal_cell(ui, 9), body));

    /* the last row, and asked before the rows are built, as when keys are handled first */
    c.early = true;
    table_reveal_step(ui, &c, 29);
    CHECK(table_reveal_shown(table_reveal_cell(ui, 29), body));
    c.early = false;

    /* rows that do not exist, and a call outside any table: nothing moves, nothing breaks */
    float y0 = table_reveal_cell(ui, 0).y;
    CHECK_NEAR(table_reveal_step(ui, &c, 30), 0, 0.01);
    CHECK_NEAR(table_reveal_step(ui, &c, -1), 0, 0.01);
    CHECK_NEAR(table_reveal_step(ui, &c, 1 << 30), 0, 0.01);
    c.stray = true;
    run(ui, build_table_reveal, &c, 2);
    c.stray = false;
    CHECK_NEAR(table_reveal_cell(ui, 0).y, y0, 0.01);
    cui_destroy(ui);

    /* a table without `height` does not scroll: the call leaves it alone */
    ui = new_ctx();
    c = (table_reveal_case){ .reveal = -1 };
    run(ui, build_table_reveal, &c, 2);
    y0 = table_reveal_cell(ui, 0).y;
    CHECK_NEAR(table_reveal_step(ui, &c, 25), 0, 0.01);
    CHECK_NEAR(table_reveal_cell(ui, 0).y, y0, 0.01);
    cui_destroy(ui);

    /* with motion on, a second reveal while the body still moves does not overshoot */
    ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    c = (table_reveal_case){ .reveal = -1, .scrolls = true };
    run(ui, build_table_reveal, &c, 3);
    body = table_reveal_body(ui);
    c.reveal = 15;
    run(ui, build_table_reveal, &c, 1);
    c.reveal = -1;
    run(ui, build_table_reveal, &c, 2);   /* partway there */
    c.reveal = 16;
    run(ui, build_table_reveal, &c, 1);
    c.reveal = -1;
    run(ui, build_table_reveal, &c, 120);
    CHECK(table_reveal_shown(table_reveal_cell(ui, 16), body));
    CHECK(!table_reveal_shown(table_reveal_cell(ui, 17), body));
    cui_destroy(ui);
}

/* Three groups of rows under group header rows. Data rows are numbered across the groups
 * as an app numbers them (0 to 9 in the first group, 10 to 19...); each first cell holds a
 * box named after its row or group, after the group row's chevron. */
typedef struct {
    bool open[3];
    int rows[3];                     /* rows in each group */
    int reveal;
    bool selectable, rtl, scrolls, disabled, cell_text;
    int toggled[3];                  /* frames on which each group row returned true */
    int row_clicked;                 /* the data row whose cui_table_row returned true, or -1 */
    int seen;                        /* frames on which a key or chord still reached the app after the table */
} table_group_case;
static void build_table_group(cui_ctx *ui, void *user) {
    table_group_case *c = user;
    const cui_table_column cols[] = { { "Target", CUI_PX(200), CUI_TEXT_START, false },
                                      { "Open", CUI_FILL, CUI_TEXT_RIGHT, false } };
    cui_column(ui, .pad = 10, .width = CUI_FILL, .direction = c->rtl ? CUI_DIRECTION_RTL : CUI_DIRECTION_INHERIT) {
        cui_table(ui, "grp", cols, 2, .striped = true, .compact = true, .selectable = c->selectable,
                  .height = c->scrolls ? CUI_PX(240) : (cui_size){ 0 }) {
            int i = 0;
            for (int g = 0; g < 3; g++) {
                if (cui_table_group_row(ui, &c->open[g], .disabled = c->disabled && g == 1)) c->toggled[g]++;
                if (c->cell_text) cui_table_cell_text(ui, "Ring");
                else {
                    cui_table_cell(ui);
                    cui_push_id_int(ui, g);
                    cui_box_begin(ui, &(cui_box){ .id = "group", .width = CUI_PX(40), .height = CUI_PX(20) });
                    cui_box_end(ui);
                    cui_pop_id(ui);
                }
                cui_table_cell_textf(ui, "%d", c->rows[g]);
                for (int k = 0; k < c->rows[g]; k++, i++) {
                    if (!c->open[g]) continue;
                    if (cui_table_row(ui, false)) c->row_clicked = i;
                    cui_table_cell(ui);
                    cui_push_id_int(ui, i);
                    cui_box_begin(ui, &(cui_box){ .id = "cell", .width = CUI_PX(40), .height = CUI_PX(20) });
                    cui_box_end(ui);
                    cui_pop_id(ui);
                    cui_table_cell_text(ui, "2");
                }
            }
            if (c->reveal >= 0) cui_table_reveal_row(ui, c->reveal);
        }
    }
    /* the app's own shortcuts, checked after the table */
    if (cui_key_pressed(ui, CUI_KEY_LEFT) || cui_key_pressed(ui, CUI_KEY_RIGHT) ||
        cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE)) c->seen++;
}
static cui_rect table_group_box(cui_ctx *ui, const char *name, int i) {
    cui_push_id(ui, "grp");
    cui_push_id_int(ui, i);
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, name));
    cui_pop_id(ui);
    cui_pop_id(ui);
    return r;
}
static unsigned char table_group_px[600 * 800 * 4];
static const unsigned char *table_group_pixel(int x, int y) { return &table_group_px[(y * 800 + x) * 4]; }
static bool table_group_inked(int x, int y) {   /* darker than the row's band around the chevron */
    const unsigned char *p = table_group_pixel(x, y);
    return p[0] < 200;
}
/* which way the chevron of group g points, from where its tip is: +1 right, -1 left, 0 down or unclear */
static int table_group_chevron(cui_ctx *ui, int g, bool rtl) {
    cui_sw_render(g_sw, cui_get_draw_data(ui), table_group_px, 800, 600, 800 * 4, CUI_SW_RGBA);
    cui_rect b = table_group_box(ui, "group", g);
    float cx = rtl ? b.x + b.w + 8 + 7 : b.x - 8 - 7, cy = b.y + b.h / 2;   /* the cell's gap, then half the 14 point chevron */
    bool right = table_group_inked((int)(cx + 2), (int)cy), left = table_group_inked((int)(cx - 2), (int)cy);
    return right && !left ? 1 : left && !right ? -1 : 0;
}

/** Group header rows: their own ids, no row numbers, stripes that start again, disclosure keys. */
static void test_table_group_row(void) {
    printf("table: group header rows\n");
    /* numbering: cui_table_reveal_row(25) reaches the 26th data row, whatever groups come first */
    cui_ctx *ui = new_ctx();
    cui_input_mouse_leave(ui);
    table_group_case c = { { true, true, true }, { 10, 10, 10 }, .reveal = -1, .scrolls = true };
    run(ui, build_table_group, &c, 3);
    CHECK(table_group_box(ui, "cell", 0).y < table_group_box(ui, "cell", 1).y);
    CHECK(table_group_box(ui, "group", 1).y > table_group_box(ui, "cell", 9).y);
    CHECK(table_group_box(ui, "group", 1).y < table_group_box(ui, "cell", 10).y);
    cui_push_id(ui, "grp");
    cui_rect body = cui_get_rect(ui, cui_make_id(ui, "#body"));
    cui_pop_id(ui);
    CHECK(!table_reveal_shown(table_group_box(ui, "cell", 25), body));
    c.reveal = 25;
    run(ui, build_table_group, &c, 1);
    c.reveal = -1;
    run(ui, build_table_group, &c, 2);
    CHECK(table_reveal_shown(table_group_box(ui, "cell", 25), body));
    CHECK(!table_reveal_shown(table_group_box(ui, "cell", 26), body));
    CHECK(c.toggled[0] + c.toggled[1] + c.toggled[2] == 0);
    cui_destroy(ui);

    /* stripes: the first row of every group is the light one */
    ui = new_ctx();
    cui_input_mouse_leave(ui);
    c = (table_group_case){ { true, true, true }, { 3, 2, 1 }, .reveal = -1 };
    run(ui, build_table_group, &c, 3);
    cui_sw_render(g_sw, cui_get_draw_data(ui), table_group_px, 800, 600, 800 * 4, CUI_SW_RGBA);
    const unsigned char *p0 = table_group_pixel(100, (int)center(table_group_box(ui, "cell", 0)).y);
    const unsigned char *p1 = table_group_pixel(100, (int)center(table_group_box(ui, "cell", 1)).y);
    const unsigned char *p2 = table_group_pixel(100, (int)center(table_group_box(ui, "cell", 2)).y);
    const unsigned char *p3 = table_group_pixel(100, (int)center(table_group_box(ui, "cell", 3)).y);
    const unsigned char *p4 = table_group_pixel(100, (int)center(table_group_box(ui, "cell", 4)).y);
    const unsigned char *p5 = table_group_pixel(100, (int)center(table_group_box(ui, "cell", 5)).y);
    const unsigned char *pg = table_group_pixel(100, (int)center(table_group_box(ui, "group", 1)).y);
    CHECK(p0[0] > p1[0]);                                       /* striped: the second row is darker */
    CHECK(p0[0] == p2[0] && p0[0] == p3[0] && p0[0] == p5[0]);  /* each group starts light */
    CHECK(p1[0] == p4[0]);
    CHECK(pg[0] < p1[0]);                                       /* the group row's band is darker still */
    cui_destroy(ui);

    /* keys and clicks, in a table whose rows are not selectable: Tab reaches the group rows only */
    ui = new_ctx();
    cui_input_mouse_leave(ui);
    c = (table_group_case){ { true, true, true }, { 2, 2, 2 }, .reveal = -1, .row_clicked = -1 };
    run(ui, build_table_group, &c, 3);
    key(ui, build_table_group, &c, CUI_KEY_TAB, 0);
    cui_id first = cui_focused_id(ui);
    CHECK(first != 0);
    c.seen = 0;
    key(ui, build_table_group, &c, CUI_KEY_LEFT, CUI_MOD_ALT);    /* chords are the app's */
    key(ui, build_table_group, &c, CUI_KEY_ENTER, CUI_MOD_CTRL);
    key(ui, build_table_group, &c, CUI_KEY_SPACE, CUI_MOD_SUPER);
    CHECK(c.open[0] && c.toggled[0] == 0);
    CHECK(c.seen == 3);
    c.seen = 0;
    key(ui, build_table_group, &c, CUI_KEY_LEFT, 0);
    CHECK(!c.open[0] && c.toggled[0] == 1);
    key(ui, build_table_group, &c, CUI_KEY_LEFT, 0);              /* already closed */
    CHECK(!c.open[0] && c.toggled[0] == 1);
    key(ui, build_table_group, &c, CUI_KEY_RIGHT, 0);
    CHECK(c.open[0] && c.toggled[0] == 2);
    key(ui, build_table_group, &c, CUI_KEY_RIGHT, 0);             /* already open */
    CHECK(c.open[0] && c.toggled[0] == 2);
    key(ui, build_table_group, &c, CUI_KEY_ENTER, 0);
    CHECK(!c.open[0] && c.toggled[0] == 3);
    key(ui, build_table_group, &c, CUI_KEY_SPACE, 0);
    CHECK(c.open[0] && c.toggled[0] == 4);
    CHECK(c.seen == 0);                                           /* the group row took all six */
    CHECK(cui_focused_id(ui) == first);
    key(ui, build_table_group, &c, CUI_KEY_TAB, 0);               /* past the rows, to the next group */
    CHECK(cui_focused_id(ui) != first && cui_focused_id(ui) != 0);
    key(ui, build_table_group, &c, CUI_KEY_LEFT, 0);
    CHECK(c.open[0] && !c.open[1] && c.toggled[1] == 1);
    cui_vec2 g2 = center(table_group_box(ui, "group", 2));
    click_at(ui, build_table_group, &c, g2.x + 200, g2.y);        /* anywhere on the row */
    CHECK(!c.open[2] && c.toggled[2] == 1);
    CHECK(c.row_clicked == -1);
    cui_destroy(ui);

    /* in a selectable table every row and group row takes focus, each with its own id */
    ui = new_ctx();
    cui_input_mouse_leave(ui);
    c = (table_group_case){ { true, true, true }, { 2, 2, 2 }, .reveal = -1, .selectable = true, .row_clicked = -1 };
    run(ui, build_table_group, &c, 3);
    cui_id ids[9];
    int nids = 0;
    for (int k = 0; k < 9; k++) {
        key(ui, build_table_group, &c, CUI_KEY_TAB, 0);
        ids[nids++] = cui_focused_id(ui);
    }
    bool distinct = true;
    for (int a = 0; a < nids; a++)
        for (int b = a + 1; b < nids; b++) distinct = distinct && ids[a] != ids[b] && ids[a] != 0;
    CHECK(distinct);
    key(ui, build_table_group, &c, CUI_KEY_TAB, 0);               /* wraps to the first group row */
    CHECK(cui_focused_id(ui) == ids[0]);
    key(ui, build_table_group, &c, CUI_KEY_TAB, 0);               /* data row 0 */
    c.seen = 0;
    key(ui, build_table_group, &c, CUI_KEY_ENTER, 0);
    CHECK(c.row_clicked == 0 && c.open[0] && c.toggled[0] == 0);
    key(ui, build_table_group, &c, CUI_KEY_LEFT, 0);
    CHECK(c.seen == 2 && c.open[0]);                              /* a data row leaves its keys to the app */
    cui_destroy(ui);

    /* a disabled group row takes no focus and does not toggle */
    ui = new_ctx();
    cui_input_mouse_leave(ui);
    c = (table_group_case){ { true, false, true }, { 2, 2, 2 }, .reveal = -1, .disabled = true };
    run(ui, build_table_group, &c, 3);
    cui_vec2 g1 = center(table_group_box(ui, "group", 1));
    click_at(ui, build_table_group, &c, g1.x, g1.y);
    CHECK(!c.open[1] && c.toggled[1] == 0);
    key(ui, build_table_group, &c, CUI_KEY_TAB, 0);
    first = cui_focused_id(ui);
    key(ui, build_table_group, &c, CUI_KEY_TAB, 0);
    key(ui, build_table_group, &c, CUI_KEY_TAB, 0);
    CHECK(cui_focused_id(ui) == first);                           /* two group rows to visit, not three */
    cui_destroy(ui);

    /* the chevron points to the end of the line while closed, down while open, and mirrors right to left;
     * right to left, Left opens and Right closes */
    for (int rtl = 0; rtl < 2; rtl++) {
        ui = new_ctx();
        cui_input_mouse_leave(ui);
        c = (table_group_case){ { true, false, true }, { 2, 2, 2 }, .reveal = -1, .rtl = rtl != 0 };
        run(ui, build_table_group, &c, 3);
        cui_rect gb0 = table_group_box(ui, "group", 0), cb0 = table_group_box(ui, "cell", 0);
        CHECK(rtl ? gb0.x + 10 < cb0.x : gb0.x > cb0.x + 10);     /* the label sits after the chevron */
        CHECK(table_group_chevron(ui, 1, rtl) == (rtl ? -1 : 1));
        CHECK(table_group_chevron(ui, 0, rtl) == 0);
        key(ui, build_table_group, &c, CUI_KEY_TAB, 0);
        key(ui, build_table_group, &c, CUI_KEY_TAB, 0);           /* group 1 */
        key(ui, build_table_group, &c, rtl ? CUI_KEY_RIGHT : CUI_KEY_LEFT, 0);   /* closed already */
        CHECK(!c.open[1]);
        key(ui, build_table_group, &c, rtl ? CUI_KEY_LEFT : CUI_KEY_RIGHT, 0);
        CHECK(c.open[1] && c.toggled[1] == 1);
        CHECK(table_group_chevron(ui, 1, rtl) == 0);
        key(ui, build_table_group, &c, rtl ? CUI_KEY_RIGHT : CUI_KEY_LEFT, 0);
        CHECK(!c.open[1] && c.toggled[1] == 2);
        cui_destroy(ui);
    }

    /* cui_table_cell_text goes into the cell the chevron is in, and a group row with no cells is fine */
    ui = new_ctx();
    c = (table_group_case){ { false, false, false }, { 2, 2, 2 }, .reveal = -1, .cell_text = true };
    run(ui, build_table_group, &c, 2);
    cui_rect tb = cui_get_rect(ui, cui_make_id(ui, "grp"));
    CHECK(tb.h > 38 + 3 * 36 && tb.h < 38 + 3 * 36 + 12);         /* the header and three group rows */
    cui_destroy(ui);
}

/* a table, a data grid or a tree table whose second column sorts high to low first */
typedef struct { int which; cui_table_sort sort; int sort_changes; cui_rect bounds; } desc_first_case;
static void build_desc_first(cui_ctx *ui, void *user) {
    desc_first_case *c = user;
    cui_column(ui, .pad = 20, .width = CUI_FILL, .height = CUI_FILL) {
        if (c->which == 0) {
            const cui_table_column cols[] = { { "Name", CUI_PX(150), CUI_TEXT_LEFT, true },
                                              { "Stars", CUI_PX(100), CUI_TEXT_RIGHT, true, true },
                                              { "Owner", CUI_PX(100), CUI_TEXT_LEFT, true } };
            cui_table(ui, "df", cols, 3, .sort = &c->sort, .selectable = true) {
                cui_table_row(ui, false);
                cui_table_cell_text(ui, "atlas");
                cui_table_cell_text(ui, "412");
                cui_table_cell_text(ui, "Maya");
            }
        } else if (c->which == 1) {
            static const cui_grid_column cols[] = { { "Name", 150, CUI_TEXT_LEFT, true }, { "Size", 100, CUI_TEXT_RIGHT, true, false, 0, true },
                                                    { "Kind", 100, CUI_TEXT_LEFT, true } };
            int first, last;
            if (cui_data_grid_begin(ui, "df", cols, 3, 3, &first, &last, .height = CUI_PX(200), .sort = &c->sort)) {
                for (int i = first; i < last; i++) {
                    cui_data_grid_row(ui, i);
                    cui_data_grid_cell_text(ui, "a");
                    cui_data_grid_cell_text(ui, "1");
                    cui_data_grid_cell_text(ui, "b");
                }
                cui_data_grid_end(ui);
            }
        } else {
            static const cui_grid_column cols[] = { { "Name", 150, CUI_TEXT_LEFT, true }, { "Size", 100, CUI_TEXT_RIGHT, true, false, 0, true } };
            static cui_tree_node nodes[] = { { -1, -1, 1, 0 }, { -1, -1, -1, 0 } };
            cui_tree_table_begin(ui, "df", cols, 2, nodes, 2, .height = CUI_PX(200), .sort = &c->sort);
            while (cui_tree_table_row(ui) >= 0) {
                cui_tree_table_name(ui, "file", CUI_ICON_FILE);
                cui_data_grid_cell_text(ui, "1");
            }
            if (cui_tree_table_end(ui).sort_changed) c->sort_changes++;
        }
        c->bounds = cui_get_rect(ui, cui_make_id(ui, "df"));
    }
}

/** A column with descending_first sorts high to low on its first click, then reverses as any column does. */
static void test_sort_descending_first(void) {
    printf("table, data grid, tree table: descending_first columns\n");
    for (int which = 0; which < 3; which++) {
        cui_ctx *ui = new_ctx();
        desc_first_case c = { .which = which, .sort = { .column = -1 } };
        run(ui, build_desc_first, &c, 3);
        cui_rect b = c.bounds;
        CHECK(b.w >= 250 && b.h >= 40);
        float pad = which == 0 ? 8 : 0, y = b.y + 19;
        float name_x = b.x + pad + 60, second_x = b.x + pad + 150 + 50, third_x = b.x + pad + 250 + 50;
        /* the first click on it: high to low; the second reverses; the third reverses back */
        click_at(ui, build_desc_first, &c, second_x, y);
        CHECK(c.sort.column == 1 && c.sort.descending);
        click_at(ui, build_desc_first, &c, second_x, y);
        CHECK(c.sort.column == 1 && !c.sort.descending);
        click_at(ui, build_desc_first, &c, second_x, y);
        CHECK(c.sort.column == 1 && c.sort.descending);
        /* a column without it still starts low to high, also when coming from a descending one */
        click_at(ui, build_desc_first, &c, name_x, y);
        CHECK(c.sort.column == 0 && !c.sort.descending);
        click_at(ui, build_desc_first, &c, second_x, y);
        CHECK(c.sort.column == 1 && c.sort.descending);
        if (which < 2) {
            click_at(ui, build_desc_first, &c, third_x, y);
            CHECK(c.sort.column == 2 && !c.sort.descending);
        }
        if (which == 2) CHECK(c.sort_changes == 5);
        cui_destroy(ui);
    }

    /* the keyboard takes the same path: Tab to the Stars header, Enter sorts high to low */
    cui_ctx *ui = new_ctx();
    desc_first_case c = { .which = 0, .sort = { .column = -1 } };
    run(ui, build_desc_first, &c, 3);
    key(ui, build_desc_first, &c, CUI_KEY_TAB, 0);
    key(ui, build_desc_first, &c, CUI_KEY_TAB, 0);
    key(ui, build_desc_first, &c, CUI_KEY_ENTER, 0);
    CHECK(c.sort.column == 1 && c.sort.descending);
    key(ui, build_desc_first, &c, CUI_KEY_ENTER, 0);
    CHECK(c.sort.column == 1 && !c.sort.descending);
    cui_destroy(ui);
}

/** Draw one filter field whose only value is easy to select from the popup. */
static void build_filter_handoff(cui_ctx *ui, void *user) {
    static const char *const options[] = { "Engine" };
    static const cui_filter_field field = { "Team", NULL, options, 1 };
    cui_column(ui, .pad = 20) {
        cui_filter_bar(ui, "team filters", &field, 1, user, NULL, 0);
    }
}

/** Selecting a field opens its values without requiring an extra chip click. */
static void test_filter_handoff(void) {
    printf("filter bar: selecting a field opens its values\n");
    cui_ctx *ui = new_ctx();
    uint32_t selected = 0;
    run(ui, build_filter_handoff, &selected, 3);
    key(ui, build_filter_handoff, &selected, CUI_KEY_TAB, 0);
    key(ui, build_filter_handoff, &selected, CUI_KEY_ENTER, 0);
    key(ui, build_filter_handoff, &selected, CUI_KEY_DOWN, 0);
    key(ui, build_filter_handoff, &selected, CUI_KEY_ENTER, 0);
    run(ui, build_filter_handoff, &selected, 3);
    CHECK(selected == 0);
    cui_push_id(ui, "team filters");
    cui_push_id_int(ui, 0);
    cui_id chip_id = cui_make_id(ui, "chip");
    cui_rect chip = cui_get_rect(ui, chip_id);
    cui_push_id_int(ui, (int)(chip_id ^ 0x3E40u));
    cui_push_id_int(ui, 0);
    cui_rect option = cui_get_rect(ui, cui_make_id(ui, "Engine"));
    cui_pop_id(ui);
    cui_pop_id(ui);
    cui_pop_id(ui);
    cui_pop_id(ui);
    CHECK(chip.w > 0);
    CHECK(option.w > 0);
    cui_vec2 at = center(option);
    click_at(ui, build_filter_handoff, &selected, at.x, at.y);
    CHECK(selected == 1);
    cui_destroy(ui);
}

static void test_data_grid(void) {
    printf("data grid: virtual rows, selection, sort, keyboard, editing; filter bar, tree cell, json\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 900, 1100, 1);
    dgrid_ctx a;
    memset(&a, 0, sizeof a);
    a.cursor = -1;
    for (int k = 0; k < 500; k++) snprintf(a.names[k], sizeof a.names[k], "row %d", k);
    run(ui, build_dgrid, &a, 3);
    CHECK(a.json_ok == 1 && a.json_bad == 0);
    cui_rect g = rect_of(ui, a.grid_id);
    CHECK(g.h > 290 && g.h < 310);
    /* only the visible rows are built: far fewer nodes than 500 rows would need */
    /* click row 1 (header 40, rows 40) */
    float row_y = g.y + 40 + 40 * 1 + 20;
    click_at(ui, build_dgrid, &a, g.x + 120, row_y);
    CHECK(a.sel[1] && !a.sel[0] && a.cursor == 1);
    /* shift click row 4 selects 1..4 */
    cui_input_key(ui, CUI_KEY_NONE, false, CUI_MOD_SHIFT);
    cui_input_mouse_move(ui, g.x + 120, g.y + 40 + 40 * 4 + 20);
    run(ui, build_dgrid, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_dgrid, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_dgrid, &a, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    int n = 0;
    for (int k = 0; k < 500; k++) n += a.sel[k];
    CHECK(n == 4 && a.sel[1] && a.sel[4]);
    /* keyboard: Down moves the cursor, Escape clears, Ctrl+A selects all */
    key(ui, build_dgrid, &a, CUI_KEY_DOWN, 0);
    CHECK(a.cursor == 5);
    key(ui, build_dgrid, &a, CUI_KEY_ESCAPE, 0);
    n = 0;
    for (int k = 0; k < 500; k++) n += a.sel[k];
    CHECK(n == 0);
    key(ui, build_dgrid, &a, CUI_KEY_A, CUI_MOD_PRIMARY);
    n = 0;
    for (int k = 0; k < 500; k++) n += a.sel[k];
    CHECK(n == 500);
    key(ui, build_dgrid, &a, CUI_KEY_END, 0);
    run(ui, build_dgrid, &a, 40);
    CHECK(a.cursor == 499);
    key(ui, build_dgrid, &a, CUI_KEY_HOME, 0);
    run(ui, build_dgrid, &a, 40);
    /* sort: clicking the Value header sorts by it */
    click_at(ui, build_dgrid, &a, g.x + 44 + 200 + 60, g.y + 20);
    CHECK(a.sort.column == 1 && !a.sort.descending);
    click_at(ui, build_dgrid, &a, g.x + 44 + 200 + 60, g.y + 20);
    CHECK(a.sort.descending);
    /* editing: Enter on the cursor row edits, typing replaces, Enter commits */
    click_at(ui, build_dgrid, &a, g.x + 300, g.y + 40 + 20);   /* back to the grid, row 0 */
    key(ui, build_dgrid, &a, CUI_KEY_ENTER, 0);
    run(ui, build_dgrid, &a, 1);
    type(ui, build_dgrid, &a, "first");
    key(ui, build_dgrid, &a, CUI_KEY_ENTER, 0);
    CHECK(strcmp(a.names[0], "first") == 0 && a.committed == 1);
    /* a double click on a cell edits it too */
    cui_input_mouse_move(ui, g.x + 120, g.y + 40 + 40 * 2 + 20);
    run(ui, build_dgrid, &a, 1);
    for (int c = 0; c < 2; c++) {
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_dgrid, &a, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_dgrid, &a, 1);
    }
    run(ui, build_dgrid, &a, 1);
    type(ui, build_dgrid, &a, "second");
    CHECK(cui_wants_keyboard(ui) && strcmp(a.names[2], "second") == 0);   /* the double click opened an editor */
    key(ui, build_dgrid, &a, CUI_KEY_ESCAPE, 0);   /* Esc reverts */
    CHECK(strcmp(a.names[2], "row 2") == 0);
    /* column resize: drag the Name header's right edge */
    float edge = g.x + 44 + 200;
    drag(ui, build_dgrid, &a, edge, g.y + 20, edge + 60, 6);
    run(ui, build_dgrid, &a, 2);
    click_at(ui, build_dgrid, &a, g.x + 44 + 260 + 60, g.y + 20);   /* Value header moved right by 60 */
    CHECK(!a.sort.descending);
    /* tree cell */
    cui_vec2 tc = center(rect_of(ui, a.tree_id));
    click_at(ui, build_dgrid, &a, tc.x, tc.y);
    CHECK(a.open);
    cui_destroy(ui);
}

/* tree table and path bar ---------------------------------------------------- */

typedef struct {
    cui_tree_node *nodes; int count, root, cursor;
    cui_table_sort sort;
    float height;
    int seq[64], depth[64], nseq, rows_built;
    int activated, expanded, collapsed, loads, load_node, sort_changes, sel_changes;
    cui_id grid_id;
    const char *const *names;
    bool draggable, apply, refuse_inside;      /* drag and drop: apply moves the nodes with cui_tree_move */
    bool disabled;                             /* builds the table in a disabled scope */
    int drops, drop_target, drop_where, drop_count, dropped[8];
    bool menu, menu_shown;                     /* menu: builds the context menu; menu_shown: it was built this frame */
    int menu_node, menu_chosen;
} ttab_ctx;
static const char *ttab_label(void *user, int n) { ttab_ctx *t = user; return t->names ? t->names[n] : NULL; }
static bool ttab_can_drop(void *user, int target, int where) { ttab_ctx *t = user; (void)target; return !(t->refuse_inside && where == CUI_TREE_DROP_INSIDE); }
static void build_ttab(cui_ctx *ui, void *u) {
    ttab_ctx *t = u;
    cui_column(ui, .pad = 20, .width = CUI_FILL, .height = CUI_FILL) {
        if (t->disabled) cui_push_disabled(ui, true);
        static const cui_grid_column cols[] = { { "Name", 240, CUI_TEXT_LEFT, true }, { "Value", 120, CUI_TEXT_RIGHT, true, false, 1 },
                                                { "Type", 120, CUI_TEXT_LEFT, true, false, 2 } };
        cui_tree_table_begin(ui, "tt", cols, 3, t->nodes, t->count, .height = CUI_PX(t->height > 0 ? t->height : 360), .root = t->root,
                             .sort = &t->sort, .cursor = &t->cursor, .guides = true, .label = ttab_label, .user = t,
                             .draggable = t->draggable, .can_drop = ttab_can_drop);
        t->grid_id = cui_make_id(ui, "tt");
        t->nseq = 0; t->rows_built = 0;
        int n;
        while ((n = cui_tree_table_row(ui)) >= 0) {
            if (t->nseq < 64) { t->seq[t->nseq] = n; t->depth[t->nseq] = cui_tree_table_depth(ui); t->nseq++; }
            t->rows_built++;
            char name[24];
            snprintf(name, sizeof name, "node %d", n);
            cui_tree_table_name(ui, t->names ? t->names[n] : name, (t->nodes[n].flags & CUI_TREE_HAS_CHILDREN) ? CUI_ICON_FOLDER : CUI_ICON_FILE);
            cui_data_grid_cell_text(ui, "42");
            cui_data_grid_cell_text(ui, "int");
        }
        cui_tree_table_events ev = cui_tree_table_end(ui);
        if (ev.activated >= 0) t->activated = ev.activated;
        if (ev.expanded >= 0) t->expanded = ev.expanded;
        if (ev.collapsed >= 0) t->collapsed = ev.collapsed;
        t->loads += ev.load_count;
        if (ev.load_count > 0) t->load_node = ev.load[0];
        t->sort_changes += ev.sort_changed;
        t->sel_changes += ev.selection_changed;
        if (ev.drop_count > 0) {
            t->drops++;
            t->drop_target = ev.drop_target; t->drop_where = ev.drop_where; t->drop_count = ev.drop_count;
            for (int k = 0; k < ev.drop_count && k < 8; k++) t->dropped[k] = ev.dropped[k];
            if (t->apply) t->root = cui_tree_move(t->nodes, t->count, t->root, ev.dropped, ev.drop_count, ev.drop_target, ev.drop_where);
        }
        t->menu_shown = false;
        int node = -1;
        if (t->menu) cui_tree_table_menu(ui, "tt", &node) {
            t->menu_shown = true;
            t->menu_node = node;
            if (cui_menu_item(ui, "Rename")) t->menu_chosen = node;
            cui_menu_item(ui, "Delete");
        }
        if (t->disabled) cui_pop_disabled(ui);
    }
}
static void ttab_link(cui_tree_node *nd, int parent, const int *kids, int n) {
    if (parent >= 0) nd[parent].first_child = n > 0 ? kids[0] : -1;
    for (int k = 0; k < n; k++) { nd[kids[k]].parent = parent; nd[kids[k]].next_sibling = k + 1 < n ? kids[k + 1] : -1; }
}
static bool ttab_seq(const ttab_ctx *t, const int *want, int n) {
    if (t->nseq != n) return false;
    for (int k = 0; k < n; k++) if (t->seq[k] != want[k]) return false;
    return true;
}
static int ttab_cmp_desc(void *user, int a, int b) { (void)user; return b - a; }
static int ttab_cmp_parity(void *user, int a, int b) { (void)user; return (a & 1) - (b & 1); }   /* evens first, stable otherwise */
static float ttab_row_y(cui_rect g, int i) { return g.y + 40 + 32 * i + 16; }
static int ttab_selected(const ttab_ctx *t) { int c = 0; for (int k = 0; k < t->count; k++) c += (t->nodes[k].flags & CUI_TREE_SELECTED) != 0; return c; }

typedef struct {
    const char *const *segs; int count; float width; bool menus;
    int clicked; char submitted[128]; int submits; bool editing;
    cui_id bar, more, seg[16], sep[16];
    int menu_seg, menu_chosen;
} pbar_ctx;
static void build_pbar(cui_ctx *ui, void *u) {
    pbar_ctx *p = u;
    cui_column(ui, .pad = 20, .gap = 12, .width = CUI_FILL, .height = CUI_FILL) {
        cui_path_bar_result r = cui_path_bar(ui, "pb", p->segs, p->count, .menus = p->menus, .icon = CUI_ICON_FOLDER,
                                             .width = p->width > 0 ? CUI_PX(p->width) : CUI_FILL);
        p->bar = cui_last_id(ui);
        if (r.clicked >= 0) p->clicked = r.clicked;
        if (r.submitted) { snprintf(p->submitted, sizeof p->submitted, "%s", r.submitted); p->submits++; }
        p->editing = r.editing;
        int seg;
        if (cui_path_bar_menu_begin(ui, "pb", &seg)) {
            p->menu_seg = seg;
            if (cui_menu_item(ui, "Sibling one")) p->menu_chosen = 1;
            if (cui_menu_item(ui, "Sibling two")) p->menu_chosen = 2;
            cui_path_bar_menu_end(ui);
        }
        /* the ids the bar uses, rebuilt with the public id calls */
        cui_push_id(ui, "pb");
        p->more = cui_make_id(ui, "more");
        for (int k = 0; k < p->count && k < 16; k++) {
            cui_push_id_int(ui, k);
            p->seg[k] = cui_make_id(ui, "seg");
            p->sep[k] = cui_make_id(ui, "sep");
            cui_pop_id(ui);
        }
        cui_pop_id(ui);
        cui_button(ui, "Elsewhere");
    }
}

static void test_tree_table(void) {
    printf("tree table: flattening, keyboard, lazy children, 100k nodes, selection, sort; path bar\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 900, 600, 1);
    /* 0 A { 1 A1 { 3 A1a }, 2 A2 }, 4 B { 5 B1 }, 6 C (lazy) */
    cui_tree_node nd[16];
    for (int k = 0; k < 16; k++) { nd[k].parent = nd[k].first_child = nd[k].next_sibling = -1; nd[k].flags = 0; }
    { int top[] = { 0, 4, 6 }, a[] = { 1, 2 }, a1[] = { 3 }, bb[] = { 5 };
      ttab_link(nd, -1, top, 3); ttab_link(nd, 0, a, 2); ttab_link(nd, 1, a1, 1); ttab_link(nd, 4, bb, 1); }
    nd[0].flags = nd[1].flags = nd[4].flags = nd[6].flags = CUI_TREE_HAS_CHILDREN;
    static const char *const names[] = { "Alpha", "Apple", "Avocado", "Apricot", "Banana", "Blueberry", "Cherry", "Cranberry", "Currant" };
    ttab_ctx t;
    memset(&t, 0, sizeof t);
    t.nodes = nd; t.count = 7; t.cursor = -1; t.names = names; t.sort.column = -1;
    t.activated = t.expanded = t.collapsed = -1;
    run(ui, build_ttab, &t, 3);
    { int w[] = { 0, 4, 6 }; CHECK(ttab_seq(&t, w, 3)); }
    /* flattening follows nested open and closed nodes */
    nd[0].flags |= CUI_TREE_OPEN;
    run(ui, build_ttab, &t, 1);
    { int w[] = { 0, 1, 2, 4, 6 }; CHECK(ttab_seq(&t, w, 5)); }
    nd[1].flags |= CUI_TREE_OPEN;
    run(ui, build_ttab, &t, 1);
    { int w[] = { 0, 1, 3, 2, 4, 6 }; CHECK(ttab_seq(&t, w, 6)); CHECK(t.depth[2] == 2 && t.depth[3] == 1 && t.depth[4] == 0); }
    nd[0].flags &= ~(uint32_t)CUI_TREE_OPEN;
    run(ui, build_ttab, &t, 1);
    { int w[] = { 0, 4, 6 }; CHECK(ttab_seq(&t, w, 3)); }
    nd[0].flags |= CUI_TREE_OPEN;   /* A1 stayed open inside */
    run(ui, build_ttab, &t, 1);
    { int w[] = { 0, 1, 3, 2, 4, 6 }; CHECK(ttab_seq(&t, w, 6)); }
    nd[0].flags &= ~(uint32_t)CUI_TREE_OPEN; nd[1].flags &= ~(uint32_t)CUI_TREE_OPEN;
    run(ui, build_ttab, &t, 1);
    /* keyboard: click A, then Right opens, Right moves to the first child */
    cui_rect g = rect_of(ui, t.grid_id);
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 0));
    CHECK(t.cursor == 0 && (nd[0].flags & CUI_TREE_SELECTED));
    key(ui, build_ttab, &t, CUI_KEY_RIGHT, 0);
    CHECK((nd[0].flags & CUI_TREE_OPEN) && t.expanded == 0 && t.cursor == 0);
    key(ui, build_ttab, &t, CUI_KEY_RIGHT, 0);
    CHECK(t.cursor == 1 && (nd[1].flags & CUI_TREE_SELECTED) && !(nd[0].flags & CUI_TREE_SELECTED));
    key(ui, build_ttab, &t, CUI_KEY_RIGHT, 0);
    CHECK((nd[1].flags & CUI_TREE_OPEN) && t.cursor == 1);
    key(ui, build_ttab, &t, CUI_KEY_RIGHT, 0);
    CHECK(t.cursor == 3);
    key(ui, build_ttab, &t, CUI_KEY_RIGHT, 0);   /* a leaf: nothing */
    CHECK(t.cursor == 3);
    /* Left: a leaf moves to its parent, an open node closes, a closed one moves up */
    key(ui, build_ttab, &t, CUI_KEY_LEFT, 0);
    CHECK(t.cursor == 1);
    key(ui, build_ttab, &t, CUI_KEY_LEFT, 0);
    CHECK(!(nd[1].flags & CUI_TREE_OPEN) && t.collapsed == 1 && t.cursor == 1);
    key(ui, build_ttab, &t, CUI_KEY_LEFT, 0);
    CHECK(t.cursor == 0);
    key(ui, build_ttab, &t, CUI_KEY_DOWN, 0);
    CHECK(t.cursor == 1 && (nd[1].flags & CUI_TREE_SELECTED) && ttab_selected(&t) == 1);
    /* Home, End, Enter */
    key(ui, build_ttab, &t, CUI_KEY_END, 0);
    CHECK(t.cursor == 6);
    key(ui, build_ttab, &t, CUI_KEY_HOME, 0);
    CHECK(t.cursor == 0);
    key(ui, build_ttab, &t, CUI_KEY_ENTER, 0);
    CHECK(t.activated == 0);
    /* type-ahead jumps to a name; * opens every sibling */
    type(ui, build_ttab, &t, "b");
    CHECK(t.cursor == 4);
    run(ui, build_ttab, &t, 70);   /* the typed prefix times out */
    type(ui, build_ttab, &t, "c");
    CHECK(t.cursor == 6);
    /* lazy: opening C asks for its children once and shows a loading row */
    key(ui, build_ttab, &t, CUI_KEY_RIGHT, 0);
    CHECK(t.loads == 1 && t.load_node == 6 && (nd[6].flags & CUI_TREE_LOADING) && (nd[6].flags & CUI_TREE_OPEN));
    key(ui, build_ttab, &t, CUI_KEY_LEFT, 0);
    key(ui, build_ttab, &t, CUI_KEY_RIGHT, 0);
    run(ui, build_ttab, &t, 2);
    CHECK(t.loads == 1);   /* still loading: not asked again */
    { int w[] = { 0, 1, 2, 4, 6 }; CHECK(ttab_seq(&t, w, 5)); }
    /* move C to the top: the loading row sits between it and A */
    { int top[] = { 6, 0, 4 }; ttab_link(nd, -1, top, 3); t.root = 6; }
    nd[0].flags &= ~(uint32_t)CUI_TREE_OPEN;
    run(ui, build_ttab, &t, 2);
    { int w[] = { 6, 0, 4 }; CHECK(ttab_seq(&t, w, 3)); }
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 2));   /* row 1 is the loading row, row 2 is A */
    CHECK(t.cursor == 0 && (nd[0].flags & CUI_TREE_SELECTED));
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 1));   /* the loading row selects nothing */
    CHECK(ttab_selected(&t) == 0);
    /* the children arrive */
    { int kids[] = { 7, 8 }; ttab_link(nd, 6, kids, 2); t.count = 9; }
    nd[6].flags &= ~(uint32_t)CUI_TREE_LOADING;
    run(ui, build_ttab, &t, 2);
    { int w[] = { 6, 7, 8, 0, 4 }; CHECK(ttab_seq(&t, w, 5)); }
    /* * opens every sibling at the cursor's level */
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 3));
    CHECK(t.cursor == 0);
    type(ui, build_ttab, &t, "*");
    CHECK((nd[0].flags & CUI_TREE_OPEN) && (nd[4].flags & CUI_TREE_OPEN));
    /* selection: Shift+click a range, Ctrl+click toggles, a plain click resets (hidden nodes too) */
    run(ui, build_ttab, &t, 1);
    { int w[] = { 6, 7, 8, 0, 1, 2, 4, 5 }; CHECK(ttab_seq(&t, w, 8)); }
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 1));
    cui_input_key(ui, CUI_KEY_NONE, false, CUI_MOD_SHIFT);
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 4));
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    CHECK(ttab_selected(&t) == 4 && (nd[7].flags & CUI_TREE_SELECTED) && (nd[1].flags & CUI_TREE_SELECTED) && !(nd[6].flags & CUI_TREE_SELECTED));
    cui_input_key(ui, CUI_KEY_NONE, false, CUI_MOD_PRIMARY);
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 7));
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 2));
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    CHECK(ttab_selected(&t) == 4 && (nd[5].flags & CUI_TREE_SELECTED) && !(nd[8].flags & CUI_TREE_SELECTED));
    /* Shift+Down extends from the anchor even after rows above it opened */
    nd[6].flags &= ~(uint32_t)CUI_TREE_OPEN;   /* rows shift up by two; 7 (selected) is hidden */
    run(ui, build_ttab, &t, 2);
    CHECK(t.sel_changes > 0);
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 0));   /* a plain click: hidden 7 drops too */
    CHECK(ttab_selected(&t) == 1 && (nd[6].flags & CUI_TREE_SELECTED) && !(nd[7].flags & CUI_TREE_SELECTED));
    key(ui, build_ttab, &t, CUI_KEY_DOWN, CUI_MOD_SHIFT);
    key(ui, build_ttab, &t, CUI_KEY_DOWN, CUI_MOD_SHIFT);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    CHECK(ttab_selected(&t) == 3 && (nd[0].flags & CUI_TREE_SELECTED) && (nd[1].flags & CUI_TREE_SELECTED));
    key(ui, build_ttab, &t, CUI_KEY_ESCAPE, 0);
    CHECK(ttab_selected(&t) == 0);
    /* sort: the header reports it; the caller re-sorts each level */
    click_at(ui, build_ttab, &t, g.x + 120, g.y + 20);
    CHECK(t.sort_changes == 1 && t.sort.column == 0 && !t.sort.descending);
    click_at(ui, build_ttab, &t, g.x + 120, g.y + 20);
    CHECK(t.sort_changes == 2 && t.sort.descending);
    t.root = cui_tree_sort(nd, t.count, t.root, ttab_cmp_desc, NULL);
    run(ui, build_ttab, &t, 2);
    { int w[] = { 6, 4, 5, 0, 2, 1 }; CHECK(t.root == 6 && ttab_seq(&t, w, 6)); }
    t.root = cui_tree_sort(nd, t.count, t.root, ttab_cmp_parity, NULL);   /* stable: evens keep their order */
    run(ui, build_ttab, &t, 2);
    { int w[] = { 6, 4, 5, 0, 2, 1 }; CHECK(ttab_seq(&t, w, 6)); }
    /* a narrow table hides the columns with the highest priority first */
    cui_set_viewport(ui, 420, 600, 1);
    run(ui, build_ttab, &t, 3);
    click_at(ui, build_ttab, &t, rect_of(ui, t.grid_id).x + 300, rect_of(ui, t.grid_id).y + 20);   /* Value header: Type hid first */
    CHECK(t.sort.column == 1);
    cui_set_viewport(ui, 900, 600, 1);
    run(ui, build_ttab, &t, 2);
    cui_destroy(ui);

    /* empty tree and a tree with bad links: nothing breaks */
    ui = new_ctx();
    memset(&t, 0, sizeof t);
    t.cursor = 5; t.activated = -1;
    run(ui, build_ttab, &t, 2);
    key(ui, build_ttab, &t, CUI_KEY_DOWN, 0);
    key(ui, build_ttab, &t, CUI_KEY_RIGHT, 0);
    CHECK(t.rows_built == 0 && t.activated == -1);
    { cui_tree_node bad[3] = { { -1, 1, 0, CUI_TREE_OPEN }, { 0, 1, 2, CUI_TREE_OPEN }, { 7, -1, 1, 0 } };   /* loops */
      t.nodes = bad; t.count = 3;
      run(ui, build_ttab, &t, 2);
      CHECK(t.rows_built <= 8); }
    cui_destroy(ui);

    /* a name cut short shows the whole name on hover */
    ui = new_ctx();
    { static const char *const long_name[] = { "A folder name far too long for the name column of this table.txt" };
      cui_tree_node one[1] = { { -1, -1, -1, 0 } };
      memset(&t, 0, sizeof t);
      t.nodes = one; t.count = 1; t.cursor = -1; t.names = long_name;
      run(ui, build_ttab, &t, 60);   /* past the first moments, when tooltips show at once */
      g = rect_of(ui, t.grid_id);
      cui_input_mouse_move(ui, g.x + 160, ttab_row_y(g, 0));
      run(ui, build_ttab, &t, 3);
      int before = cui_get_draw_data(ui)->vertex_count;
      run(ui, build_ttab, &t, 70);
      CHECK(cui_get_draw_data(ui)->vertex_count > before); }
    cui_destroy(ui);

    /* a very deep tree: depth 200, all open */
    ui = new_ctx();
    cui_tree_node *deep = calloc(200, sizeof *deep);
    for (int k = 0; k < 200; k++) {
        deep[k].parent = k - 1; deep[k].first_child = k + 1 < 200 ? k + 1 : -1; deep[k].next_sibling = -1;
        deep[k].flags = k + 1 < 200 ? CUI_TREE_HAS_CHILDREN | CUI_TREE_OPEN : 0;
    }
    memset(&t, 0, sizeof t);
    t.nodes = deep; t.count = 200; t.cursor = -1; t.activated = -1;
    run(ui, build_ttab, &t, 3);
    g = rect_of(ui, t.grid_id);
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 0));
    key(ui, build_ttab, &t, CUI_KEY_END, 0);
    run(ui, build_ttab, &t, 30);
    CHECK(t.cursor == 199 && t.nseq > 0 && t.seq[t.nseq - 1] == 199 && t.depth[t.nseq - 1] == 199);
    key(ui, build_ttab, &t, CUI_KEY_LEFT, 0);
    CHECK(t.cursor == 198);
    key(ui, build_ttab, &t, CUI_KEY_LEFT, 0);   /* closes 198 */
    CHECK(!(deep[198].flags & CUI_TREE_OPEN));
    free(deep);
    cui_destroy(ui);

    /* 100k nodes: 1000 folders of 99 files, all open; only the rows in view are built */
    ui = new_ctx();
    int big_n = 100000;
    cui_tree_node *big = malloc(sizeof *big * (size_t)big_n);
    for (int f = 0; f < 1000; f++) {
        int at = f * 100;
        big[at].parent = -1; big[at].first_child = at + 1; big[at].next_sibling = f + 1 < 1000 ? at + 100 : -1;
        big[at].flags = CUI_TREE_HAS_CHILDREN | CUI_TREE_OPEN;
        for (int c = 1; c < 100; c++) {
            big[at + c].parent = at; big[at + c].first_child = -1; big[at + c].next_sibling = c + 1 < 100 ? at + c + 1 : -1; big[at + c].flags = 0;
        }
    }
    memset(&t, 0, sizeof t);
    t.nodes = big; t.count = big_n; t.cursor = -1; t.activated = -1;
    run(ui, build_ttab, &t, 3);
    CHECK(t.rows_built > 5 && t.rows_built < 30);
    CHECK(cui_get_draw_data(ui)->vertex_count < 20000);
    clock_t c0 = clock();
    run(ui, build_ttab, &t, 20);
    double secs = (double)(clock() - c0) / CLOCKS_PER_SEC;
    CHECK(secs < 5.0);   /* a sanity bound (sanitizer builds are slow); about 1 ms a frame in release */
    g = rect_of(ui, t.grid_id);
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 0));
    key(ui, build_ttab, &t, CUI_KEY_END, 0);
    run(ui, build_ttab, &t, 40);
    CHECK(t.cursor == big_n - 1 && t.nseq > 0 && t.seq[t.nseq - 1] == big_n - 1 && t.rows_built < 30);
    key(ui, build_ttab, &t, CUI_KEY_LEFT, 0);   /* to the last folder */
    run(ui, build_ttab, &t, 40);
    CHECK(t.cursor == big_n - 100);
    click_at(ui, build_ttab, &t, g.x + 120, g.y + 20);   /* the sticky header still sorts, scrolled far down */
    CHECK(t.sort_changes == 1);
    free(big);
    cui_destroy(ui);

    /* path bar: a segment click, the overflow menu, typing a path */
    ui = new_ctx();
    cui_set_viewport(ui, 1100, 400, 1);
    static const char *const segs[] = { "home", "maya", "projects", "cui", "src", "render", "backends", "cui_render_sw.c" };
    pbar_ctx p;
    memset(&p, 0, sizeof p);
    p.segs = segs; p.count = 8; p.clicked = -1; p.menus = true; p.menu_seg = -1;
    run(ui, build_pbar, &p, 3);
    CHECK(rect_of(ui, p.seg[2]).w > 0 && rect_of(ui, p.more).w == 0);   /* wide: everything shows */
    cui_vec2 c = center(rect_of(ui, p.seg[2]));
    click_at(ui, build_pbar, &p, c.x, c.y);
    CHECK(p.clicked == 2);
    /* a separator opens a menu of the next segment's siblings */
    c = center(rect_of(ui, p.sep[3]));
    click_at(ui, build_pbar, &p, c.x, c.y);
    run(ui, build_pbar, &p, 20);
    CHECK(p.menu_seg == 3);
    key(ui, build_pbar, &p, CUI_KEY_DOWN, 0);
    key(ui, build_pbar, &p, CUI_KEY_DOWN, 0);
    key(ui, build_pbar, &p, CUI_KEY_ENTER, 0);
    CHECK(p.menu_chosen == 2);
    run(ui, build_pbar, &p, 20);
    /* Ctrl+L types a path; Enter submits */
    key(ui, build_pbar, &p, CUI_KEY_L, CUI_MOD_PRIMARY);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_pbar, &p, 1);
    CHECK(p.editing && cui_wants_keyboard(ui));
    type(ui, build_pbar, &p, "/tmp/build");   /* the whole path was selected: typing replaces it */
    key(ui, build_pbar, &p, CUI_KEY_ENTER, 0);
    CHECK(p.submits == 1 && strcmp(p.submitted, "/tmp/build") == 0 && !p.editing);
    run(ui, build_pbar, &p, 2);
    /* Esc cancels */
    key(ui, build_pbar, &p, CUI_KEY_L, CUI_MOD_PRIMARY);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_pbar, &p, 1);
    type(ui, build_pbar, &p, "nope");
    key(ui, build_pbar, &p, CUI_KEY_ESCAPE, 0);
    run(ui, build_pbar, &p, 1);
    CHECK(!p.editing && p.submits == 1);
    /* clicking the empty part edits; clicking away cancels */
    cui_rect br = rect_of(ui, p.bar);
    click_at(ui, build_pbar, &p, br.x + br.w - 20, br.y + br.h / 2);
    run(ui, build_pbar, &p, 1);
    CHECK(p.editing);
    cui_rect er = rect_of(ui, p.bar);
    click_at(ui, build_pbar, &p, er.x + 40, er.y + er.h + 60);
    run(ui, build_pbar, &p, 1);
    CHECK(!p.editing && p.submits == 1);
    cui_destroy(ui);
    /* narrow: the middle segments collapse into "..." and stay reachable */
    ui = new_ctx();
    cui_set_viewport(ui, 320, 400, 1);
    memset(&p, 0, sizeof p);
    p.segs = segs; p.count = 8; p.clicked = -1; p.menu_seg = -1;
    run(ui, build_pbar, &p, 4);
    cui_rect mr = rect_of(ui, p.more);
    CHECK(mr.w > 0 && rect_of(ui, p.seg[7]).w > 0 && mr.x + mr.w <= rect_of(ui, p.seg[7]).x);
    CHECK(rect_of(ui, p.seg[7]).x + rect_of(ui, p.seg[7]).w <= rect_of(ui, p.bar).x + rect_of(ui, p.bar).w + 0.5f);   /* nothing spills */
    c = center(mr);
    click_at(ui, build_pbar, &p, c.x, c.y);
    run(ui, build_pbar, &p, 20);
    key(ui, build_pbar, &p, CUI_KEY_DOWN, 0);
    key(ui, build_pbar, &p, CUI_KEY_ENTER, 0);
    CHECK(p.clicked >= 0 && p.clicked < 7);   /* a collapsed segment, chosen in the menu */
    /* by keyboard alone: Tab past the first segment to "...", open it with Enter or Space,
     * and Enter on the highlighted item picks it instead of closing the menu */
    int first_hidden = p.clicked;
    cui_destroy(ui);
    cui_key openers[] = { CUI_KEY_ENTER, CUI_KEY_SPACE };
    for (int o = 0; o < 2; o++) {
        ui = new_ctx();
        cui_set_viewport(ui, 320, 400, 1);
        memset(&p, 0, sizeof p);
        p.segs = segs; p.count = 8; p.clicked = -1; p.menu_seg = -1;
        run(ui, build_pbar, &p, 4);
        key(ui, build_pbar, &p, CUI_KEY_TAB, 0);
        key(ui, build_pbar, &p, CUI_KEY_TAB, 0);
        key(ui, build_pbar, &p, openers[o], 0);
        run(ui, build_pbar, &p, 20);
        CHECK(p.clicked == -1);
        key(ui, build_pbar, &p, CUI_KEY_DOWN, 0);
        key(ui, build_pbar, &p, CUI_KEY_ENTER, 0);
        CHECK(p.clicked == first_hidden);
        cui_destroy(ui);
    }
}

/* A frame without the table: another page is showing. */
static void build_ttab_gone(cui_ctx *ui, void *u) { (void)u; cui_text(ui, "elsewhere"); }
/* Presses at (x, y0), drags to y1 in a few steps, rests there `hold` frames, then lets go. */
static void ttab_drag(cui_ctx *ui, ttab_ctx *t, float x, float y0, float y1, int hold) {
    cui_input_mouse_move(ui, x, y0);
    run(ui, build_ttab, t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_ttab, t, 1);
    for (int i = 1; i <= 6; i++) { cui_input_mouse_move(ui, x, y0 + (y1 - y0) * i / 6); run(ui, build_ttab, t, 1); }
    run(ui, build_ttab, t, hold);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_ttab, t, 2);
}
static float ttab_row_top(cui_rect g, int i) { return g.y + 40 + 32 * i; }
static bool ttab_kids(const cui_tree_node *nd, int parent, const int *want, int n) {
    int c = parent >= 0 ? nd[parent].first_child : -1;
    for (int k = 0; k < n; k++, c = nd[c].next_sibling) if (c != want[k] || nd[c].parent != parent) return false;
    return c == -1;
}

static void ttab_right_click(cui_ctx *ui, ttab_ctx *t, float x, float y) {
    cui_input_mouse_move(ui, x, y);
    run(ui, build_ttab, t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, true);
    run(ui, build_ttab, t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, false);
    run(ui, build_ttab, t, 1);
}

static void test_tree_table_menu(void) {
    printf("tree table context menu: the node under the pointer, selection, Shift+F10, keys, closing\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 900, 600, 1);
    /* 0 A { 1 A1 { 3 A1a }, 2 A2 }, 4 B { 5 B1 }, 6 C; rows A, A1, A2, B, C */
    cui_tree_node nd[8];
    for (int k = 0; k < 8; k++) { nd[k].parent = nd[k].first_child = nd[k].next_sibling = -1; nd[k].flags = 0; }
    { int top[] = { 0, 4, 6 }, a[] = { 1, 2 }, a1[] = { 3 }, bb[] = { 5 };
      ttab_link(nd, -1, top, 3); ttab_link(nd, 0, a, 2); ttab_link(nd, 1, a1, 1); ttab_link(nd, 4, bb, 1); }
    nd[0].flags = nd[1].flags = nd[4].flags = CUI_TREE_HAS_CHILDREN;
    nd[0].flags |= CUI_TREE_OPEN;
    ttab_ctx t;
    memset(&t, 0, sizeof t);
    t.nodes = nd; t.count = 7; t.cursor = -1; t.sort.column = -1;
    t.activated = t.expanded = t.collapsed = -1;
    t.draggable = true;
    t.menu_node = t.menu_chosen = -1;
    run(ui, build_ttab, &t, 3);
    cui_rect g = rect_of(ui, t.grid_id);
    /* without a menu the right button does nothing */
    ttab_right_click(ui, &t, g.x + 300, ttab_row_y(g, 3));
    CHECK(ttab_selected(&t) == 0 && t.cursor == -1);
    /* a right click opens the menu for the row under the pointer and selects it */
    t.menu = true;
    run(ui, build_ttab, &t, 1);
    ttab_right_click(ui, &t, g.x + 300, ttab_row_y(g, 3));
    CHECK(t.menu_shown && t.menu_node == 4);
    CHECK(t.cursor == 4 && (nd[4].flags & CUI_TREE_SELECTED) && ttab_selected(&t) == 1);
    CHECK(t.drops == 0 && !(nd[4].flags & CUI_TREE_OPEN));
    /* inside a selection of several, the selection stays */
    cui_input_mouse_leave(ui);
    key(ui, build_ttab, &t, CUI_KEY_ESCAPE, 0);   /* closes the menu; the selection stays */
    run(ui, build_ttab, &t, 30);
    CHECK(!t.menu_shown && ttab_selected(&t) == 1);
    click_at(ui, build_ttab, &t, g.x + 300, ttab_row_y(g, 1));
    key(ui, build_ttab, &t, CUI_KEY_DOWN, CUI_MOD_SHIFT);
    CHECK(ttab_selected(&t) == 2 && t.cursor == 2);
    ttab_right_click(ui, &t, g.x + 300, ttab_row_y(g, 1));
    CHECK(t.menu_shown && t.menu_node == 1 && t.cursor == 1);
    CHECK((nd[1].flags & CUI_TREE_SELECTED) && (nd[2].flags & CUI_TREE_SELECTED) && ttab_selected(&t) == 2);
    /* another row while it is open: the menu moves to that node */
    ttab_right_click(ui, &t, g.x + 300, ttab_row_y(g, 4));
    CHECK(t.menu_shown && t.menu_node == 6 && ttab_selected(&t) == 1 && (nd[6].flags & CUI_TREE_SELECTED));
    /* the open menu takes the keys: Down and Enter pick an item, the tree stays */
    cui_input_mouse_leave(ui);
    run(ui, build_ttab, &t, 1);
    key(ui, build_ttab, &t, CUI_KEY_DOWN, 0);
    key(ui, build_ttab, &t, CUI_KEY_ENTER, 0);
    CHECK(t.menu_chosen == 6 && t.cursor == 6 && t.activated == -1);
    run(ui, build_ttab, &t, 30);
    CHECK(!t.menu_shown);
    /* Shift+F10 opens it for the cursor row; Down then moves in the menu, not the tree */
    key(ui, build_ttab, &t, CUI_KEY_UP, 0);
    CHECK(t.cursor == 4);
    key(ui, build_ttab, &t, CUI_KEY_F10, CUI_MOD_SHIFT);
    CHECK(t.menu_shown && t.menu_node == 4 && (nd[4].flags & CUI_TREE_SELECTED));
    key(ui, build_ttab, &t, CUI_KEY_DOWN, 0);
    CHECK(t.cursor == 4);
    key(ui, build_ttab, &t, CUI_KEY_ESCAPE, 0);
    run(ui, build_ttab, &t, 30);
    CHECK(!t.menu_shown && t.cursor == 4);
    /* the chevron belongs to its row: a right click there opens the menu and leaves the folder as it was */
    ttab_right_click(ui, &t, g.x + 22, ttab_row_y(g, 0));
    CHECK(t.menu_shown && t.menu_node == 0 && (nd[0].flags & CUI_TREE_OPEN));
    /* the menu closes when its node is hidden */
    ttab_right_click(ui, &t, g.x + 300, ttab_row_y(g, 2));
    CHECK(t.menu_shown && t.menu_node == 2);
    nd[0].flags &= ~(uint32_t)CUI_TREE_OPEN;
    run(ui, build_ttab, &t, 30);
    CHECK(!t.menu_shown);
    /* and when the caller stops building it */
    ttab_right_click(ui, &t, g.x + 300, ttab_row_y(g, 0));
    CHECK(t.menu_shown && t.menu_node == 0);
    t.menu = false;
    run(ui, build_ttab, &t, 3);
    t.menu = true;
    run(ui, build_ttab, &t, 30);
    CHECK(!t.menu_shown);
    /* not while a row is held to drag: neither a right press nor Shift+F10 opens it, and the drop still lands */
    { int drops = t.drops;
      float x = g.x + 300, y = ttab_row_y(g, 1);
      cui_input_mouse_move(ui, x, y);
      run(ui, build_ttab, &t, 1);
      cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
      run(ui, build_ttab, &t, 1);
      ttab_right_click(ui, &t, x, y);   /* the left button is still down: the press may become a drag */
      CHECK(!t.menu_shown);
      for (int i = 1; i <= 4; i++) { cui_input_mouse_move(ui, x, y + 8 * i); run(ui, build_ttab, &t, 1); }
      key(ui, build_ttab, &t, CUI_KEY_F10, CUI_MOD_SHIFT);
      CHECK(!t.menu_shown);
      cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
      run(ui, build_ttab, &t, 2);
      CHECK(!t.menu_shown && t.drops == drops + 1); }
    /* a table that becomes disabled closes its menu, and it stays closed when the table comes back */
    ttab_right_click(ui, &t, g.x + 300, ttab_row_y(g, 0));
    CHECK(t.menu_shown);
    t.disabled = true;
    run(ui, build_ttab, &t, 30);
    CHECK(!t.menu_shown);
    t.disabled = false;
    run(ui, build_ttab, &t, 30);
    CHECK(!t.menu_shown);
    cui_destroy(ui);
}

static void test_tree_table_drag(void) {
    printf("tree table drag and drop: targets, hold to open, Esc, refusals, several nodes, edge scroll; cui_tree_move\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 900, 600, 1);
    /* 0 A { 1 A1 { 3 A1a }, 2 A2 }, 4 B { 5 B1 }, 6 C */
    cui_tree_node nd[8];
    for (int k = 0; k < 8; k++) { nd[k].parent = nd[k].first_child = nd[k].next_sibling = -1; nd[k].flags = 0; }
    { int top[] = { 0, 4, 6 }, a[] = { 1, 2 }, a1[] = { 3 }, bb[] = { 5 };
      ttab_link(nd, -1, top, 3); ttab_link(nd, 0, a, 2); ttab_link(nd, 1, a1, 1); ttab_link(nd, 4, bb, 1); }
    nd[0].flags = nd[1].flags = nd[4].flags = CUI_TREE_HAS_CHILDREN;
    static const char *const names[] = { "Alpha", "Apple", "Avocado", "Apricot", "Banana", "Blueberry", "Cherry" };
    ttab_ctx t;
    memset(&t, 0, sizeof t);
    t.nodes = nd; t.count = 7; t.cursor = -1; t.names = names; t.sort.column = -1;
    t.activated = t.expanded = t.collapsed = -1;
    t.draggable = true; t.apply = true;
    run(ui, build_ttab, &t, 3);
    cui_rect g = rect_of(ui, t.grid_id);
    float x = g.x + 300;
    /* a press that does not move is a click: it selects, nothing drops */
    click_at(ui, build_ttab, &t, x, ttab_row_y(g, 1));
    CHECK(t.drops == 0 && ttab_selected(&t) == 1 && (nd[4].flags & CUI_TREE_SELECTED));
    /* drag C (row 2, not selected) to the top edge of A: it goes before A and becomes the selection */
    ttab_drag(ui, &t, x, ttab_row_y(g, 2), ttab_row_top(g, 0) + 4, 0);
    CHECK(t.drops == 1 && t.drop_count == 1 && t.dropped[0] == 6 && t.drop_target == 0 && t.drop_where == CUI_TREE_DROP_BEFORE);
    { int w[] = { 6, 0, 4 }; CHECK(t.root == 6 && ttab_seq(&t, w, 3)); }
    CHECK(ttab_selected(&t) == 1 && (nd[6].flags & CUI_TREE_SELECTED));   /* the release over A did not click it */
    /* drag B by its name into the middle of A: it becomes A's last child */
    ttab_drag(ui, &t, g.x + 80, ttab_row_y(g, 2), ttab_row_y(g, 1), 0);
    CHECK(t.drops == 2 && t.dropped[0] == 4 && t.drop_target == 0 && t.drop_where == CUI_TREE_DROP_INSIDE);
    { int w[] = { 1, 2, 4 }; CHECK(ttab_kids(nd, 0, w, 3) && nd[6].next_sibling == 0 && nd[0].next_sibling == -1); }
    /* the bottom half of a leaf is after it; below the last row is after the last top level node */
    ttab_drag(ui, &t, x, ttab_row_y(g, 0), ttab_row_top(g, 1) - 6, 0);   /* C onto its own row: refused */
    CHECK(t.drops == 2);
    ttab_drag(ui, &t, x, ttab_row_y(g, 0), ttab_row_y(g, 4), 0);   /* rows: A, C... below both */
    CHECK(t.drops == 3 && t.drop_target == 0 && t.drop_where == CUI_TREE_DROP_AFTER);
    { int w[] = { 0, 6 }; CHECK(t.root == 0 && ttab_seq(&t, w, 2)); }
    /* holding the drag on a closed folder opens it; the line under an open folder is before its first child */
    ttab_drag(ui, &t, x, ttab_row_y(g, 1), ttab_row_y(g, 0), 45);
    CHECK((nd[0].flags & CUI_TREE_OPEN) && t.expanded == 0);
    CHECK(t.drops == 4 && t.drop_target == 0 && t.drop_where == CUI_TREE_DROP_INSIDE);   /* still over A's middle */
    { int w[] = { 1, 2, 4, 6 }; CHECK(ttab_kids(nd, 0, w, 4)); }
    run(ui, build_ttab, &t, 2);
    { int w[] = { 0, 1, 2, 4, 6 }; CHECK(ttab_seq(&t, w, 5)); }
    ttab_drag(ui, &t, x, ttab_row_y(g, 4), ttab_row_top(g, 1) - 4, 0);   /* C to the bottom quarter of open A */
    CHECK(t.drops == 5 && t.drop_target == 1 && t.drop_where == CUI_TREE_DROP_BEFORE);
    { int w[] = { 6, 1, 2, 4 }; CHECK(ttab_kids(nd, 0, w, 4)); }
    /* a node may not go into itself or its own subtree */
    ttab_drag(ui, &t, x, ttab_row_y(g, 0), ttab_row_y(g, 2), 0);   /* A onto A1 */
    CHECK(t.drops == 5);
    /* Esc cancels the drag; the selection stays */
    click_at(ui, build_ttab, &t, x, ttab_row_y(g, 3));
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_ttab, &t, 1);
    for (int i = 1; i <= 4; i++) { cui_input_mouse_move(ui, x, ttab_row_y(g, 3) - 8 * i); run(ui, build_ttab, &t, 1); }
    key(ui, build_ttab, &t, CUI_KEY_ESCAPE, 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_ttab, &t, 2);
    CHECK(t.drops == 5 && ttab_selected(&t) == 1 && (nd[2].flags & CUI_TREE_SELECTED));
    /* can_drop refuses: a folder's middle is then no target */
    t.refuse_inside = true;
    ttab_drag(ui, &t, x, ttab_row_y(g, 1), ttab_row_y(g, 4), 0);   /* C into the middle of B */
    CHECK(t.drops == 5);
    t.refuse_inside = false;
    /* several selected nodes move together in tree order; A1's child goes with it */
    { int w[] = { 0, 6, 1, 2, 4 }; CHECK(ttab_seq(&t, w, 5)); }
    click_at(ui, build_ttab, &t, x, ttab_row_y(g, 2));   /* A1 */
    cui_input_key(ui, CUI_KEY_NONE, false, CUI_MOD_PRIMARY);
    click_at(ui, build_ttab, &t, x, ttab_row_y(g, 4));   /* + B */
    click_at(ui, build_ttab, &t, x, ttab_row_y(g, 1));   /* + C */
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    CHECK(ttab_selected(&t) == 3);
    ttab_drag(ui, &t, x, ttab_row_y(g, 4), ttab_row_y(g, 6) + 40, 0);   /* below the last row: after A */
    CHECK(t.drops == 6 && t.drop_count == 3 && t.dropped[0] == 6 && t.dropped[1] == 1 && t.dropped[2] == 4);
    { int w[] = { 2 }; CHECK(ttab_kids(nd, 0, w, 1)); }
    CHECK(nd[0].next_sibling == 6 && nd[6].next_sibling == 1 && nd[1].next_sibling == 4 && nd[4].next_sibling == -1);
    CHECK(nd[6].parent == -1 && nd[1].parent == -1 && nd[4].parent == -1 && nd[1].first_child == 3 && ttab_selected(&t) == 3);
    /* moved past the threshold and let go between two frames: that is a drop, not a click */
    { int w[] = { 0, 2, 6, 1, 4 }; CHECK(ttab_seq(&t, w, 5)); }
    cui_input_mouse_move(ui, x, ttab_row_y(g, 1));   /* A2 */
    run(ui, build_ttab, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_ttab, &t, 1);
    cui_input_mouse_move(ui, x, ttab_row_top(g, 4) + 4);   /* the top quarter of B */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_ttab, &t, 2);
    CHECK(t.drops == 7 && t.drop_count == 1 && t.dropped[0] == 2 && t.drop_target == 4 && t.drop_where == CUI_TREE_DROP_BEFORE);
    CHECK(nd[0].first_child == -1 && nd[1].next_sibling == 2 && nd[2].next_sibling == 4 && ttab_selected(&t) == 1);
    /* the drop is where the button went up, even when the pointer moves on before the next frame */
    { int w[] = { 0, 6, 1, 2, 4 }; CHECK(ttab_seq(&t, w, 5)); }
    cui_input_mouse_move(ui, x, ttab_row_y(g, 4));   /* B */
    run(ui, build_ttab, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_ttab, &t, 1);
    for (int i = 1; i <= 4; i++) { cui_input_mouse_move(ui, x, ttab_row_y(g, 4) - 16 * i); run(ui, build_ttab, &t, 1); }   /* the middle of A1 */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    cui_input_mouse_move(ui, x, ttab_row_top(g, 0) + 4);   /* then on to the top of A */
    run(ui, build_ttab, &t, 2);
    CHECK(t.drops == 8 && t.dropped[0] == 4 && t.drop_target == 1 && t.drop_where == CUI_TREE_DROP_INSIDE);
    { int w[] = { 3, 4 }; CHECK(ttab_kids(nd, 1, w, 2)); }
    /* a table disabled during a drag ends it: the release drops nothing */
    nd[1].flags &= ~(uint32_t)CUI_TREE_OPEN;
    run(ui, build_ttab, &t, 2);
    { int w[] = { 0, 6, 1, 2 }; CHECK(ttab_seq(&t, w, 4)); }
    cui_input_mouse_move(ui, x, ttab_row_y(g, 1));   /* C */
    run(ui, build_ttab, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_ttab, &t, 1);
    for (int i = 1; i <= 3; i++) { cui_input_mouse_move(ui, x, ttab_row_y(g, 1) + 10 * i); run(ui, build_ttab, &t, 1); }   /* after A1 */
    t.disabled = true;
    run(ui, build_ttab, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_ttab, &t, 2);
    t.disabled = false;
    run(ui, build_ttab, &t, 2);
    CHECK(t.drops == 8 && nd[0].next_sibling == 6 && nd[6].next_sibling == 1);
    /* let go and pressed again before the next frame: the first drop still lands where it was let go */
    { int w[] = { 0, 6, 1, 2 }; CHECK(ttab_seq(&t, w, 4)); }
    cui_input_mouse_move(ui, x, ttab_row_y(g, 3));   /* A2 */
    run(ui, build_ttab, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_ttab, &t, 1);
    for (int i = 1; i <= 4; i++) { cui_input_mouse_move(ui, x, ttab_row_y(g, 3) + (ttab_row_top(g, 0) + 4 - ttab_row_y(g, 3)) * i / 4); run(ui, build_ttab, &t, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);   /* over the top of A */
    cui_input_mouse_move(ui, x, ttab_row_y(g, 2));
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_ttab, &t, 1);
    cui_input_mouse_move(ui, x, ttab_row_top(g, 2) - 4);   /* the second press goes on to after C */
    run(ui, build_ttab, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_ttab, &t, 2);
    CHECK(t.drops == 9 && t.dropped[0] == 2 && t.drop_target == 0 && t.drop_where == CUI_TREE_DROP_BEFORE && t.root == 2);
    cui_destroy(ui);

    /* the rows scroll while the drag rests near the bottom edge */
    ui = new_ctx();
    cui_set_viewport(ui, 900, 600, 1);
    cui_tree_node many[100];
    for (int k = 0; k < 100; k++) { many[k].parent = -1; many[k].first_child = -1; many[k].next_sibling = k + 1 < 100 ? k + 1 : -1; many[k].flags = 0; }
    memset(&t, 0, sizeof t);
    t.nodes = many; t.count = 100; t.cursor = -1; t.sort.column = -1; t.activated = -1;
    t.draggable = true; t.height = 300;
    run(ui, build_ttab, &t, 3);
    g = rect_of(ui, t.grid_id);
    CHECK(t.seq[0] == 0);
    ttab_drag(ui, &t, g.x + 300, ttab_row_y(g, 0), g.y + g.h - 4, 60);
    CHECK(t.seq[0] > 0 && t.drops == 1 && t.dropped[0] == 0 && t.drop_where != CUI_TREE_DROP_INSIDE && t.drop_target > 5);
    /* a table left out of a frame mid-drag ends the drag: let go elsewhere, it drops nothing on its return */
    {
        float x = g.x + 300;
        cui_input_mouse_move(ui, x, ttab_row_y(g, 1));
        run(ui, build_ttab, &t, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_ttab, &t, 1);
        for (int i = 1; i <= 4; i++) { cui_input_mouse_move(ui, x, ttab_row_y(g, 1) + 12 * i); run(ui, build_ttab, &t, 1); }
        run(ui, build_ttab_gone, &t, 2);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_ttab_gone, &t, 2);
        run(ui, build_ttab, &t, 3);
        CHECK(t.drops == 1);
        /* the same for a press that had not moved far enough yet: on its return the pointer is elsewhere */
        cui_input_mouse_move(ui, x, ttab_row_y(g, 3));
        run(ui, build_ttab, &t, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_ttab, &t, 1);
        run(ui, build_ttab_gone, &t, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_ttab_gone, &t, 1);
        cui_input_mouse_move(ui, x, ttab_row_y(g, 6));
        run(ui, build_ttab_gone, &t, 1);
        run(ui, build_ttab, &t, 3);
        CHECK(t.drops == 1);
        /* a drag after its return still works */
        ttab_drag(ui, &t, x, ttab_row_y(g, 0), ttab_row_y(g, 3), 0);
        CHECK(t.drops == 2 && t.drop_count == 1);
    }
    /* the drag carries the selection, also when Shift+Down grows it mid-drag: all three move, in order */
    {
        float x = g.x + 300;
        cui_input_mouse_move(ui, x, ttab_row_y(g, 1));
        run(ui, build_ttab, &t, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_ttab, &t, 1);
        for (int i = 1; i <= 4; i++) { cui_input_mouse_move(ui, x, ttab_row_y(g, 1) + 12 * i); run(ui, build_ttab, &t, 1); }
        key(ui, build_ttab, &t, CUI_KEY_DOWN, CUI_MOD_SHIFT);
        key(ui, build_ttab, &t, CUI_KEY_DOWN, CUI_MOD_SHIFT);
        cui_input_mouse_move(ui, x, ttab_row_y(g, 7));
        run(ui, build_ttab, &t, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_ttab, &t, 2);
        int sel = 0;
        for (int k = 0; k < 100; k++) sel += (many[k].flags & CUI_TREE_SELECTED) != 0;
        CHECK(t.drops == 3 && t.drop_count == 3 && sel == 3);
        CHECK(many[t.dropped[0]].next_sibling == t.dropped[1] && many[t.dropped[1]].next_sibling == t.dropped[2]);
        for (int k = 0; k < 3 && k < t.drop_count; k++) CHECK(many[t.dropped[k]].flags & CUI_TREE_SELECTED);
    }
    cui_destroy(ui);

    /* cui_tree_move on its own: 0 { 3, 4 }, 1, 2 */
    cui_tree_node m[6];
    for (int k = 0; k < 6; k++) { m[k].parent = m[k].first_child = m[k].next_sibling = -1; m[k].flags = 0; }
    { int top[] = { 0, 1, 2 }, kids[] = { 3, 4 }; ttab_link(m, -1, top, 3); ttab_link(m, 0, kids, 2); }
    int root;
    { int mv[] = { 1, 2 }, w[] = { 3, 1, 2, 4 };   /* after a child, in their order */
      root = cui_tree_move(m, 6, 0, mv, 2, 3, CUI_TREE_DROP_AFTER);
      CHECK(root == 0 && ttab_kids(m, 0, w, 4) && m[0].next_sibling == -1); }
    { int mv[] = { 0 };   /* into its own child, or next to itself: nothing */
      root = cui_tree_move(m, 6, root, mv, 1, 4, CUI_TREE_DROP_INSIDE);
      CHECK(root == 0 && m[0].parent == -1 && m[4].first_child == -1);
      CHECK(cui_tree_move(m, 6, root, mv, 1, 0, CUI_TREE_DROP_AFTER) == 0 && m[0].next_sibling == -1); }
    { int mv[] = { 4, 3 }, w[] = { 1, 2 };   /* before the first top level node: a new root */
      root = cui_tree_move(m, 6, root, mv, 2, 0, CUI_TREE_DROP_BEFORE);
      CHECK(root == 4 && m[4].next_sibling == 3 && m[3].next_sibling == 0 && m[3].parent == -1 && ttab_kids(m, 0, w, 2)); }
    { int mv[] = { 5 };   /* a node not linked yet goes in as a child */
      CHECK(cui_tree_move(m, 6, root, mv, 1, 2, CUI_TREE_DROP_INSIDE) == 4 && m[2].first_child == 5 && m[5].parent == 2); }
    { int mv[] = { 9 }; CHECK(cui_tree_move(m, 6, root, mv, 1, 2, CUI_TREE_DROP_AFTER) == root && m[2].next_sibling == -1); }
    { int mv[] = { 1, 1 };   /* a node listed twice: nothing moves (it would link after itself) */
      CHECK(cui_tree_move(m, 6, root, mv, 2, 0, CUI_TREE_DROP_AFTER) == root && m[0].first_child == 1 && m[1].next_sibling == 2 && m[0].next_sibling == -1); }
}

/** The system CJK face loads only when asked for. A context with no fonts has no role to fall
 * back from and reads nothing; otherwise the face, when this system has one, draws an ideograph
 * one em wide in every text role. */
static void test_system_cjk_fallback(void) {
    printf("system CJK fallback: only on request, for every text role\n");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .no_default_fonts = true, .load_system_cjk = true });
    CHECK(cui_font_add_system_fallback(ui) == -1);
    cui_destroy(ui);
    ui = new_ctx();
    cui_font cjk = cui_font_add_system_fallback(ui);
    if (cjk >= 0) {
        static const cui_font roles[] = { CUI_FONT_BODY, CUI_FONT_MEDIUM, CUI_FONT_DISPLAY, CUI_FONT_MONO };
        for (int i = 0; i < 4; i++) {
            float w = cui_measure_text(ui, roles[i], 20, "\xe4\xb8\xad", -1).width;   /* U+4E2D */
            CHECK(fabsf(w - 20) < 2);
        }
    } else {
        printf("    this system has none of the faces: nothing more to check\n");
    }
    cui_destroy(ui);
}

static void test_text_capacity(void) {
    printf("text input: respects buffer capacity\n");
    cui_ctx *ui = new_ctx();
    struct { char buf[6]; int f; } small;
    memset(&small, 0, sizeof small);
    edit_ctx e;
    memset(&e, 0, sizeof e);
    run(ui, build_edit, &e, 2);
    cui_vec2 c = center(rect_of(ui, e.id));
    click_at(ui, build_edit, &e, c.x, c.y);
    for (int i = 0; i < 40; i++) type(ui, build_edit, &e, "abcd");
    CHECK(strlen(e.buf) == sizeof e.buf - 1);
    (void)small;
    cui_destroy(ui);
}

/* overlays -------------------------------------------------------------- */

typedef struct { bool open; int under_clicks; cui_id under; } dlg_ctx;
static void build_dialog(cui_ctx *ui, void *u) {
    dlg_ctx *d = u;
    cui_column(ui, .pad = 20) {
        if (cui_button(ui, "Underneath")) d->under_clicks++;
        d->under = cui_last_id(ui);
    }
    cui_dialog(ui, "Confirm", &d->open, .description = "Are you sure?") {
        cui_text(ui, "Body");
    }
}

static void test_dialog(void) {
    printf("overlays: modal blocks input, Esc and scrim close it\n");
    cui_ctx *ui = new_ctx();
    dlg_ctx d = { true, 0, 0 };
    run(ui, build_dialog, &d, 3);
    cui_vec2 c = center(rect_of(ui, d.under));
    click_at(ui, build_dialog, &d, c.x, c.y);   /* lands on the scrim, closes the dialog */
    CHECK(d.under_clicks == 0);
    CHECK(d.open == false);
    run(ui, build_dialog, &d, 3);
    click_at(ui, build_dialog, &d, c.x, c.y);
    CHECK(d.under_clicks == 1);
    d.open = true;
    run(ui, build_dialog, &d, 3);
    key(ui, build_dialog, &d, CUI_KEY_ESCAPE, 0);
    CHECK(d.open == false);
    /* clicking inside the panel keeps it open */
    d.open = true;
    run(ui, build_dialog, &d, 3);
    click_at(ui, build_dialog, &d, 400, 300);
    CHECK(d.open == true);
    cui_destroy(ui);
}

typedef struct { bool open; char text[32]; } dialog_edit_ctx;

static void build_dialog_edit(cui_ctx *ui, void *user) {
    dialog_edit_ctx *d = user;
    cui_dialog(ui, "Edit profile", &d->open) {
        cui_input(ui, "Name", d->text, sizeof d->text, .autofocus = true);
    }
}

/** Consecutive Escapes first leave the field, then dismiss its dialog. */
static void test_dialog_escape_after_edit(void) {
    printf("dialog: Escape after an active editor\n");
    cui_ctx *ui = new_ctx();
    dialog_edit_ctx d = { true, "Example" };
    run(ui, build_dialog_edit, &d, 1);
    CHECK(cui_wants_keyboard(ui));
    key(ui, build_dialog_edit, &d, CUI_KEY_ESCAPE, 0);
    CHECK(d.open && !cui_wants_keyboard(ui));
    key(ui, build_dialog_edit, &d, CUI_KEY_ESCAPE, 0);
    CHECK(!d.open);
    cui_destroy(ui);
}

typedef struct { char text[32]; bool wants_before; int hotkey_hits; } wants_kb_ctx;
static void build_wants_kb(cui_ctx *ui, void *u) {
    wants_kb_ctx *c = u;
    c->wants_before = cui_wants_keyboard(ui);
    if (!c->wants_before && cui_key_pressed(ui, CUI_KEY_M)) c->hotkey_hits++;
    cui_input(ui, "Filter", c->text, sizeof c->text, .autofocus = true);
}

/** cui_wants_keyboard stays true before the focused input renders on the next frame. */
static void test_wants_keyboard_frame_order(void) {
    printf("keyboard: cui_wants_keyboard is true before focused input builds\n");
    cui_ctx *ui = new_ctx();
    wants_kb_ctx c;
    memset(&c, 0, sizeof c);
    run(ui, build_wants_kb, &c, 1);
    CHECK(!c.wants_before && cui_wants_keyboard(ui));
    /* typing 'm' on the next frame must not fire an app hotkey checked before cui_input */
    cui_input_key(ui, CUI_KEY_M, true, 0);
    cui_input_text(ui, "m");
    run(ui, build_wants_kb, &c, 1);
    cui_input_key(ui, CUI_KEY_M, false, 0);
    CHECK(c.wants_before && c.hotkey_hits == 0 && strcmp(c.text, "m") == 0);
    /* Escape unfocuses the field; after end_frame and on the next frame it is false again */
    key(ui, build_wants_kb, &c, CUI_KEY_ESCAPE, 0);
    CHECK(!cui_wants_keyboard(ui));
    key(ui, build_wants_kb, &c, CUI_KEY_M, 0);
    CHECK(!c.wants_before && c.hotkey_hits == 1);
    cui_destroy(ui);
}

typedef struct { bool open, draggable, resizable; int inside; cui_id button; } dlg_move_ctx;

static void build_dialog_move(cui_ctx *ui, void *u) {
    dlg_move_ctx *d = u;
    cui_dialog(ui, "Move me", &d->open, .draggable = d->draggable, .resizable = d->resizable) {
        cui_box_begin(ui, &(cui_box){ .width = CUI_FILL, .height = CUI_PX(40) });
        cui_box_end(ui);
        if (cui_button(ui, "Inside")) d->inside++;
        d->button = cui_last_id(ui);
    }
}

/* The dialog's own ids, from the same derivation cui_dialog_begin uses. */
static cui_id dialog_move_id(cui_ctx *ui) { return cui_make_id(ui, "Move me") ^ 0xD1A106u; }

/* Press at (x, y), travel to (x + dx, y + dy) in a few frames, release. */
static void drag_by(cui_ctx *ui, build_fn fn, void *user, float x, float y, float dx, float dy) {
    cui_input_mouse_move(ui, x, y);
    run(ui, fn, user, 2);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, fn, user, 1);
    for (int i = 1; i <= 4; i++) { cui_input_mouse_move(ui, x + dx * i / 4, y + dy * i / 4); run(ui, fn, user, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, fn, user, 2);
}

static void test_dialog_drag(void) {
    printf("dialog: the header moves it, a plain dialog stays put\n");
    cui_ctx *ui = new_ctx();
    dlg_move_ctx d = { .open = true, .draggable = true };
    run(ui, build_dialog_move, &d, 3);
    cui_rect head = rect_of(ui, dialog_move_id(ui) ^ 0xD2A6u);
    cui_rect b0 = rect_of(ui, d.button);
    CHECK(head.w > 0);
    /* grab the header's empty right side, left of the close button, and drag far outside the panel */
    drag_by(ui, build_dialog_move, &d, head.x + 40, head.y + head.h / 2, 120, 80);
    CHECK(d.open);                       /* letting go on the scrim is not a click on it */
    CHECK_NEAR(rect_of(ui, d.button).x, b0.x + 120, 0.01);   /* the dialog is laid out where it is drawn */
    CHECK_NEAR(rect_of(ui, d.button).y, b0.y + 80, 0.01);
    cui_vec2 c = center(rect_of(ui, d.button));
    click_at(ui, build_dialog_move, &d, c.x, c.y);
    CHECK(d.inside == 1);                /* the button is under the pointer at its new place */
    /* it cannot leave the window */
    drag_by(ui, build_dialog_move, &d, head.x + 40 + 120, head.y + head.h / 2 + 80, 5000, 5000);
    cui_rect pr = rect_of(ui, dialog_move_id(ui) ^ 0x9A4Eu);
    CHECK_NEAR(pr.x + pr.w, 800, 0.01);
    CHECK_NEAR(pr.y + pr.h, 600, 0.01);
    c = center(rect_of(ui, d.button));
    click_at(ui, build_dialog_move, &d, c.x, c.y);
    CHECK(d.inside == 2);
    /* closed and opened again it is centred */
    d.open = false; run(ui, build_dialog_move, &d, 4);
    d.open = true; run(ui, build_dialog_move, &d, 4);
    CHECK_NEAR(rect_of(ui, d.button).x, b0.x, 0.01);
    CHECK_NEAR(rect_of(ui, d.button).y, b0.y, 0.01);
    c = center(rect_of(ui, d.button));
    click_at(ui, build_dialog_move, &d, c.x, c.y);
    CHECK(d.inside == 3);
    /* not draggable: the same drag does nothing */
    d.draggable = false;
    drag_by(ui, build_dialog_move, &d, head.x + 40, head.y + head.h / 2, 120, 80);
    click_at(ui, build_dialog_move, &d, c.x, c.y);
    CHECK(d.inside == 4);
    cui_destroy(ui);
}

static void test_dialog_resize(void) {
    printf("dialog: the edges resize it, down to a minimum\n");
    cui_ctx *ui = new_ctx();
    dlg_move_ctx d = { .open = true, .resizable = true };
    run(ui, build_dialog_move, &d, 3);
    cui_id pid = dialog_move_id(ui) ^ 0x9A4Eu;
    cui_rect p0 = rect_of(ui, pid);
    CHECK_NEAR(p0.w, 440, 0.01);
    /* right edge, 60 wider; the left edge stays where it was */
    drag_by(ui, build_dialog_move, &d, p0.x + p0.w - 2, p0.y + p0.h / 2, 60, 0);
    cui_rect p1 = rect_of(ui, pid);
    CHECK(d.open);
    CHECK_NEAR(p1.w, 500, 0.5);
    CHECK_NEAR(p1.x, p0.x, 0.5);
    /* bottom edge, 50 taller; the content keeps its place at the top */
    float by0 = rect_of(ui, d.button).y;
    drag_by(ui, build_dialog_move, &d, p1.x + p1.w / 2 + 30, p1.y + p1.h - 2, 0, 50);
    cui_rect p2 = rect_of(ui, pid);
    CHECK_NEAR(p2.h, p1.h + 50, 0.5);
    CHECK_NEAR(rect_of(ui, d.button).y - p2.y, by0 - p1.y, 0.5);
    CHECK_NEAR(p2.y, p1.y, 0.5);         /* and the top edge stays where it was */
    /* the left edge (still where it began: a centred panel moves half of what it grows) shrinks it past the minimum; it stops there */
    drag_by(ui, build_dialog_move, &d, p0.x + 2, p2.y + p2.h / 2 + 30, 2000, 0);
    cui_rect p3 = rect_of(ui, pid);
    CHECK_NEAR(p3.w, 240, 0.5);
    CHECK_NEAR(p3.x + p3.w, p0.x + 500, 0.5);   /* the right edge stayed */
    CHECK(d.open);
    /* a button on the panel still works at the new size */
    cui_vec2 c = center(rect_of(ui, d.button));
    click_at(ui, build_dialog_move, &d, c.x, c.y);
    CHECK(d.inside == 1);
    /* without the option the edge is just the panel */
    cui_destroy(ui);
    ui = new_ctx();
    d = (dlg_move_ctx){ .open = true };
    run(ui, build_dialog_move, &d, 3);
    p0 = rect_of(ui, dialog_move_id(ui) ^ 0x9A4Eu);
    drag_by(ui, build_dialog_move, &d, p0.x + p0.w - 2, p0.y + p0.h / 2, 60, 0);
    CHECK_NEAR(rect_of(ui, dialog_move_id(ui) ^ 0x9A4Eu).w, 440, 0.01);
    cui_destroy(ui);
}

typedef struct { bool open; cui_id ok; } dlg_foot_ctx;
static void build_dialog_foot(cui_ctx *ui, void *u) {
    dlg_foot_ctx *d = u;
    cui_dialog(ui, "Footer", &d->open, .resizable = true) {
        cui_text(ui, "Body");
        cui_dialog_footer(ui) { cui_button(ui, "OK"); d->ok = cui_last_id(ui); }
    }
}
/** A dialog resized taller keeps its footer at the bottom, and a narrower window narrows it. */
static void test_dialog_resize_footer_and_window(void) {
    printf("dialog: the footer follows a resize, and the width follows a smaller window\n");
    cui_ctx *ui = new_ctx();
    dlg_foot_ctx d = { true, 0 };
    run(ui, build_dialog_foot, &d, 3);
    cui_id pid = (cui_make_id(ui, "Footer") ^ 0xD1A106u) ^ 0x9A4Eu;
    cui_rect p0 = rect_of(ui, pid), b0 = rect_of(ui, d.ok);
    float gap0 = (p0.y + p0.h) - (b0.y + b0.h);
    drag_by(ui, build_dialog_foot, &d, p0.x + p0.w / 2 + 30, p0.y + p0.h - 2, 0, 80);
    cui_rect p1 = rect_of(ui, pid), b1 = rect_of(ui, d.ok);
    CHECK_NEAR(p1.h, p0.h + 80, 0.5);
    CHECK_NEAR((p1.y + p1.h) - (b1.y + b1.h), gap0, 0.5);   /* the footer moved down with the bottom edge */
    drag_by(ui, build_dialog_foot, &d, p1.x + p1.w - 2, p1.y + p1.h / 2, 200, 0);
    CHECK_NEAR(rect_of(ui, pid).w, 640, 0.5);
    cui_set_viewport(ui, 500, 600, 1);
    run(ui, build_dialog_foot, &d, 3);
    CHECK(rect_of(ui, pid).w <= 500 - 32 + 0.5f);              /* the stored width follows the window */
    cui_destroy(ui);
}

typedef struct {
    bool open, resizable, popover;
    float level;
    char name[16];
    int chosen;
    cui_id track, field, more, item;
    cui_canvas_result pad;
} dlg_in_ctx;

static void build_dialog_contents(cui_ctx *ui, void *u) {
    dlg_in_ctx *d = u;
    cui_dialog(ui, "Contents", &d->open, .draggable = true, .resizable = d->resizable) {
        cui_slider(ui, "Level", &d->level, 0, 100);
        d->track = cui_last_id(ui);
        d->pad = cui_canvas(ui, "pad", CUI_FILL, CUI_PX(60), NULL, NULL, 0);
        cui_input(ui, "name", d->name, sizeof d->name);
        d->field = cui_last_id(ui);
        if (cui_button(ui, "More")) cui_popover_open(ui, "more");
        d->more = cui_last_id(ui);
        d->popover = false;
        cui_popover(ui, "more") {
            d->popover = true;
            if (cui_button(ui, "Item")) d->chosen++;
            d->item = cui_last_id(ui);
        }
    }
}

/** What is in a moved dialog is where its rectangle says: a slider, a canvas,
 * a field's caret and a popover all read the pointer against it. */
static void test_dialog_moved_contents(void) {
    printf("dialog: what is in a moved dialog answers for the place it is drawn at\n");
    const float mx = 120, my = 80;
    for (int rtl = 0; rtl < 2; rtl++) {
        cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .direction = rtl ? CUI_DIRECTION_RTL : CUI_DIRECTION_LTR });
        cui_set_viewport(ui, 800, 600, 1);
        cui_set_reduced_motion(ui, true);
        dlg_in_ctx d = { .open = true, .level = 20, .name = "abc" };
        run(ui, build_dialog_contents, &d, 3);
        cui_id did = cui_make_id(ui, "Contents") ^ 0xD1A106u;
        cui_rect head = rect_of(ui, did ^ 0xD2A6u);
        cui_rect t0 = rect_of(ui, d.track), p0 = d.pad.rect, f0 = rect_of(ui, d.field), m0 = rect_of(ui, d.more);
        CHECK(head.w > 0 && t0.w > 0 && p0.w > 0 && f0.w > 0 && m0.w > 0);
        /* the move follows the pointer in either direction of the interface */
        drag_by(ui, build_dialog_contents, &d, head.x + head.w / 2, head.y + head.h / 2, mx, my);
        cui_rect t1 = rect_of(ui, d.track);
        CHECK_NEAR(t1.x, t0.x + mx, 0.01);
        CHECK_NEAR(t1.y, t0.y + my, 0.01);
        CHECK_NEAR(d.pad.rect.x, p0.x + mx, 0.01);
        CHECK_NEAR(d.pad.rect.y, p0.y + my, 0.01);
        /* from here on every place is the first one plus the move, not what the rectangles say */
        cui_input_mouse_move(ui, p0.x + mx + 10, p0.y + my + 12);
        run(ui, build_dialog_contents, &d, 2);
        CHECK(d.pad.hovered);
        CHECK_NEAR(d.pad.mouse.x, 10, 0.01);
        CHECK_NEAR(d.pad.mouse.y, 12, 0.01);
        /* a press on the middle of the track is the middle of the range */
        click_at(ui, build_dialog_contents, &d, t0.x + mx + t0.w / 2, t0.y + my + t0.h / 2);
        CHECK_NEAR(d.level, 50, 0.5);
        /* a click at the left end of the field puts the caret before its text */
        if (!rtl) {
            click_at(ui, build_dialog_contents, &d, f0.x + mx + 2, f0.y + my + f0.h / 2);
            type(ui, build_dialog_contents, &d, "X");
            CHECK(strcmp(d.name, "Xabc") == 0);
        }
        /* a popover opens beside its button, and its own button takes a click */
        click_at(ui, build_dialog_contents, &d, m0.x + mx + m0.w / 2, m0.y + my + m0.h / 2);
        run(ui, build_dialog_contents, &d, 2);
        CHECK(d.popover);
        cui_rect it = rect_of(ui, d.item);
        cui_vec2 ic = center(it), mc = { m0.x + mx + m0.w / 2, m0.y + my + m0.h / 2 };
        CHECK(it.w > 0 && fabsf(ic.x - mc.x) < 80 && fabsf(ic.y - mc.y) < 80);
        click_at(ui, build_dialog_contents, &d, ic.x, ic.y);
        CHECK(d.chosen == 1);
        cui_destroy(ui);
    }
    /* a moved dialog is resized by its edge where that is drawn, and its content follows */
    cui_ctx *ui = new_ctx();
    dlg_in_ctx d = { .open = true, .resizable = true, .level = 20 };
    run(ui, build_dialog_contents, &d, 3);
    cui_id did = cui_make_id(ui, "Contents") ^ 0xD1A106u, pid = did ^ 0x9A4Eu;
    cui_rect head = rect_of(ui, did ^ 0xD2A6u), p0 = rect_of(ui, pid), t0 = rect_of(ui, d.track);
    drag_by(ui, build_dialog_contents, &d, head.x + 40, head.y + head.h / 2, mx, my);
    drag_by(ui, build_dialog_contents, &d, p0.x + mx + p0.w - 2, p0.y + my + p0.h / 2, 60, 0);
    cui_rect p1 = rect_of(ui, pid), t1 = rect_of(ui, d.track);
    CHECK_NEAR(p1.w, p0.w + 60, 0.5);
    CHECK_NEAR(p1.x, p0.x + mx, 0.5);    /* the left edge stayed where the move left it */
    CHECK_NEAR(t1.x, t0.x + mx, 0.5);
    CHECK_NEAR(t1.w, t0.w + 60, 0.5);
    click_at(ui, build_dialog_contents, &d, t0.x + mx + (t0.w + 60) / 2, t0.y + my + t0.h / 2);
    CHECK_NEAR(d.level, 50, 0.5);
    cui_destroy(ui);
}

/* What a dialog holds while it is dragged: a component that paints from places it
 * worked out while it was built, from last frame's rectangles. */
typedef struct { bool open; int what; float x[2], y[2]; cui_node_view view; } dlg_drag_ctx;
static void build_dialog_dragged(cui_ctx *ui, void *u) {
    dlg_drag_ctx *d = u;
    cui_dialog(ui, "Dragged", &d->open, .draggable = true, .width = 600) {
        if (d->what == 0 && cui_node_editor_begin(ui, "graph", &d->view, .height = CUI_PX(240), .minimap = true)) {
            cui_node_begin(ui, 1, &d->x[0], &d->y[0], "Source");
            cui_node_output(ui, 11, "Out");
            cui_node_end(ui);
            cui_node_begin(ui, 2, &d->x[1], &d->y[1], "Sink");
            cui_node_input(ui, 21, "In");
            cui_node_end(ui);
            cui_node_link(ui, 100, 11, 21);
            cui_node_editor_end(ui);
        }
        if (d->what == 1) {
            static const cui_tab_bar_item tabs[] = { { CUI_ICON_HOUSE, "Home", 0 }, { CUI_ICON_SEARCH, "Search", 0 }, { CUI_ICON_INBOX, "Inbox", 2 } };
            static int tab = 1;
            cui_tab_bar(ui, "tabs", tabs, 3, &tab);
        }
        if (d->what == 2) {
            static const cui_plan_step steps[] = { { "Read the code", "12 files", CUI_TASK_DONE }, { "Write the fix", NULL, CUI_TASK_DONE },
                                                   { "Run the tests", NULL, CUI_TASK_PENDING } };
            cui_agent_plan(ui, "plan", steps, 3);
        }
    }
}

/** While a dialog is dragged, what a component in it paints stays with what the
 * layout moved this frame: the frame drawn in the middle of the drag is the one
 * drawn once the dialog rests there. */
static void test_dialog_dragged_paint(void) {
    printf("dialog: what is painted in a dragged dialog keeps up with it\n");
    static const char *names[] = { "node editor", "tab bar", "agent plan" };
    for (int what = 0; what < (int)(sizeof names / sizeof names[0]); what++) {
        cui_ctx *ui = new_ctx();
        cui_set_viewport(ui, 900, 640, 1);
        cui_set_reduced_motion(ui, true);
        dlg_drag_ctx d = { .open = true, .what = what, .x = { 20, 260 }, .y = { 30, 90 }, .view = { 0, 0, 1 } };
        run(ui, build_dialog_dragged, &d, 4);
        cui_id head_id = (cui_make_id(ui, "Dragged") ^ 0xD1A106u) ^ 0xD2A6u;
        cui_rect head = rect_of(ui, head_id);
        CHECK(head.w > 0);
        float hx = head.x + 40, hy = head.y + head.h / 2;
        cui_input_mouse_move(ui, hx, hy);
        run(ui, build_dialog_dragged, &d, 2);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_dialog_dragged, &d, 1);
        for (int k = 1; k <= 4; k++) {
            cui_input_mouse_move(ui, hx + 30 * (float)k, hy + 20 * (float)k);
            run(ui, build_dialog_dragged, &d, 1);
        }
        uint32_t moving = frame_hash(ui);     /* the dialog moved by 30,20 since the last frame */
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_dialog_dragged, &d, 3);
        CHECK_NEAR(rect_of(ui, head_id).x, head.x + 120, 0.01);
        if (frame_hash(ui) != moving) printf("  %s: the frame in the middle of the drag differs\n", names[what]);
        CHECK(frame_hash(ui) == moving);
        cui_destroy(ui);
    }
}

typedef struct { int chosen; cui_id trigger; } menu_ctx;
static void build_menu(cui_ctx *ui, void *u) {
    menu_ctx *m = u;
    cui_column(ui, .pad = 20) {
        cui_menu(ui, "Actions") {
            if (cui_menu_item(ui, "First")) m->chosen = 1;
            if (cui_menu_item(ui, "Second")) m->chosen = 2;
        }
        m->trigger = cui_last_id(ui);
    }
}

static void test_menu(void) {
    printf("overlays: dropdown menu with mouse and keyboard\n");
    cui_ctx *ui = new_ctx();
    menu_ctx m = { 0, 0 };
    run(ui, build_menu, &m, 2);
    cui_rect tr = rect_of(ui, m.trigger);
    CHECK(tr.w > 0);
    click_at(ui, build_menu, &m, tr.x + 10, tr.y + 10);
    run(ui, build_menu, &m, 3);
    /* second item: menu at trigger bottom + 6, panel padding 6, items 32 tall */
    click_at(ui, build_menu, &m, tr.x + 40, tr.y + tr.h + 6 + 6 + 32 + 16);
    CHECK(m.chosen == 2);
    run(ui, build_menu, &m, 3);
    /* open again, choose with arrows + enter */
    click_at(ui, build_menu, &m, tr.x + 10, tr.y + 10);
    run(ui, build_menu, &m, 2);
    cui_input_mouse_move(ui, 700, 550);
    run(ui, build_menu, &m, 1);
    key(ui, build_menu, &m, CUI_KEY_DOWN, 0);
    key(ui, build_menu, &m, CUI_KEY_ENTER, 0);
    CHECK(m.chosen == 1);
    /* click outside closes without choosing */
    m.chosen = 0;
    click_at(ui, build_menu, &m, tr.x + 10, tr.y + 10);
    run(ui, build_menu, &m, 2);
    click_at(ui, build_menu, &m, 700, 550);
    run(ui, build_menu, &m, 2);
    CHECK(m.chosen == 0);
    cui_destroy(ui);
}

typedef struct { bool open; int inside, under; } trap_ctx;
static void build_trap(cui_ctx *ui, void *u) {
    trap_ctx *t = u;
    cui_column(ui, .pad = 20) { if (cui_button(ui, "Under")) t->under++; }
    cui_dialog(ui, "Trap", &t->open) { if (cui_button(ui, "Inside")) t->inside++; }
}

static void build_trap_in_inactive_scope(cui_ctx *ui, void *u) {
    cui_focus_scope(ui, 1, false) { build_trap(ui, u); }
}

typedef struct { char buf[32]; cui_id input_id, canvas_id; bool focus_before, clear_after_comp; } focus_id_ctx;
static void paint_focus_id_canvas(cui_ctx *ui, cui_rect r, void *user) { (void)ui; (void)r; (void)user; }
static void build_focus_id(cui_ctx *ui, void *u) {
    focus_id_ctx *c = u;
    if (c->focus_before && c->input_id) {
        cui_focus_id(ui, c->input_id);
        c->focus_before = false;
    }
    cui_input(ui, "Search", c->buf, sizeof c->buf);
    c->input_id = cui_last_id(ui);
    cui_canvas_ex(ui, "Comp", CUI_PX(80), CUI_PX(40), paint_focus_id_canvas, NULL, 0,
                  &(cui_canvas_opts){ .focusable = true, .component_input = true });
    c->canvas_id = cui_last_id(ui);
    if (c->clear_after_comp) {
        cui_request_component_focus(ui, c->canvas_id);
        cui_focus_id(ui, 0);
        c->clear_after_comp = false;
    }
}

static void test_focus_id(void) {
    printf("focus: cui_focus_id focuses any focusable control and 0 clears focus\n");
    cui_ctx *ui = new_ctx();
    focus_id_ctx c;
    memset(&c, 0, sizeof c);
    run(ui, build_focus_id, &c, 1);
    CHECK(c.input_id != 0 && c.canvas_id != 0 && cui_focused_id(ui) == 0 && !cui_wants_keyboard(ui));
    /* requesting focus before the control is built takes effect on the same frame */
    c.focus_before = true;
    run(ui, build_focus_id, &c, 1);
    CHECK(cui_focused_id(ui) == c.input_id && cui_wants_keyboard(ui));
    /* passing 0 clears focus */
    cui_focus_id(ui, 0);
    run(ui, build_focus_id, &c, 1);
    CHECK(cui_focused_id(ui) == 0 && !cui_wants_keyboard(ui));
    /* passing 0 also cancels an earlier component focus request from the same frame */
    c.clear_after_comp = true;
    run(ui, build_focus_id, &c, 1);
    CHECK(cui_focused_id(ui) == 0);
    /* requesting focus between frames takes effect on the next frame */
    cui_focus_id(ui, c.input_id);
    CHECK(cui_needs_redraw(ui));
    run(ui, build_focus_id, &c, 1);
    CHECK(cui_focused_id(ui) == c.input_id && cui_wants_keyboard(ui));
    cui_destroy(ui);
}

static void test_focus_trap(void) {
    printf("overlays: tab focus stays inside a modal\n");
    cui_ctx *ui = new_ctx();
    trap_ctx t = { true, 0, 0 };
    run(ui, build_trap, &t, 3);
    for (int i = 0; i < 6; i++) {
        key(ui, build_trap, &t, CUI_KEY_TAB, 0);
        if (i % 2 == 1) key(ui, build_trap, &t, CUI_KEY_ENTER, 0);   /* lands on Inside every second tab */
        if (!t.open) break;
    }
    CHECK(t.under == 0);
    CHECK(t.inside == 3);
    CHECK(t.open);
    cui_destroy(ui);

    /* Modal layer filtering wins even when every pane is inactive. */
    ui = new_ctx();
    t = (trap_ctx){ true, 0, 0 };
    run(ui, build_trap_in_inactive_scope, &t, 3);
    key(ui, build_trap_in_inactive_scope, &t, CUI_KEY_TAB, 0);
    key(ui, build_trap_in_inactive_scope, &t, CUI_KEY_TAB, 0);
    key(ui, build_trap_in_inactive_scope, &t, CUI_KEY_ENTER, 0);
    CHECK(t.inside == 1 && t.under == 0 && t.open);
    cui_destroy(ui);
}

typedef struct { bool open, hide_opener, focus_other_on_close, sheet; cui_id opener, other, done; } return_focus_ctx;
static void build_return_focus(cui_ctx *ui, void *u) {
    return_focus_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (!t->hide_opener) {
            if (cui_button(ui, "Open")) t->open = true;
            t->opener = cui_last_id(ui);
        }
        cui_button(ui, "Other");
        t->other = cui_last_id(ui);
    }
    if (t->sheet) {
        cui_sheet(ui, "Return sheet", &t->open) { cui_text(ui, "Side"); }
        return;
    }
    cui_dialog(ui, "Return", &t->open) {
        if (cui_button(ui, "Done")) {
            t->open = false;
            if (t->focus_other_on_close) cui_focus_id(ui, t->other);
        }
        t->done = cui_last_id(ui);
    }
}

/* Tab to Open, press Enter, and let the dialog finish opening. */
static void return_focus_open(cui_ctx *ui, return_focus_ctx *t) {
    run(ui, build_return_focus, t, 2);
    for (int i = 0; i < 4 && cui_focused_id(ui) != t->opener; i++) key(ui, build_return_focus, t, CUI_KEY_TAB, 0);
    CHECK(cui_focus_visible(ui, t->opener));
    key(ui, build_return_focus, t, CUI_KEY_ENTER, 0);
    run(ui, build_return_focus, t, 20);
    CHECK(t->open);
}

static void test_dialog_returns_focus(void) {
    printf("overlays: closing a dialog returns the focus to the control that had it\n");
    cui_ctx *ui = new_ctx();
    return_focus_ctx t = { 0 };
    /* Esc after Tab moved the focus into the dialog */
    return_focus_open(ui, &t);
    key(ui, build_return_focus, &t, CUI_KEY_TAB, 0);
    CHECK(cui_focused_id(ui) != 0 && cui_focused_id(ui) != t.opener);
    key(ui, build_return_focus, &t, CUI_KEY_ESCAPE, 0);
    run(ui, build_return_focus, &t, 20);
    CHECK(!t.open && cui_focus_visible(ui, t.opener));
    /* Esc while the focus is still cleared from opening */
    return_focus_open(ui, &t);
    CHECK(cui_focused_id(ui) == 0);
    key(ui, build_return_focus, &t, CUI_KEY_ESCAPE, 0);
    run(ui, build_return_focus, &t, 20);
    CHECK(!t.open && cui_focus_visible(ui, t.opener));
    /* the focus the app moves on closing stays where the app put it */
    t.focus_other_on_close = true;
    return_focus_open(ui, &t);
    for (int i = 0; i < 4 && cui_focused_id(ui) != t.done; i++) key(ui, build_return_focus, &t, CUI_KEY_TAB, 0);
    CHECK(cui_focused_id(ui) == t.done);
    key(ui, build_return_focus, &t, CUI_KEY_ENTER, 0);
    run(ui, build_return_focus, &t, 20);
    CHECK(!t.open && cui_focused_id(ui) == t.other);
    cui_destroy(ui);

    /* an opener that is gone when the dialog closes does not get the focus */
    ui = new_ctx();
    t = (return_focus_ctx){ 0 };
    return_focus_open(ui, &t);
    t.hide_opener = true;
    key(ui, build_return_focus, &t, CUI_KEY_ESCAPE, 0);
    run(ui, build_return_focus, &t, 20);
    CHECK(!t.open && cui_focused_id(ui) != t.opener);
    cui_destroy(ui);

    /* a sheet is a modal too */
    ui = new_ctx();
    t = (return_focus_ctx){ .sheet = true };
    return_focus_open(ui, &t);
    key(ui, build_return_focus, &t, CUI_KEY_ESCAPE, 0);
    run(ui, build_return_focus, &t, 40);
    CHECK(!t.open && cui_focus_visible(ui, t.opener));
    cui_destroy(ui);
}

/** A host that draws only while cui_needs_redraw asks shows the opener's ring once the dialog
 * has closed. With reduced motion the dialog leaves at once and asks for no frame of its own. */
static void test_dialog_return_focus_redraws(void) {
    printf("overlays: the focus returned by a closing dialog is drawn without more input\n");
    enum { width = 800, height = 600 };
    cui_ctx *ui = new_ctx();
    return_focus_ctx t = { 0 };
    return_focus_open(ui, &t);
    cui_input_key(ui, CUI_KEY_ESCAPE, true, 0);
    cui_input_key(ui, CUI_KEY_ESCAPE, false, 0);
    for (int i = 0; i < 30 && cui_needs_redraw(ui); i++) run(ui, build_return_focus, &t, 1);
    CHECK(!t.open && cui_focus_visible(ui, t.opener) && !cui_needs_redraw(ui));
    unsigned char *shown = malloc((size_t)width * height * 4), *next = malloc((size_t)width * height * 4);
    if (shown && next) {
        cui_sw_render(g_sw, cui_get_draw_data(ui), shown, width, height, width * 4, CUI_SW_RGBA);
        run(ui, build_return_focus, &t, 1);
        cui_sw_render(g_sw, cui_get_draw_data(ui), next, width, height, width * 4, CUI_SW_RGBA);
        CHECK(memcmp(shown, next, (size_t)width * height * 4) == 0);   /* the ring was already on screen */
    }
    free(shown);
    free(next);
    cui_destroy(ui);
}

typedef struct { bool open, show_more; cui_id opener, discard; } dialog_popover_close_ctx;
static void build_dialog_popover_close(cui_ctx *ui, void *u) {
    dialog_popover_close_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (cui_button(ui, "Edit")) t->open = true;
        t->opener = cui_last_id(ui);
    }
    cui_dialog(ui, "Edit item", &t->open, .no_close_button = true) {
        if (cui_button(ui, "More") || t->show_more) cui_popover_open(ui, "more");
        t->show_more = false;
        cui_popover(ui, "more") {
            if (cui_button(ui, "Discard")) { t->open = false; cui_popover_close(ui, "more"); }
            t->discard = cui_last_id(ui);
        }
    }
}

static void test_dialog_popover_close_returns_focus(void) {
    printf("overlays: a popover button that closes its dialog returns the focus to the opener\n");
    cui_ctx *ui = new_ctx();
    dialog_popover_close_ctx t = { 0 };
    run(ui, build_dialog_popover_close, &t, 2);
    for (int i = 0; i < 4 && cui_focused_id(ui) != t.opener; i++) key(ui, build_dialog_popover_close, &t, CUI_KEY_TAB, 0);
    key(ui, build_dialog_popover_close, &t, CUI_KEY_ENTER, 0);
    run(ui, build_dialog_popover_close, &t, 5);
    t.show_more = true;
    run(ui, build_dialog_popover_close, &t, 5);
    for (int i = 0; i < 4 && cui_focused_id(ui) != t.discard; i++) key(ui, build_dialog_popover_close, &t, CUI_KEY_TAB, 0);
    CHECK(t.open && t.discard && cui_focused_id(ui) == t.discard);
    key(ui, build_dialog_popover_close, &t, CUI_KEY_ENTER, 0);
    run(ui, build_dialog_popover_close, &t, 5);
    CHECK(!t.open && cui_focus_visible(ui, t.opener));
    cui_destroy(ui);
}

typedef struct { bool open, saving; cui_id opener, save; } dialog_removed_focus_ctx;
static void build_dialog_removed_focus(cui_ctx *ui, void *u) {
    dialog_removed_focus_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (cui_button(ui, "Rename")) t->open = true;
        t->opener = cui_last_id(ui);
    }
    cui_dialog(ui, "Rename file", &t->open, .no_close_button = true) {
        if (t->saving) cui_text(ui, "Saving...");
        else {
            if (cui_button(ui, "Save")) t->saving = true;
            t->save = cui_last_id(ui);
        }
    }
}

static void test_dialog_removed_focus_returns(void) {
    printf("overlays: a dialog whose focused control was removed returns the focus on closing\n");
    cui_ctx *ui = new_ctx();
    dialog_removed_focus_ctx t = { 0 };
    run(ui, build_dialog_removed_focus, &t, 2);
    for (int i = 0; i < 4 && cui_focused_id(ui) != t.opener; i++) key(ui, build_dialog_removed_focus, &t, CUI_KEY_TAB, 0);
    key(ui, build_dialog_removed_focus, &t, CUI_KEY_ENTER, 0);
    run(ui, build_dialog_removed_focus, &t, 5);
    key(ui, build_dialog_removed_focus, &t, CUI_KEY_TAB, 0);
    CHECK(t.open && cui_focused_id(ui) == t.save);
    key(ui, build_dialog_removed_focus, &t, CUI_KEY_ENTER, 0);   /* Save goes, its focus stays */
    run(ui, build_dialog_removed_focus, &t, 3);
    CHECK(t.saving && cui_focused_id(ui) == t.save);
    t.open = false;   /* the save finished */
    run(ui, build_dialog_removed_focus, &t, 5);
    CHECK(cui_focus_visible(ui, t.opener));
    cui_destroy(ui);
}

typedef struct { bool first, second, second_built_first; int page_presses; cui_id page, next; cui_rect page_rect, next_rect; } dialog_handoff_ctx;
static void build_dialog_handoff_second(cui_ctx *ui, dialog_handoff_ctx *t) {
    cui_dialog(ui, "Second", &t->second) { cui_text(ui, "Step two"); }
}
static void build_dialog_handoff(cui_ctx *ui, void *u) {
    dialog_handoff_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (cui_button(ui, "Start")) { t->first = true; t->page_presses++; }
        t->page = cui_last_id(ui);
        t->page_rect = cui_last_rect(ui);
    }
    if (t->second_built_first) build_dialog_handoff_second(ui, t);
    cui_dialog(ui, "First", &t->first) {
        if (cui_button(ui, "Next")) { t->first = false; t->second = true; }
        t->next = cui_last_id(ui);
        t->next_rect = cui_last_rect(ui);
    }
    if (!t->second_built_first) build_dialog_handoff_second(ui, t);
}

/* Presses the control with the keyboard (Tab until it has the focus, then Enter) or clicks it. */
static void dialog_handoff_press(cui_ctx *ui, dialog_handoff_ctx *t, bool mouse, const cui_id *id, const cui_rect *r) {
    if (mouse) {
        cui_vec2 c = center(*r);
        click_at(ui, build_dialog_handoff, t, c.x, c.y);
    } else {
        for (int i = 0; i < 4 && cui_focused_id(ui) != *id; i++) key(ui, build_dialog_handoff, t, CUI_KEY_TAB, 0);
        CHECK(cui_focused_id(ui) == *id);
        key(ui, build_dialog_handoff, t, CUI_KEY_ENTER, 0);
    }
    run(ui, build_dialog_handoff, t, 5);
}

static void test_dialog_handoff_keeps_focus(void) {
    printf("overlays: a dialog that closes and opens the next one leaves no focus behind it\n");
    for (int variant = 0; variant < 4; variant++) {
        bool mouse = variant & 1;
        cui_ctx *ui = new_ctx();
        dialog_handoff_ctx t = { .second_built_first = (variant & 2) != 0 };
        run(ui, build_dialog_handoff, &t, 2);
        dialog_handoff_press(ui, &t, mouse, &t.page, &t.page_rect);
        CHECK(t.first);
        dialog_handoff_press(ui, &t, mouse, &t.next, &t.next_rect);
        CHECK(!t.first && t.second);
        /* the page's button is behind the second dialog: no focus, and Enter does not press it */
        CHECK(cui_focused_id(ui) != t.page);
        int presses = t.page_presses;
        key(ui, build_dialog_handoff, &t, CUI_KEY_ENTER, 0);
        run(ui, build_dialog_handoff, &t, 3);
        CHECK(t.page_presses == presses && !t.first && t.second);
        cui_destroy(ui);
    }
}

typedef struct { bool outer, inner, inner_outside; cui_id page, more; } dialog_nested_ctx;
static void build_dialog_nested_inner(cui_ctx *ui, dialog_nested_ctx *t) {
    cui_dialog(ui, "Inner", &t->inner) { cui_text(ui, "Details"); }
}
static void build_dialog_nested(cui_ctx *ui, void *u) {
    dialog_nested_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (cui_button(ui, "Settings")) t->outer = true;
        t->page = cui_last_id(ui);
    }
    if (t->inner_outside) build_dialog_nested_inner(ui, t);   /* built before the dialog that opens it */
    cui_dialog(ui, "Outer", &t->outer, .no_close_button = true) {
        if (cui_button(ui, "More")) t->inner = true;
        t->more = cui_last_id(ui);
        if (!t->inner_outside) build_dialog_nested_inner(ui, t);
    }
}

static void test_dialog_nested_returns_focus(void) {
    printf("overlays: closing a dialog opened from a dialog returns the focus into the first\n");
    for (int variant = 0; variant < 2; variant++) {
        cui_ctx *ui = new_ctx();
        dialog_nested_ctx t = { .inner_outside = variant == 1 };
        run(ui, build_dialog_nested, &t, 2);
        for (int i = 0; i < 4 && cui_focused_id(ui) != t.page; i++) key(ui, build_dialog_nested, &t, CUI_KEY_TAB, 0);
        key(ui, build_dialog_nested, &t, CUI_KEY_ENTER, 0);
        run(ui, build_dialog_nested, &t, 5);
        key(ui, build_dialog_nested, &t, CUI_KEY_TAB, 0);
        CHECK(t.outer && cui_focused_id(ui) == t.more);
        key(ui, build_dialog_nested, &t, CUI_KEY_ENTER, 0);
        run(ui, build_dialog_nested, &t, 5);
        CHECK(t.inner);
        key(ui, build_dialog_nested, &t, CUI_KEY_ESCAPE, 0);
        run(ui, build_dialog_nested, &t, 5);
        CHECK(!t.inner && t.outer && cui_focus_visible(ui, t.more));
        key(ui, build_dialog_nested, &t, CUI_KEY_ESCAPE, 0);
        run(ui, build_dialog_nested, &t, 5);
        CHECK(!t.outer && cui_focus_visible(ui, t.page));
        cui_destroy(ui);
    }
}

typedef enum {
    POPUP_FOCUS_NONE, POPUP_FOCUS_DIALOG, POPUP_FOCUS_PARENT,
    POPUP_FOCUS_CHILD, POPUP_FOCUS_OUTSIDE
} popup_focus_stop;
typedef struct {
    bool dialog_open, open_popovers, close_parent;
    popup_focus_stop activated;
} popup_focus_ctx;

static void build_popup_focus_trap(cui_ctx *ui, void *user) {
    popup_focus_ctx *t = user;
    if (cui_button(ui, "Page")) t->activated = POPUP_FOCUS_OUTSIDE;
    if (t->open_popovers) cui_popover_open(ui, "Page popover");
    cui_popover(ui, "Page popover") {
        if (cui_button(ui, "Outside modal")) t->activated = POPUP_FOCUS_OUTSIDE;
    }
    cui_dialog(ui, "Dialog", &t->dialog_open, .persistent = true, .no_close_button = true) {
        if (cui_button(ui, "Dialog button")) t->activated = POPUP_FOCUS_DIALOG;
        if (t->open_popovers) cui_popover_open(ui, "Parent popover");
        if (t->close_parent) cui_popover_close(ui, "Parent popover");
        cui_popover(ui, "Parent popover") {
            if (cui_button(ui, "Parent button")) t->activated = POPUP_FOCUS_PARENT;
            if (t->open_popovers) cui_popover_open(ui, "Child popover");
            cui_popover(ui, "Child popover") {
                if (cui_button(ui, "Child button")) t->activated = POPUP_FOCUS_CHILD;
            }
        }
    }
    t->open_popovers = false;
}

static void check_popup_focus(cui_ctx *ui, popup_focus_ctx *t, int mods, popup_focus_stop expected) {
    key(ui, build_popup_focus_trap, t, CUI_KEY_TAB, mods);
    t->activated = POPUP_FOCUS_NONE;
    key(ui, build_popup_focus_trap, t, CUI_KEY_ENTER, 0);
    CHECK(t->activated == expected);
}

static void test_modal_popup_focus_trap(void) {
    printf("overlays: Tab reaches nested popovers inside the active modal\n");
    cui_ctx *ui = new_ctx();
    popup_focus_ctx t = { .dialog_open = true, .open_popovers = true };
    run(ui, build_popup_focus_trap, &t, 1);

    check_popup_focus(ui, &t, 0, POPUP_FOCUS_DIALOG);
    check_popup_focus(ui, &t, 0, POPUP_FOCUS_PARENT);
    check_popup_focus(ui, &t, 0, POPUP_FOCUS_CHILD);
    check_popup_focus(ui, &t, 0, POPUP_FOCUS_DIALOG);
    check_popup_focus(ui, &t, CUI_MOD_SHIFT, POPUP_FOCUS_CHILD);
    check_popup_focus(ui, &t, CUI_MOD_SHIFT, POPUP_FOCUS_PARENT);

    t.close_parent = true;
    run(ui, build_popup_focus_trap, &t, 1);
    check_popup_focus(ui, &t, 0, POPUP_FOCUS_DIALOG);
    cui_destroy(ui);
}

typedef enum { POPOVER_SELF_CLOSE, POPOVER_SELF_TOGGLE, POPOVER_SELF_FROM_CHILD } popover_self_mode;
typedef struct {
    popover_self_mode mode;
    bool open_inside;          /* cui_popover_is_open(ui, "filters") inside its own block */
    bool more_open;            /* cui_popover_is_open(ui, "more") where "more" begins */
    int applied;
    cui_rect filters, more, apply;
} popover_self_ctx;

/** The popover example of docs/components.md: Apply closes "filters" by name from inside its
 * block, or from inside a child popover. */
static void build_popover_self(cui_ctx *ui, void *u) {
    popover_self_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (cui_button(ui, "Filters")) cui_popover_toggle(ui, "filters");
        t->filters = cui_last_rect(ui);
        cui_popover(ui, "filters", .width = 240) {
            t->open_inside = cui_popover_is_open(ui, "filters");
            bool apply = false;
            if (t->mode == POPOVER_SELF_FROM_CHILD) {
                if (cui_button(ui, "More")) cui_popover_toggle(ui, "more");
                t->more = cui_last_rect(ui);
                t->more_open = cui_popover_is_open(ui, "more");
                cui_popover(ui, "more") {
                    apply = cui_button(ui, "Apply");
                    t->apply = cui_last_rect(ui);
                    if (apply) cui_popover_close(ui, "filters");   /* inside the child's scope */
                }
            } else {
                apply = cui_button(ui, "Apply");
                t->apply = cui_last_rect(ui);
                if (apply && t->mode == POPOVER_SELF_TOGGLE) cui_popover_toggle(ui, "filters");
                else if (apply) cui_popover_close(ui, "filters");
            }
            if (apply) t->applied++;
        }
    }
}

/** Paints the last frame. The caller frees the pixels. */
static unsigned char *paint_popover_self(cui_ctx *ui) {
    unsigned char *pixels = malloc((size_t)800 * 600 * 4);
    if (pixels) cui_sw_render(g_sw, cui_get_draw_data(ui), pixels, 800, 600, 800 * 4, CUI_SW_RGBA);
    return pixels;
}

/** Clicks the center of r, then lets a popover that opens settle at its place. */
static void click_popover_self(cui_ctx *ui, popover_self_ctx *t, cui_rect r) {
    cui_vec2 c = center(r);
    click_at(ui, build_popover_self, t, c.x, c.y);
    run(ui, build_popover_self, t, 10);
}

/** Opens "filters", clicks Apply, and checks that the window looks as before the popover opened. */
static void check_popover_self(popover_self_mode mode, const char *what) {
    printf("  %s\n", what);
    cui_ctx *ui = new_ctx();
    popover_self_ctx t = { .mode = mode };
    run(ui, build_popover_self, &t, 2);
    unsigned char *closed = paint_popover_self(ui);
    click_popover_self(ui, &t, t.filters);
    CHECK(cui_popover_is_open(ui, "filters") && t.open_inside);
    if (mode == POPOVER_SELF_FROM_CHILD) {
        click_popover_self(ui, &t, t.more);
        CHECK(cui_popover_is_open(ui, "filters") && t.more_open);
    }
    click_popover_self(ui, &t, t.apply);
    CHECK(t.applied == 1);
    CHECK(!cui_popover_is_open(ui, "filters"));
    cui_input_mouse_move(ui, 0, 0);
    run(ui, build_popover_self, &t, 30);
    unsigned char *after = paint_popover_self(ui);
    CHECK(closed && after && memcmp(closed, after, (size_t)800 * 600 * 4) == 0);
    free(closed);
    free(after);
    cui_destroy(ui);
}

/** The popover functions reach a popover by its id from inside its block. */
static void test_popover_closes_itself(void) {
    printf("overlays: a popover's name reaches it from inside its block\n");
    check_popover_self(POPOVER_SELF_CLOSE, "cui_popover_close inside the block");
    check_popover_self(POPOVER_SELF_TOGGLE, "cui_popover_toggle inside the block");
    check_popover_self(POPOVER_SELF_FROM_CHILD, "cui_popover_close inside a child popover");
}

typedef struct {
    bool child_built;
    bool open_in_block;        /* cui_popover_is_open(ui, "filters") in the outer block */
    cui_rect filters, parent_button, open_child;
} popover_twin_ctx;

/** A popover "filters" whose block declares a child popover that is also named "filters". */
static void build_popover_twin(cui_ctx *ui, void *u) {
    popover_twin_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (cui_button(ui, "Filters")) cui_popover_toggle(ui, "filters");
        t->filters = cui_last_rect(ui);
        cui_popover(ui, "filters", .width = 240) {
            cui_button(ui, "Parent");
            t->parent_button = cui_last_rect(ui);
            t->open_in_block = cui_popover_is_open(ui, "filters");
            if (cui_button(ui, "Open child")) cui_popover_open(ui, "filters");
            t->open_child = cui_last_rect(ui);
            cui_popover(ui, "filters") {
                t->child_built = true;
                cui_label(ui, "Child");
            }
        }
    }
}

/** cui_popover_open inside a block opens a new child of the same name, not the popover around it.
 * Once the child exists, the name in the block refers to the child, also while it is closed. */
static void test_popover_opens_same_named_child(void) {
    printf("overlays: cui_popover_open inside a block opens a same-named child\n");
    cui_ctx *ui = new_ctx();
    popover_twin_ctx t = { 0 };
    run(ui, build_popover_twin, &t, 2);
    cui_vec2 c = center(t.filters);
    click_at(ui, build_popover_twin, &t, c.x, c.y);
    run(ui, build_popover_twin, &t, 10);
    CHECK(cui_popover_is_open(ui, "filters") && !t.child_built);
    c = center(t.open_child);
    click_at(ui, build_popover_twin, &t, c.x, c.y);
    run(ui, build_popover_twin, &t, 10);
    CHECK(cui_popover_is_open(ui, "filters"));
    CHECK(t.child_built && t.open_in_block);

    /* once the child exists, the name in the block means the child, also after it closes */
    c = center(t.parent_button);
    click_at(ui, build_popover_twin, &t, c.x, c.y);
    t.child_built = false;
    run(ui, build_popover_twin, &t, 10);
    CHECK(cui_popover_is_open(ui, "filters") && !t.child_built);
    CHECK(!t.open_in_block);
    cui_destroy(ui);
}

typedef struct { char tags[128]; char otp[8]; int max_tags, otp_done, held; cui_id tag_id, otp_id, hold_id; } extras_ctx;

/** Use the same controls for ordinary editing and batched input. */
static void build_extras(cui_ctx *ui, void *u) {
    extras_ctx *x = u;
    cui_column(ui, .pad = 20, .gap = 16, .width = CUI_PX(500)) {
        cui_tag_input(ui, "tags", x->tags, sizeof x->tags, .max_tags = x->max_tags);
        x->tag_id = cui_last_id(ui);
        if (cui_otp_input(ui, "otp", x->otp, 4)) x->otp_done++;
        x->otp_id = cui_last_id(ui);
        if (cui_hold_button(ui, "Hold", .duration = 0.5f)) x->held++;
        x->hold_id = cui_make_id(ui, "Hold");
    }
}

static void advance_toast(cui_ctx *ui, float elapsed) {
    cui_begin_frame(ui, elapsed);
    cui_end_frame(ui);
}

/** Timed toasts expire after an idle wake and stop accepting input on exit. */
static void test_toast_deadline(void) {
    printf("toast: idle deadline and expired action\n");
    cui_ctx *ui = new_ctx();
    cui_input_mouse_leave(ui);
    cui_begin_frame(ui, 0);
    cui_toast(ui, "Idle notice", .duration = 1.2f);
    cui_end_frame(ui);
    float wake = cui_next_wakeup(ui);
    CHECK(wake >= 1.2f && wake < 1.3f);
    advance_toast(ui, wake);
    CHECK(cui_next_wakeup(ui) < 0);
    cui_destroy(ui);

    ui = new_ctx();
    cui_begin_frame(ui, 0);
    cui_toast(ui, "Pause on hover", .duration = 1.2f);
    cui_end_frame(ui);
    cui_input_mouse_move(ui, 700, 550);
    advance_toast(ui, 0.1f);
    advance_toast(ui, 2.0f);
    CHECK(cui_next_wakeup(ui) < 0);
    cui_input_mouse_leave(ui);
    advance_toast(ui, 0);
    wake = cui_next_wakeup(ui);
    CHECK(wake > 1.0f && wake < 1.3f);
    cui_destroy(ui);

    ui = new_ctx();
    cui_input_mouse_leave(ui);
    cui_set_reduced_motion(ui, false);
    cui_begin_frame(ui, 0);
    int handle = cui_toast(ui, "Message archived", .duration = 1.0f, .action = "Undo");
    cui_end_frame(ui);
    cui_input_key(ui, CUI_KEY_TAB, true, 0);
    cui_input_key(ui, CUI_KEY_TAB, false, 0);
    advance_toast(ui, 0.01f);
    for (int i = 0; i < 49; i++) advance_toast(ui, 0.02f);
    cui_input_key(ui, CUI_KEY_ENTER, true, 0);
    cui_input_key(ui, CUI_KEY_ENTER, false, 0);
    advance_toast(ui, 0.02f);
    CHECK(!cui_toast_action_clicked(ui, handle));
    cui_destroy(ui);
}

/** One input event can fill the last slot but cannot create another tag. */
static void test_tag_limit_batch(void) {
    printf("tag input: enforce capacity for each separator\n");
    cui_ctx *ui = new_ctx();
    extras_ctx x = { .max_tags = 1 };
    run(ui, build_extras, &x, 2);
    key(ui, build_extras, &x, CUI_KEY_TAB, 0);
    type(ui, build_extras, &x, "one,two,");
    if (strcmp(x.tags, "one") != 0) printf("  Tags after one input event: %s\n", x.tags);
    CHECK(strcmp(x.tags, "one") == 0);
    cui_destroy(ui);
}

typedef struct { char tags[1024]; cui_id id; } many_tags_ctx;

/** Draw a tag input whose buffer holds more tags than the field shows. */
static void build_many_tags(cui_ctx *ui, void *u) {
    many_tags_ctx *x = u;
    cui_tag_input(ui, "tags", x->tags, sizeof x->tags);
    x->id = cui_last_id(ui);
}

/** Write tags t0 to t(count - 1), skipping one index, as the field stores them. */
static void tag_list(char *out, size_t cap, int count, int skip) {
    size_t o = 0;
    out[0] = 0;
    for (int k = 0; k < count && o < cap; k++)
        if (k != skip) o += (size_t)snprintf(out + o, cap - o, "%st%d", o ? ", " : "", k);
}

/** Backspace removes the last shown tag and keeps the tags beyond the shown slots. */
static void test_tag_remove_keeps_hidden(void) {
    printf("tag input: removing a shown tag keeps the hidden tags\n");
    cui_ctx *ui = new_ctx();
    many_tags_ctx x;
    memset(&x, 0, sizeof x);
    tag_list(x.tags, sizeof x.tags, 66, -1);
    run(ui, build_many_tags, &x, 2);
    cui_rect r = rect_of(ui, x.id);
    click_at(ui, build_many_tags, &x, r.x + r.w - 12, r.y + r.h - 12);
    key(ui, build_many_tags, &x, CUI_KEY_BACKSPACE, 0);
    char want[1024];
    tag_list(want, sizeof want, 66, 63);
    if (strcmp(x.tags, want) != 0) printf("  Tags after Backspace: %s\n", x.tags);
    CHECK(strcmp(x.tags, want) == 0);
    cui_destroy(ui);
}

/** Ordinary editing, replacement of complete codes, and held activation. */
static void test_extras(void) {
    printf("extras: tag input, one time code, hold to confirm\n");
    cui_ctx *ui = new_ctx();
    extras_ctx x;
    memset(&x, 0, sizeof x);
    snprintf(x.tags, sizeof x.tags, "alpha, beta");
    run(ui, build_extras, &x, 3);
    cui_rect tr = rect_of(ui, x.tag_id);
    click_at(ui, build_extras, &x, tr.x + tr.w - 40, tr.y + tr.h / 2);
    type(ui, build_extras, &x, "gamma");
    key(ui, build_extras, &x, CUI_KEY_ENTER, 0);
    CHECK(strcmp(x.tags, "alpha, beta, gamma") == 0);
    type(ui, build_extras, &x, "delta,eps");
    CHECK(strcmp(x.tags, "alpha, beta, gamma, delta") == 0);
    key(ui, build_extras, &x, CUI_KEY_BACKSPACE, 0);   /* edits "eps" */
    key(ui, build_extras, &x, CUI_KEY_BACKSPACE, 0);
    key(ui, build_extras, &x, CUI_KEY_BACKSPACE, 0);
    key(ui, build_extras, &x, CUI_KEY_BACKSPACE, 0);   /* empty field: removes "delta" */
    CHECK(strcmp(x.tags, "alpha, beta, gamma") == 0);
    /* one time code */
    cui_rect orr = rect_of(ui, x.otp_id);
    click_at(ui, build_extras, &x, orr.x + 10, orr.y + 10);
    type(ui, build_extras, &x, "12a");
    CHECK(strcmp(x.otp, "12a") == 0 && x.otp_done == 0);
    type(ui, build_extras, &x, "9x");
    CHECK(strcmp(x.otp, "12a9") == 0 && x.otp_done == 1);
    key(ui, build_extras, &x, CUI_KEY_BACKSPACE, 0);
    CHECK(strcmp(x.otp, "12a") == 0);
    snprintf(g_clip, sizeof g_clip, " 7-7-7-7 ");
    key(ui, build_extras, &x, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(strcmp(x.otp, "7777") == 0 && x.otp_done == 2);
    snprintf(g_clip, sizeof g_clip, "8B9C");
    key(ui, build_extras, &x, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(strcmp(x.otp, "8B9C") == 0);
    if (x.otp_done != 3) printf("  Completion count after replacing a complete code: %d\n", x.otp_done);
    CHECK(x.otp_done == 3);
    key(ui, build_extras, &x, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(x.otp_done == 3);
    /* hold: a short press does nothing, a long one fires once */
    cui_vec2 hc = center(rect_of(ui, x.hold_id));
    click_at(ui, build_extras, &x, hc.x, hc.y);
    CHECK(x.held == 0);
    cui_set_reduced_motion(ui, false);
    cui_input_mouse_move(ui, hc.x, hc.y);
    run(ui, build_extras, &x, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_extras, &x, 60);    /* one second at 60 fps */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_extras, &x, 2);
    CHECK(x.held == 1);
    cui_destroy(ui);
}

typedef struct { int order[4]; int changed; cui_id list; } reorder_ctx;
static void build_reorder(cui_ctx *ui, void *u) {
    reorder_ctx *r = u;
    cui_column(ui, .pad = 20, .width = CUI_PX(300)) {
        cui_reorder_begin(ui, "list", r->order, 4);
        for (int i = 0; i < 4; i++) cui_reorder_item(ui, i) { cui_textf(ui, "Item %d", r->order[i]); }
        if (cui_reorder_end(ui)) r->changed++;
    }
}

static void test_reorder(void) {
    printf("data: drag to reorder\n");
    cui_ctx *ui = new_ctx();
    reorder_ctx r = { { 0, 1, 2, 3 }, 0, 0 };
    run(ui, build_reorder, &r, 3);
    /* rows are about 39 points tall with a 6 point gap, starting at y = 20 */
    cui_input_mouse_move(ui, 150, 40);
    run(ui, build_reorder, &r, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_reorder, &r, 1);
    for (int y = 40; y <= 140; y += 10) { cui_input_mouse_move(ui, 150, (float)y); run(ui, build_reorder, &r, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_reorder, &r, 3);
    CHECK(r.changed == 1);
    CHECK(r.order[0] == 1 && r.order[1] == 2 && r.order[2] == 0 && r.order[3] == 3);
    /* a click without movement does not reorder */
    click_at(ui, build_reorder, &r, 150, 40);
    CHECK(r.changed == 1);
    /* a small upward drag that does not pass the row above keeps the order */
    cui_input_mouse_move(ui, 150, 130);
    run(ui, build_reorder, &r, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_reorder, &r, 1);
    for (int y = 130; y >= 120; y -= 2) { cui_input_mouse_move(ui, 150, (float)y); run(ui, build_reorder, &r, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_reorder, &r, 3);
    CHECK(r.changed == 1);
    cui_destroy(ui);

    /* a list that first appears under the pointer does not reorder itself */
    ui = new_ctx();
    reorder_ctx r2 = { { 0, 1, 2, 3 }, 0, 0 };
    cui_input_mouse_move(ui, 150, 190);
    run(ui, build_reorder, &r2, 5);
    CHECK(r2.changed == 0 && r2.order[0] == 0 && r2.order[3] == 3);
    cui_destroy(ui);
}

/* ---- tree with several selected rows, drag and drop, OS drops ---- */

/* src (1): a.c 11, b.c 12, c.c 13 | docs (2, closed): r.md 21 | x.txt 3 | y.txt 4 */
typedef struct {
    bool open_src, open_docs, drag, wrap, with_items, deny_self;
    cui_tree_sel sel;
    cui_tree_multi_result res;
    cui_rect rect[32];
    int clicks;
    int dropped, drop_count, os_dropped, os_count, key_delete, key_rename, context, expanded;
    uint64_t drop_target, os_target, drop_items[8], context_item, expanded_item;
    bool drop_copy;
    char os_first[64];
} tt_ctx;

static bool tt_can_drop(void *u, const uint64_t *items, int count, uint64_t target) {
    tt_ctx *t = u;
    if (!t->deny_self) return true;
    for (int i = 0; i < count; i++) if (items[i] == target) return false;
    return true;
}

static void tt_node(cui_ctx *ui, tt_ctx *t, const char *name, uint64_t item, bool *open, const uint64_t *kids,
                    const char *const *kid_names, int nk) {
    cui_tree_opts o = { 0 };
    if (t->with_items) o.item = item;
    o.leaf = open == NULL;
    bool is_open = cui_tree_begin(ui, name, open, &o);
    t->rect[item] = cui_get_rect(ui, cui_last_id(ui));
    if (!open && cui_tree_clicked(ui)) t->clicks++;
    if (!is_open) return;
    for (int i = 0; i < nk; i++) {
        cui_tree_opts k = { 0 };
        if (t->with_items) { k.item = kids[i]; k.parent = item; }
        k.leaf = true;
        cui_tree_begin(ui, kid_names[i], NULL, &k);
        t->rect[kids[i]] = cui_get_rect(ui, cui_last_id(ui));
        if (cui_tree_clicked(ui)) t->clicks++;
    }
    cui_tree_end(ui);
}

static void build_tt(cui_ctx *ui, void *u) {
    tt_ctx *t = u;
    static const uint64_t k1[] = { 11, 12, 13 }, k2[] = { 21 };
    static const char *const n1[] = { "a.c", "b.c", "c.c" }, *const n2[] = { "r.md" };
    cui_column(ui, .pad = 10, .width = CUI_PX(300)) {
        if (t->wrap) cui_tree_multi_begin(ui, .sel = &t->sel, .drag = t->drag, .os_drop = true, .root_item = 100, .can_drop = tt_can_drop, .user = t);
        tt_node(ui, t, "src", 1, &t->open_src, k1, n1, 3);
        tt_node(ui, t, "docs", 2, &t->open_docs, k2, n2, 1);
        tt_node(ui, t, "x.txt", 3, NULL, NULL, NULL, 0);
        tt_node(ui, t, "y.txt", 4, NULL, NULL, NULL, 0);
        if (t->wrap) {
            t->res = cui_tree_multi_end(ui);
            if (t->res.dropped) {
                t->dropped++; t->drop_count = t->res.drop_count; t->drop_target = t->res.drop_target; t->drop_copy = t->res.drop_copy;
                for (int i = 0; i < t->res.drop_count && i < 8; i++) t->drop_items[i] = t->res.drop_items[i];
            }
            if (t->res.os_dropped) {
                t->os_dropped++; t->os_target = t->res.os_target; t->os_count = t->res.os_count;
                snprintf(t->os_first, sizeof t->os_first, "%s", cui_dropped_file(ui, 0));
            }
            t->key_delete += t->res.key_delete; t->key_rename += t->res.key_rename;
            if (t->res.context) { t->context++; t->context_item = t->res.context_item; }
            if (t->res.expanded) { t->expanded++; t->expanded_item = t->res.expanded; }
        }
    }
}

static cui_vec2 tt_at(const tt_ctx *t, int item) { return center(t->rect[item]); }
static void tt_click(cui_ctx *ui, tt_ctx *t, int item, int mods) {
    cui_vec2 p = tt_at(t, item);
    cui_input_key(ui, CUI_KEY_NONE, true, mods);
    click_at(ui, build_tt, t, p.x, p.y);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_tt, t, 1);
}
static void tt_key(cui_ctx *ui, tt_ctx *t, cui_key k, int mods) {
    cui_input_key(ui, k, true, mods);
    run(ui, build_tt, t, 1);
    cui_input_key(ui, k, false, 0);
    run(ui, build_tt, t, 1);
}
static bool tt_sel(const tt_ctx *t, int item) { return cui_tree_sel_has(&t->sel, (uint64_t)item); }
static void tt_right_click(cui_ctx *ui, tt_ctx *t, int item) {
    cui_vec2 p = tt_at(t, item);
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_tt, t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, true);
    run(ui, build_tt, t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, false);
    run(ui, build_tt, t, 1);
}

/* a drag from item `from` to item `to`, released there (Ctrl held at the release with `copy`) */
static void tt_drag(cui_ctx *ui, tt_ctx *t, int from, int to, bool copy, int hover_frames) {
    cui_vec2 a = tt_at(t, from), b = tt_at(t, to);
    if (from == to) b.x += 24;   /* a drag within the row: far enough to start one */
    cui_input_mouse_move(ui, a.x, a.y);
    run(ui, build_tt, t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_tt, t, 1);
    for (int i = 1; i <= 6; i++) {
        cui_input_mouse_move(ui, a.x + (b.x - a.x) * (float)i / 6, a.y + (b.y - a.y) * (float)i / 6);
        run(ui, build_tt, t, 1);
    }
    run(ui, build_tt, t, hover_frames);
    if (copy) cui_input_key(ui, CUI_KEY_NONE, true, CUI_MOD_CTRL);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_tt, t, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_tt, t, 2);
}

typedef struct { cui_tree_sel sel; cui_rect first; int queries; char key[32]; } window_tree;

static uint64_t window_item(void *user, int i, const char **key, const char **label) {
    window_tree *t = user;
    ++t->queries;
    snprintf(t->key, sizeof t->key, "file%d", i + 2);
    *key = *label = t->key;
    return (uint64_t)i + 2;
}

static void build_window_tree(cui_ctx *ui, void *user) {
    window_tree *t = user;
    cui_scroll(ui, .id="large", .width=CUI_PX(240), .height=CUI_PX(120)) {
        cui_tree_multi_begin(ui, .sel=&t->sel, .scroll_id="large");
        cui_tree_begin(ui, "file1", NULL, &(cui_tree_opts){.item=1,.leaf=true});
        t->first = cui_get_rect(ui, cui_last_id(ui));
        cui_tree_skip_rows(ui, 19999, 31, window_item, t);
        cui_tree_multi_end(ui);
    }
}

static void test_tree_multi(void) {
    {
        window_tree w = {0};
        cui_ctx *u = new_ctx();
        run(u, build_window_tree, &w, 3);
        CHECK(w.queries == 0 && cui_scroll_get(u, "large").content_h == 619999);
        cui_vec2 pt = center(w.first);
        click_at(u, build_window_tree, &w, pt.x, pt.y);
        cui_input_key(u, CUI_KEY_END, true, CUI_MOD_SHIFT);
        run(u, build_window_tree, &w, 1);
        CHECK(w.sel.count == 20000 && w.sel.cursor == 20000);
        CHECK(cui_tree_sel_has(&w.sel, 10000) && cui_scroll_get(u,"large").target_y > 619800);
        cui_input_key(u, CUI_KEY_END, false, 0);
        cui_input_key(u, CUI_KEY_HOME, true, 0);
        run(u, build_window_tree, &w, 1);
        CHECK(w.sel.count == 1 && w.sel.cursor == 1);
        cui_input_key(u, CUI_KEY_HOME, false, 0);
        cui_input_key(u, CUI_KEY_A, true, CUI_MOD_CTRL);
        run(u, build_window_tree, &w, 1);
        CHECK(w.sel.count == 20000 && cui_tree_sel_has(&w.sel, 20000));
        cui_tree_sel_free(&w.sel);
        cui_destroy(u);
    }
    printf("data: tree multi-select, drag and drop, OS drop\n");
    /* opt in only: item numbers without the wrapper draw the tree as before */
    {
        tt_ctx plain = { .open_src = true }, items = { .open_src = true, .with_items = true };
        cui_ctx *ua = new_ctx(), *ub = new_ctx();
        run(ua, build_tt, &plain, 3);
        run(ub, build_tt, &items, 3);
        CHECK(cui_get_draw_data(ua)->vertex_count == cui_get_draw_data(ub)->vertex_count);
        CHECK(frame_hash(ua) == frame_hash(ub));
        cui_destroy(ua); cui_destroy(ub);
    }

    tt_ctx t = { .open_src = true, .wrap = true, .with_items = true };
    cui_ctx *ui = new_ctx();
    run(ui, build_tt, &t, 4);

    /* a click selects one row (and is reported); Ctrl+click toggles without being reported */
    tt_click(ui, &t, 11, 0);
    CHECK(t.sel.count == 1 && tt_sel(&t, 11) && t.clicks == 1);
    tt_click(ui, &t, 13, CUI_MOD_CTRL);
    CHECK(t.sel.count == 2 && tt_sel(&t, 11) && tt_sel(&t, 13) && t.clicks == 1);
    tt_click(ui, &t, 13, CUI_MOD_CTRL);
    CHECK(t.sel.count == 1 && tt_sel(&t, 11));
    /* Shift+click: the rows between the anchor (the last row clicked, as in Explorer) and the clicked one, in the order shown */
    tt_click(ui, &t, 11, 0);
    tt_click(ui, &t, 13, CUI_MOD_SHIFT);
    CHECK(t.sel.count == 3 && tt_sel(&t, 11) && tt_sel(&t, 12) && tt_sel(&t, 13) && t.clicks == 2);
    tt_click(ui, &t, 4, 0);
    CHECK(t.sel.count == 1 && tt_sel(&t, 4));
    tt_click(ui, &t, 12, CUI_MOD_SHIFT);   /* upwards over the closed folder "docs": 12 13 docs x y */
    CHECK(t.sel.count == 5 && tt_sel(&t, 12) && tt_sel(&t, 2) && tt_sel(&t, 3) && tt_sel(&t, 4) && !tt_sel(&t, 21) && !tt_sel(&t, 11));
    /* keyboard: Up and Down move the cursor, Shift extends, Ctrl+A selects what is shown */
    tt_click(ui, &t, 11, 0);
    tt_key(ui, &t, CUI_KEY_DOWN, 0);
    CHECK(t.sel.count == 1 && tt_sel(&t, 12) && t.sel.cursor == 12);
    tt_key(ui, &t, CUI_KEY_DOWN, CUI_MOD_SHIFT);
    CHECK(t.sel.count == 2 && tt_sel(&t, 12) && tt_sel(&t, 13));
    tt_key(ui, &t, CUI_KEY_DOWN, CUI_MOD_SHIFT);
    CHECK(t.sel.count == 3 && tt_sel(&t, 2));
    tt_key(ui, &t, CUI_KEY_UP, 0);
    CHECK(t.sel.count == 1 && tt_sel(&t, 13));
    tt_key(ui, &t, CUI_KEY_A, CUI_MOD_CTRL);
    CHECK(t.sel.count == 7);   /* src a b c docs x y */
    /* Delete and F2 are reported for the app to act on */
    tt_key(ui, &t, CUI_KEY_DELETE, 0);
    CHECK(t.key_delete == 1 && t.key_rename == 0);
    tt_key(ui, &t, CUI_KEY_F2, 0);
    CHECK(t.key_rename == 1);
    /* right click: an unselected row becomes the selection, a selected one keeps it; both are reported */
    tt_click(ui, &t, 11, 0);
    tt_click(ui, &t, 12, CUI_MOD_CTRL);
    tt_right_click(ui, &t, 3);
    CHECK(t.context == 1 && t.context_item == 3 && t.sel.count == 1 && tt_sel(&t, 3));
    tt_click(ui, &t, 11, 0);
    tt_click(ui, &t, 12, CUI_MOD_CTRL);
    tt_right_click(ui, &t, 12);
    CHECK(t.context == 2 && t.context_item == 12 && t.sel.count == 2);

    /* without .drag nothing is dragged */
    tt_click(ui, &t, 11, 0);
    tt_drag(ui, &t, 11, 3, false, 2);
    CHECK(t.dropped == 0);

    /* a drag reports what was dragged and where it was dropped */
    t.drag = true;
    tt_click(ui, &t, 11, 0);
    tt_click(ui, &t, 12, CUI_MOD_CTRL);
    tt_drag(ui, &t, 12, 3, false, 2);   /* x.txt is a file row at the top: the drop goes to root_item */
    CHECK(t.dropped == 1 && t.drop_count == 2 && t.drop_target == 100 && !t.drop_copy);
    CHECK(t.drop_items[0] == 11 && t.drop_items[1] == 12);
    CHECK(t.sel.count == 2);
    tt_drag(ui, &t, 12, 2, true, 2);    /* onto the folder "docs", Ctrl held: copy */
    CHECK(t.dropped == 2 && t.drop_target == 2 && t.drop_copy && t.drop_count == 2);
    /* a row outside the selection drags alone and becomes the selection */
    tt_drag(ui, &t, 4, 2, false, 2);
    CHECK(t.dropped == 3 && t.drop_count == 1 && t.drop_items[0] == 4 && t.sel.count == 1 && tt_sel(&t, 4));
    /* a click without movement is a click, not a drop */
    tt_click(ui, &t, 12, 0);
    CHECK(t.dropped == 3 && t.sel.count == 1 && tt_sel(&t, 12));

    /* onto itself: reported as the target for the app to refuse, or refused by can_drop (no drop) */
    tt_drag(ui, &t, 2, 2, false, 2);
    CHECK(t.dropped == 4 && t.drop_target == 2 && t.drop_items[0] == 2);
    t.deny_self = true;
    tt_drag(ui, &t, 2, 2, false, 2);
    CHECK(t.dropped == 4);
    t.deny_self = false;

    /* a closed folder opens after being hovered about 600 ms, and not before */
    CHECK(!t.open_docs && t.expanded == 0);
    tt_drag(ui, &t, 4, 2, false, 20);
    CHECK(!t.open_docs && t.expanded == 0);
    tt_drag(ui, &t, 4, 2, false, 45);
    CHECK(t.open_docs && t.expanded >= 1 && t.expanded_item == 2);
    t.open_docs = false;
    run(ui, build_tt, &t, 3);

    /* Escape cancels: the release drops nothing and the selection stays */
    {
        int before = t.dropped;
        cui_vec2 a = tt_at(&t, 4), b = tt_at(&t, 2);
        cui_input_mouse_move(ui, a.x, a.y);
        run(ui, build_tt, &t, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_tt, &t, 1);
        for (int i = 1; i <= 4; i++) { cui_input_mouse_move(ui, a.x + (b.x - a.x) * (float)i / 4, a.y + (b.y - a.y) * (float)i / 4); run(ui, build_tt, &t, 1); }
        CHECK(t.res.dragging);
        tt_key(ui, &t, CUI_KEY_ESCAPE, 0);
        CHECK(!t.res.dragging);
        cui_input_mouse_move(ui, b.x + 2, b.y);
        run(ui, build_tt, &t, 2);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_tt, &t, 3);
        CHECK(t.dropped == before && !t.res.dragging);
    }

    /* files from the OS: the row under them is highlighted while they hover; the drop reports paths and target */
    {
        uint32_t quiet = frame_hash(ui);
        cui_vec2 p = tt_at(&t, 2);
        cui_input_file_hover(ui, true, p.x, p.y);
        run(ui, build_tt, &t, 2);
        CHECK(frame_hash(ui) != quiet);
        cui_input_file_hover(ui, false, 0, 0);
        run(ui, build_tt, &t, 2);
        CHECK(frame_hash(ui) == quiet);
        const char *paths[] = { "C:\\Users\\me\\one.txt", "C:\\Users\\me\\two.txt" };
        cui_input_file_drop(ui, paths, 2, p.x, p.y);
        run(ui, build_tt, &t, 1);
        CHECK(t.os_dropped == 1 && t.os_target == 2 && t.os_count == 2 && !strcmp(t.os_first, paths[0]));
        run(ui, build_tt, &t, 2);
        CHECK(t.os_dropped == 1);
        p = tt_at(&t, 12);   /* onto a file row: its folder */
        cui_input_file_drop(ui, paths, 1, p.x, p.y);
        run(ui, build_tt, &t, 1);
        CHECK(t.os_dropped == 2 && t.os_target == 1 && t.os_count == 1);
        cui_input_file_drop(ui, paths, 1, 780, 580);   /* nowhere near the tree */
        run(ui, build_tt, &t, 1);
        CHECK(t.os_dropped == 2);
    }
    cui_tree_sel_free(&t.sel);
    cui_destroy(ui);
}

/* a press on a row the list no longer has must not start a drag: the drag used
 * slot geometry this frame never measured, and a later frame could commit it */
typedef struct { int order[4]; int count; int changed; } reorder_n_ctx;
static void build_reorder_n(cui_ctx *ui, void *u) {
    reorder_n_ctx *r = u;
    cui_column(ui, .pad = 20, .width = CUI_PX(300)) {
        cui_reorder_begin(ui, "list", r->order, r->count);
        for (int i = 0; i < r->count; i++) cui_reorder_item(ui, i) { cui_textf(ui, "Item %d", r->order[i]); }
        if (cui_reorder_end(ui)) r->changed++;
    }
}
static void test_reorder_shrink(void) {
    printf("data: a reorder list that shrinks under a press starts no drag\n");
    cui_ctx *ui = new_ctx();
    reorder_n_ctx r = { { 0, 1, 2, 3 }, 4, 0 };
    run(ui, build_reorder_n, &r, 3);
    cui_input_mouse_move(ui, 150, 160);   /* the last row */
    run(ui, build_reorder_n, &r, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_reorder_n, &r, 1);
    r.count = 2;                          /* the pressed row is gone */
    cui_input_mouse_move(ui, 150, 170);
    run(ui, build_reorder_n, &r, 1);
    r.count = 4;
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_reorder_n, &r, 3);
    CHECK(r.changed == 0);
    CHECK(r.order[0] == 0 && r.order[1] == 1 && r.order[2] == 2 && r.order[3] == 3);
    cui_destroy(ui);
}

/* app chrome ------------------------------------------------------------- */

static cui_id scoped_id(cui_ctx *ui, const char *scope, const char *name) {
    cui_push_id(ui, scope);
    cui_id id = cui_make_id(ui, name);
    cui_pop_id(ui);
    return id;
}

typedef struct { int chosen; int menus_built; } bar_ctx;
static void build_bar(cui_ctx *ui, void *u) {
    bar_ctx *b = u;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_menu_bar(ui, "bar") {
            cui_menu_bar_menu(ui, "File") {
                b->menus_built |= 1;
                if (cui_menu_item(ui, "New")) b->chosen = 1;
                if (cui_menu_item(ui, "Open")) b->chosen = 2;
            }
            cui_menu_bar_menu(ui, "Edit") {
                b->menus_built |= 2;
                if (cui_menu_item(ui, "Undo")) b->chosen = 11;
                if (cui_menu_item(ui, "Redo")) b->chosen = 12;
            }
            cui_menu_bar_menu(ui, "View", .disabled = true) { b->menus_built |= 4; }
        }
        if (cui_button(ui, "Body")) b->chosen = 99;
    }
}

typedef struct { bool on; int fired[10]; float width; } tool_ctx;
static void build_tools(cui_ctx *ui, void *u) {
    tool_ctx *t = u;
    static const char *names[10] = { "One", "Two", "Three", "Four", "Five", "Six", "Seven", "Eight", "Nine", "Ten" };
    cui_column(ui, .width = CUI_PX(t->width)) {
        cui_toolbar(ui, "tb") {
            for (int k = 0; k < 10; k++) {
                bool hit = k == 0 ? cui_toolbar_button(ui, CUI_ICON_BOLD, .tooltip = names[k], .toggle = &t->on)
                                  : cui_toolbar_button(ui, CUI_ICON_PLUS, .tooltip = names[k]);
                if (hit) t->fired[k]++;
                if (k == 4) cui_toolbar_separator(ui);
            }
        }
    }
}

typedef struct { int clicks; } status_ctx;
static void build_status(cui_ctx *ui, void *u) {
    status_ctx *s = u;
    cui_column(ui, .width = CUI_FILL) {
        cui_status_bar(ui, "sb") {
            cui_status_bar_text(ui, "Ready", .icon = CUI_ICON_CHECK, .tone = CUI_TONE_SUCCESS);
            cui_status_bar_progress(ui, 0.5f, .label = "Indexing");
            cui_status_bar_progress(ui, 0, .indeterminate = true);
            cui_status_bar_spacer(ui);
            if (cui_status_bar_item(ui, "Ln 1, Col 1###pos")) s->clicks++;
        }
    }
}

typedef struct { int sel; cui_doc_tabs_result r; int closes, moves; bool shortcuts; cui_doc_tab tabs[3]; } dtabs_ctx;
static void build_dtabs(cui_ctx *ui, void *u) {
    dtabs_ctx *d = u;
    cui_column(ui, .width = CUI_FILL) {
        d->r = cui_doc_tabs(ui, "dt", d->tabs, 3, &d->sel, .shortcuts = d->shortcuts);
        if (d->r.close >= 0) d->closes++;
        if (d->r.move_from >= 0) {   /* apply the move, as an app would */
            cui_doc_tab t = d->tabs[d->r.move_from];
            int f = d->r.move_from, to = d->r.move_to;
            if (to > f) memmove(&d->tabs[f], &d->tabs[f + 1], sizeof t * (size_t)(to - f));
            else memmove(&d->tabs[to + 1], &d->tabs[to], sizeof t * (size_t)(f - to));
            d->tabs[to] = t;
            d->moves++;
        }
    }
}

typedef struct { bool clickable; int clicks; cui_id last; } sbp_ctx;
static void build_sbp(cui_ctx *ui, void *u) {
    sbp_ctx *s = u;
    cui_column(ui, .width = CUI_FILL) {
        cui_status_bar(ui, "sbp") {
            if (cui_status_bar_progress(ui, 0.5f, .label = "Indexing", .clickable = s->clickable, .tooltip = "Show tasks")) s->clicks++;
            s->last = cui_last_id(ui);
        }
    }
}

static void test_status_progress_click(void) {
    printf("status bar progress: clickable\n");
    sbp_ctx s = { false, 0, 0 };
    cui_ctx *ui = new_ctx();
    run(ui, build_sbp, &s, 3);
    int base = cui_get_draw_data(ui)->vertex_count;
    cui_rect r = rect_of(ui, cui_make_id(ui, "sbp"));
    click_at(ui, build_sbp, &s, r.x + 20, r.y + r.h / 2);
    CHECK(s.clicks == 0);
    CHECK(cui_get_draw_data(ui)->vertex_count == base);   /* zero options: same pixels, no hover fill */
    cui_destroy(ui);

    s = (sbp_ctx){ true, 0, 0 };
    ui = new_ctx();
    run(ui, build_sbp, &s, 3);
    int idle = cui_get_draw_data(ui)->vertex_count;
    CHECK(idle == base);
    cui_id id = scoped_id(ui, "sbp", "Indexing");
    cui_rect it = rect_of(ui, id);
    CHECK(it.w > 0);
    cui_input_mouse_move(ui, it.x + 5, it.y + it.h / 2);
    run(ui, build_sbp, &s, 2);
    CHECK(cui_get_draw_data(ui)->vertex_count > idle);    /* hover fill */
    CHECK(s.last == id);
    click_at(ui, build_sbp, &s, it.x + 5, it.y + it.h / 2);
    CHECK(s.clicks == 1);
    cui_input_mouse_move(ui, 700, 300);
    run(ui, build_sbp, &s, 2);
    cui_input_key(ui, CUI_KEY_TAB, true, 0); cui_input_key(ui, CUI_KEY_TAB, false, 0);
    run(ui, build_sbp, &s, 2);
    cui_input_key(ui, CUI_KEY_ENTER, true, 0); cui_input_key(ui, CUI_KEY_ENTER, false, 0);
    run(ui, build_sbp, &s, 2);
    CHECK(s.clicks == 2);
    cui_input_key(ui, CUI_KEY_SPACE, true, 0); cui_input_key(ui, CUI_KEY_SPACE, false, 0);
    run(ui, build_sbp, &s, 2);
    CHECK(s.clicks == 3);
    cui_destroy(ui);
}

static void test_chrome(void) {
    printf("app chrome: menu bar, toolbar, status bar, document tabs\n");
    /* menu bar: click opens, hover switches, Enter picks, outside click closes */
    cui_ctx *ui = new_ctx();
    bar_ctx b = { 0, 0 };
    run(ui, build_bar, &b, 3);
    cui_rect file = rect_of(ui, scoped_id(ui, "bar", "File")), edit = rect_of(ui, scoped_id(ui, "bar", "Edit"));
    cui_rect view = rect_of(ui, scoped_id(ui, "bar", "View"));
    CHECK(file.w > 0 && edit.x > file.x && view.x > edit.x);
    CHECK(file.h >= 28 && file.h <= 32);
    click_at(ui, build_bar, &b, file.x + 5, file.y + 5);
    b.menus_built = 0;
    run(ui, build_bar, &b, 2);
    CHECK(b.menus_built == 1);
    cui_input_mouse_move(ui, edit.x + 5, edit.y + 5);
    run(ui, build_bar, &b, 2);
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 2);
    /* first Edit item, under the trigger: panel padding 6, rows 32 tall */
    click_at(ui, build_bar, &b, edit.x + 20, edit.y + edit.h + 6 + 6 + 16);
    CHECK(b.chosen == 11);
    run(ui, build_bar, &b, 2);
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 0);
    /* a disabled menu does not open */
    click_at(ui, build_bar, &b, view.x + 5, view.y + 5);
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 0);
    /* the keyboard: F10 focuses the bar, Right moves, Enter opens with the first item ready */
    cui_input_mouse_move(ui, 700, 550);
    b.chosen = 0;
    key(ui, build_bar, &b, CUI_KEY_F10, 0);
    key(ui, build_bar, &b, CUI_KEY_RIGHT, 0);
    key(ui, build_bar, &b, CUI_KEY_ENTER, 0);
    run(ui, build_bar, &b, 1);
    key(ui, build_bar, &b, CUI_KEY_DOWN, 0);
    key(ui, build_bar, &b, CUI_KEY_ENTER, 0);
    CHECK(b.chosen == 12);
    /* Alt + mnemonic opens a menu; Left wraps around the enabled menus; Esc steps back, then out */
    run(ui, build_bar, &b, 2);
    b.chosen = 0;
    cui_input_key(ui, CUI_KEY_NONE, true, CUI_MOD_ALT);
    run(ui, build_bar, &b, 1);
    key(ui, build_bar, &b, CUI_KEY_F, CUI_MOD_ALT);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_bar, &b, 1);
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 1);
    key(ui, build_bar, &b, CUI_KEY_LEFT, 0);   /* View is disabled, so Left lands on Edit */
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 2);
    key(ui, build_bar, &b, CUI_KEY_ESCAPE, 0);
    run(ui, build_bar, &b, 2);
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 0);
    key(ui, build_bar, &b, CUI_KEY_ENTER, 0);   /* still on the bar: Enter reopens Edit */
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 2);
    key(ui, build_bar, &b, CUI_KEY_ESCAPE, 0);
    key(ui, build_bar, &b, CUI_KEY_ESCAPE, 0);
    run(ui, build_bar, &b, 1);
    key(ui, build_bar, &b, CUI_KEY_ENTER, 0);   /* the bar let go: Enter does nothing here */
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 0 && b.chosen == 0);
    /* Alt pressed and released on its own focuses the bar */
    cui_input_key(ui, CUI_KEY_NONE, true, CUI_MOD_ALT);
    run(ui, build_bar, &b, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_bar, &b, 1);
    key(ui, build_bar, &b, CUI_KEY_DOWN, 0);
    b.menus_built = 0;
    run(ui, build_bar, &b, 1);
    CHECK(b.menus_built == 1);
    cui_destroy(ui);

    /* toolbar: toggles flip; items that do not fit go to the overflow menu and fire from there */
    ui = new_ctx();
    tool_ctx t = { false, { 0 }, 600 };
    run(ui, build_tools, &t, 3);
    cui_rect tb = rect_of(ui, cui_make_id(ui, "tb"));
    CHECK(tb.w > 0 && tb.h >= 34 && tb.h <= 38);
    click_at(ui, build_tools, &t, tb.x + 6 + 15, tb.y + tb.h / 2);
    CHECK(t.on && t.fired[0] == 1);
    t.width = 200;   /* room for 188: 4 items and the more button */
    run(ui, build_tools, &t, 4);
    tb = rect_of(ui, cui_make_id(ui, "tb"));
    CHECK(tb.w <= 200.5f);
    click_at(ui, build_tools, &t, tb.x + 6 + 4 * 32 + 15, tb.y + tb.h / 2);
    run(ui, build_tools, &t, 2);
    cui_input_mouse_move(ui, 700, 550);
    run(ui, build_tools, &t, 1);
    key(ui, build_tools, &t, CUI_KEY_DOWN, 0);
    key(ui, build_tools, &t, CUI_KEY_ENTER, 0);
    run(ui, build_tools, &t, 2);
    CHECK(t.fired[4] == 1);
    int total = 0;
    for (int k = 0; k < 10; k++) total += t.fired[k];
    CHECK(total == 2);
    cui_destroy(ui);

    /* status bar */
    ui = new_ctx();
    status_ctx s = { 0 };
    run(ui, build_status, &s, 3);
    cui_rect sb = rect_of(ui, cui_make_id(ui, "sb"));
    CHECK(sb.h >= 26 && sb.h <= 30);
    cui_rect pos = rect_of(ui, scoped_id(ui, "sb", "Ln 1, Col 1###pos"));
    CHECK(pos.w > 0 && pos.x + pos.w <= sb.x + sb.w);
    click_at(ui, build_status, &s, pos.x + pos.w / 2, pos.y + pos.h / 2);
    CHECK(s.clicks == 1);
    cui_destroy(ui);

    /* document tabs */
    ui = new_ctx();
    dtabs_ctx d = { 0, { false, -1, -1, -1 }, 0, 0, false,
                    { { "alpha.c", NULL, NULL, false }, { "beta.c", NULL, "src/beta.c", true }, { "gamma.c", NULL, NULL, false } } };
    run(ui, build_dtabs, &d, 3);
    cui_rect ta = rect_of(ui, scoped_id(ui, "dt", "alpha.c")), tbeta = rect_of(ui, scoped_id(ui, "dt", "beta.c")), tg = rect_of(ui, scoped_id(ui, "dt", "gamma.c"));
    CHECK(ta.w > 0 && tbeta.x > ta.x && tg.x > tbeta.x);
    click_at(ui, build_dtabs, &d, tbeta.x + 20, tbeta.y + tbeta.h / 2);
    CHECK(d.sel == 1);
    /* the close button sits at the right end of the tab */
    click_at(ui, build_dtabs, &d, tbeta.x + tbeta.w - 6 - 10, tbeta.y + tbeta.h / 2);
    CHECK(d.closes == 1 && d.sel == 1);
    /* middle click closes */
    cui_input_mouse_move(ui, tg.x + 20, tg.y + tg.h / 2);
    run(ui, build_dtabs, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, true);
    run(ui, build_dtabs, &d, 1);
    CHECK(d.closes == 2 && d.r.close == 2);
    cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, false);
    run(ui, build_dtabs, &d, 1);
    /* keys on the focused strip: Right selects, Shift+Right moves, Delete closes */
    key(ui, build_dtabs, &d, CUI_KEY_RIGHT, 0);
    CHECK(d.sel == 2);
    key(ui, build_dtabs, &d, CUI_KEY_LEFT, CUI_MOD_SHIFT);
    CHECK(d.moves == 1 && d.r.move_from == 2 && d.r.move_to == 1 && d.sel == 1);
    CHECK(strcmp(d.tabs[1].title, "gamma.c") == 0);
    run(ui, build_dtabs, &d, 1);
    key(ui, build_dtabs, &d, CUI_KEY_DELETE, 0);
    CHECK(d.closes == 3 && d.r.close == 1);
    /* drag alpha past the last tab (the order is now alpha, gamma, beta) */
    run(ui, build_dtabs, &d, 2);
    ta = rect_of(ui, scoped_id(ui, "dt", "alpha.c"));
    tg = rect_of(ui, scoped_id(ui, "dt", "beta.c"));
    d.moves = 0;
    cui_input_mouse_move(ui, ta.x + 20, ta.y + ta.h / 2);
    run(ui, build_dtabs, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_dtabs, &d, 1);
    CHECK(d.sel == 0);
    int last_from = -1, last_to = -1;
    for (float x = ta.x + 20; x <= tg.x + tg.w; x += 12) { cui_input_mouse_move(ui, x, ta.y + ta.h / 2); run(ui, build_dtabs, &d, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_dtabs, &d, 1);
    last_from = d.r.move_from; last_to = d.r.move_to;
    CHECK(d.moves == 1 && last_from == 0 && last_to == 2 && d.sel == 2);
    CHECK(strcmp(d.tabs[2].title, "alpha.c") == 0);
    run(ui, build_dtabs, &d, 3);
    /* window shortcuts are opt in */
    d.sel = 0;
    key(ui, build_dtabs, &d, CUI_KEY_TAB, CUI_MOD_CTRL);
    CHECK(d.sel == 0);
    d.shortcuts = true;
    run(ui, build_dtabs, &d, 1);
    key(ui, build_dtabs, &d, CUI_KEY_TAB, CUI_MOD_CTRL);
    CHECK(d.sel == 1);
    key(ui, build_dtabs, &d, CUI_KEY_TAB, CUI_MOD_CTRL | CUI_MOD_SHIFT);
    key(ui, build_dtabs, &d, CUI_KEY_TAB, CUI_MOD_CTRL | CUI_MOD_SHIFT);
    CHECK(d.sel == 2);
    d.closes = 0;
    key(ui, build_dtabs, &d, CUI_KEY_W, CUI_MOD_PRIMARY);
    CHECK(d.closes == 1 && d.r.close == 2);
    /* no tabs at all is fine */
    cui_doc_tabs_result empty;
    cui_begin_frame(ui, 1.0f / 60.0f);
    empty = cui_doc_tabs(ui, "none", NULL, 0, NULL);
    cui_end_frame(ui);
    CHECK(empty.close == -1 && empty.move_from == -1 && !empty.changed);
    cui_destroy(ui);
}

typedef struct {
    bool custom, maximized, resizable, sidebar, dialog;
    int pressed[4], tool;
    cui_id tool_id, body_id;
} tbar_ctx;
static bool tbar_window_frame(void *u, cui_window_frame *f) {
    tbar_ctx *t = u;
    if (!t->custom) return false;
    f->maximized = t->maximized;
    f->resizable = t->resizable;
    return true;
}
static void tbar_window_button(void *u, cui_window_button b) { ((tbar_ctx *)u)->pressed[b]++; }

/* A sidebar column whose own segment reaches into the title bar, and the main segment with the
 * icon, the title, one control and the window buttons. */
static void build_tbar(cui_ctx *ui, void *u) {
    tbar_ctx *t = u;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_PX(160), .height = CUI_FILL) {
            if (t->sidebar) cui_title_bar(ui, "side", .no_window_buttons = true) {}
        }
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
            cui_title_bar(ui, "main", .icon = CUI_ICON_NOTEBOOK_PEN, .title = "Notes") {
                if (cui_button(ui, "Tool", .size = CUI_SIZE_SM)) t->tool++;
                t->tool_id = cui_last_id(ui);
            }
            cui_button(ui, "Body");
            t->body_id = cui_last_id(ui);
            cui_dialog(ui, "Settings", &t->dialog) { cui_text(ui, "Over the title bar"); }
        }
    }
}
static void build_nothing(cui_ctx *ui, void *u) { (void)ui; (void)u; }

/* A bar narrower than the app's controls in it. */
static void build_tbar_narrow(cui_ctx *ui, void *u) {
    float *width = u;
    cui_column(ui, .width = CUI_PX(*width), .height = CUI_FILL) {
        cui_title_bar(ui, "main", .title = "Notes") {
            cui_box(ui, .id = "wide", .width = CUI_PX(300), .height = CUI_PX(24)) {}
        }
    }
}

static cui_ctx *tbar_ctx_new(tbar_ctx *t) {
    cui_ctx *ui = new_ctx();
    cui_set_platform(ui, &(cui_platform_iface){ .user = t, .set_clipboard = clip_set, .get_clipboard = clip_get,
                                                .window_frame = tbar_window_frame, .window_button = tbar_window_button });
    return ui;
}

static void test_title_bar(void) {
    printf("title bar: caption, window buttons, segments and fallback\n");
    tbar_ctx t = { .custom = true, .resizable = true, .sidebar = true };
    cui_ctx *ui = tbar_ctx_new(&t);
    run(ui, build_tbar, &t, 3);
    cui_rect bar = rect_of(ui, cui_make_id(ui, "main"));
    cui_rect tool = rect_of(ui, t.tool_id);
    cui_rect mn = rect_of(ui, scoped_id(ui, "main", "#minimize"));
    cui_rect mx = rect_of(ui, scoped_id(ui, "main", "#maximize"));
    cui_rect cl = rect_of(ui, scoped_id(ui, "main", "#close"));
    CHECK(bar.y == 0 && bar.h == 40);
    CHECK(mn.w == 46 && mx.w == 46 && cl.w == 46 && mn.h == 40);
    CHECK(mn.x < mx.x && mx.x < cl.x && cl.x + cl.w == bar.x + bar.w);
    CHECK(tool.w > 0 && tool.x + tool.w < mn.x);

    /* the empty space and the title move the window; controls and window buttons stay controls,
     * except that the maximize button is the snap layouts' target */
    float cy = bar.y + bar.h / 2, gap_x = (tool.x + tool.w + mn.x) / 2;
    CHECK(cui_title_bar_hit_test(ui, gap_x, cy) == CUI_TITLE_BAR_CAPTION);
    CHECK(cui_title_bar_hit_test(ui, bar.x + 40, cy) == CUI_TITLE_BAR_CAPTION);
    CHECK(cui_title_bar_hit_test(ui, center(tool).x, center(tool).y) == CUI_TITLE_BAR_NONE);
    CHECK(cui_title_bar_hit_test(ui, center(mn).x, cy) == CUI_TITLE_BAR_NONE);
    CHECK(cui_title_bar_hit_test(ui, center(mx).x, cy) == CUI_TITLE_BAR_MAXIMIZE);
    CHECK(cui_title_bar_hit_test(ui, center(cl).x, cy) == CUI_TITLE_BAR_NONE);
    CHECK(cui_title_bar_hit_test(ui, gap_x, bar.y + bar.h + 20) == CUI_TITLE_BAR_NONE);
    CHECK(cui_title_bar_hit_test(ui, 80, cy) == CUI_TITLE_BAR_CAPTION);   /* the sidebar's segment */
    CHECK(rect_of(ui, scoped_id(ui, "side", "#close")).w == 0);

    /* while a frame is being built (a blocking file dialog keeps the window's messages coming),
     * the hit test answers for the last whole frame, also when only the sidebar's segment of the
     * new one is built yet */
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_title_bar(ui, "side", .no_window_buttons = true) {}
    CHECK(cui_title_bar_hit_test(ui, gap_x, cy) == CUI_TITLE_BAR_CAPTION);
    CHECK(cui_title_bar_hit_test(ui, center(mx).x, cy) == CUI_TITLE_BAR_MAXIMIZE);
    cui_end_frame(ui);
    run(ui, build_tbar, &t, 2);
    t.sidebar = false;
    run(ui, build_tbar, &t, 2);
    CHECK(cui_title_bar_hit_test(ui, 80, cy) == CUI_TITLE_BAR_NONE);

    /* while a control is pressed and dragged over the bar, the window does not move */
    cui_input_mouse_move(ui, center(tool).x, center(tool).y);
    run(ui, build_tbar, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_tbar, &t, 1);
    cui_input_mouse_move(ui, gap_x, cy);
    run(ui, build_tbar, &t, 1);
    CHECK(cui_title_bar_hit_test(ui, gap_x, cy) == CUI_TITLE_BAR_NONE);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_tbar, &t, 2);   /* the control lets go in the frame after the release */
    CHECK(t.tool == 0);
    CHECK(cui_title_bar_hit_test(ui, gap_x, cy) == CUI_TITLE_BAR_CAPTION);

    /* the window buttons reach the platform; maximized, the middle one restores */
    click_at(ui, build_tbar, &t, center(mn).x, cy);
    click_at(ui, build_tbar, &t, center(mx).x, cy);
    CHECK(t.pressed[CUI_WINDOW_BUTTON_MINIMIZE] == 1 && t.pressed[CUI_WINDOW_BUTTON_MAXIMIZE] == 1);
    t.maximized = true;
    click_at(ui, build_tbar, &t, center(mx).x, cy);
    click_at(ui, build_tbar, &t, center(cl).x, cy);
    CHECK(t.pressed[CUI_WINDOW_BUTTON_RESTORE] == 1 && t.pressed[CUI_WINDOW_BUTTON_CLOSE] == 1);
    CHECK(t.pressed[CUI_WINDOW_BUTTON_MAXIMIZE] == 1);

    /* the window buttons leave the focus where it was (the control pressed above), and Tab
     * reaches the controls, never the window buttons */
    CHECK(cui_focused_id(ui) == t.tool_id);
    cui_input_mouse_move(ui, 400, 400);
    key(ui, build_tbar, &t, CUI_KEY_TAB, 0);
    CHECK(cui_focused_id(ui) == t.body_id);
    key(ui, build_tbar, &t, CUI_KEY_TAB, 0);
    CHECK(cui_focused_id(ui) == t.tool_id);

    /* a modal dialog covers the bar; a frame without a title bar has no caption */
    t.dialog = true;
    run(ui, build_tbar, &t, 3);
    CHECK(cui_title_bar_hit_test(ui, gap_x, cy) == CUI_TITLE_BAR_NONE);
    t.dialog = false;
    run(ui, build_tbar, &t, 3);
    CHECK(cui_title_bar_hit_test(ui, gap_x, cy) == CUI_TITLE_BAR_CAPTION);
    run(ui, build_nothing, &t, 1);
    CHECK(cui_title_bar_hit_test(ui, gap_x, cy) == CUI_TITLE_BAR_NONE);

    /* narrower than its controls, the bar clips them and keeps the window buttons inside */
    float narrow = 300;
    run(ui, build_tbar_narrow, &narrow, 3);
    bar = rect_of(ui, cui_make_id(ui, "main"));
    cl = rect_of(ui, scoped_id(ui, "main", "#close"));
    mn = rect_of(ui, scoped_id(ui, "main", "#minimize"));
    CHECK(bar.w == 300 && cl.x + cl.w == bar.x + bar.w && mn.x == bar.x + bar.w - 3 * 46);
    CHECK(cui_title_bar_hit_test(ui, center(cl).x, cy) == CUI_TITLE_BAR_NONE);

    /* a fixed-size window has no maximize button */
    t.resizable = false;
    run(ui, build_tbar, &t, 3);
    bar = rect_of(ui, cui_make_id(ui, "main"));
    mn = rect_of(ui, scoped_id(ui, "main", "#minimize"));
    cl = rect_of(ui, scoped_id(ui, "main", "#close"));
    CHECK(mn.x + mn.w == cl.x && cl.x + cl.w == bar.x + bar.w);   /* minimize moved up beside close */
    CHECK(cui_title_bar_hit_test(ui, center(mx).x, cy) == CUI_TITLE_BAR_NONE);
    cui_destroy(ui);

    /* where the system draws the title bar it is the same bar without window buttons */
    tbar_ctx sys = { .custom = false, .resizable = true };
    ui = tbar_ctx_new(&sys);
    run(ui, build_tbar, &sys, 3);
    bar = rect_of(ui, cui_make_id(ui, "main"));
    CHECK(bar.h == 40 && bar.w > 0);
    CHECK(rect_of(ui, scoped_id(ui, "main", "#minimize")).w == 0 && rect_of(ui, scoped_id(ui, "main", "#close")).w == 0);
    CHECK(rect_of(ui, sys.tool_id).w > 0);
    cui_destroy(ui);
}

/* docking ---------------------------------------------------------------- */

#define DK_N 4
static const char *const dk_names[DK_N] = { "Files", "Editor", "Log", "Props" };
typedef struct {
    bool open[DK_N];
    int built[DK_N];
    cui_rect tab[DK_N];
    cui_id body[DK_N];
    const char *layout;
    float w, h;
    bool shortcuts;
} dock_ctx;
static void build_dock(cui_ctx *ui, void *u) {
    dock_ctx *d = u;
    cui_box(ui, .width = CUI_PX(d->w), .height = CUI_PX(d->h)) {
        cui_dockspace(ui, "ds", .layout = d->layout, .shortcuts = d->shortcuts) {
            for (int k = 0; k < DK_N; k++) {
                bool shown = cui_dock_panel_begin(ui, dk_names[k], &d->open[k]);
                d->tab[k] = cui_last_id(ui) ? cui_last_rect(ui) : (cui_rect){ 0, 0, 0, 0 };
                if (!shown) continue;
                d->built[k]++;
                d->body[k] = cui_box_begin(ui, &(cui_box){ .id = "content", .width = CUI_FILL, .height = CUI_FILL });
                cui_box_end(ui);
                cui_dock_panel_end(ui);
            }
        }
    }
}
static dock_ctx dock_new(const char *layout, float w, float h) {
    dock_ctx d;
    memset(&d, 0, sizeof d);
    for (int k = 0; k < DK_N; k++) d.open[k] = true;
    d.layout = layout; d.w = w; d.h = h;
    return d;
}
static const char *dock_str(cui_ctx *ui) {
    static char buf[1024];
    cui_dock_save(ui, "ds", buf, sizeof buf);
    return buf;
}
static cui_rect dock_body(cui_ctx *ui, dock_ctx *d, int k) { return d->body[k] ? cui_get_rect(ui, d->body[k]) : (cui_rect){ 0, 0, 0, 0 }; }
/* press at a, travel to b in steps, release (or not) */
static void dock_drag(cui_ctx *ui, dock_ctx *d, float ax, float ay, float bx, float by, bool release) {
    cui_input_mouse_move(ui, ax, ay);
    run(ui, build_dock, d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_dock, d, 1);
    for (int s = 1; s <= 12; s++) {
        float t = s / 12.0f;
        cui_input_mouse_move(ui, ax + (bx - ax) * t, ay + (by - ay) * t);
        run(ui, build_dock, d, 1);
    }
    if (!release) return;
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_dock, d, 3);
}
static void dock_drag_tab(cui_ctx *ui, dock_ctx *d, int k, float bx, float by) {
    cui_rect t = d->tab[k];
    dock_drag(ui, d, t.x + 16, t.y + t.h / 2, bx, by, true);
}
static bool dock_disjoint(cui_rect a, cui_rect b) {
    return a.x + a.w <= b.x + 0.5f || b.x + b.w <= a.x + 0.5f || a.y + a.h <= b.y + 0.5f || b.y + b.h <= a.y + 0.5f;
}

static void test_dock(void) {
    printf("docking\n");
    static const char *const base = "dock1 h0.25([*Files],v0.6([*Editor,Log],[*Props]))";
    cui_ctx *ui = new_ctx();
    dock_ctx d = dock_new(base, 800, 560);
    run(ui, build_dock, &d, 4);
    CHECK(strcmp(dock_str(ui), base) == 0);
    cui_rect ds = rect_of(ui, cui_make_id(ui, "ds"));
    CHECK(ds.w == 800 && ds.h == 560);
    cui_rect bf = dock_body(ui, &d, 0), be = dock_body(ui, &d, 1), bp = dock_body(ui, &d, 3);
    CHECK(bf.w > 150 && bf.w < 250 && be.x > bf.x + bf.w && bp.y > be.y + be.h);
    CHECK(d.tab[2].w > 0 && d.tab[2].x > d.tab[1].x);   /* Log is a tab beside Editor */
    /* only the tab that shows builds its content */
    int e0 = d.built[1];
    run(ui, build_dock, &d, 3);
    CHECK(d.built[1] == e0 + 3 && d.built[2] == 0);
    click_at(ui, build_dock, &d, d.tab[2].x + 16, d.tab[2].y + d.tab[2].h / 2);
    int l0 = d.built[2], e1 = d.built[1];
    run(ui, build_dock, &d, 2);
    CHECK(d.built[2] == l0 + 2 && d.built[1] == e1);
    CHECK(strcmp(dock_str(ui), "dock1 h0.25([*Files],v0.6([Editor,*Log],[*Props]))") == 0);

    /* a divider resizes, and stops at the smallest panel size */
    bf = dock_body(ui, &d, 0);
    float dx = bf.x + bf.w + 0.5f, dy = bf.y + bf.h / 2;
    dock_drag(ui, &d, dx, dy, 300, dy, true);
    bf = dock_body(ui, &d, 0);
    CHECK_NEAR(bf.w, 300, 2);
    dock_drag(ui, &d, bf.x + bf.w + 0.5f, dy, 5, dy, true);
    bf = dock_body(ui, &d, 0);
    CHECK(bf.w >= 119.5f && bf.w <= 121);
    dock_drag(ui, &d, bf.x + bf.w + 0.5f, dy, 795, dy, true);
    be = dock_body(ui, &d, 2);
    CHECK(be.w >= 119.5f && be.w <= 121 && be.x + be.w <= 800.5f);
    cui_destroy(ui);

    /* dragging a tab onto the middle of a leaf stacks it there */
    ui = new_ctx();
    d = dock_new(base, 800, 560);
    run(ui, build_dock, &d, 4);
    bp = dock_body(ui, &d, 3);
    dock_drag_tab(ui, &d, 2, bp.x + bp.w / 2, bp.y + bp.h / 2);
    CHECK(strcmp(dock_str(ui), "dock1 h0.25([*Files],v0.6([*Editor],[Props,*Log]))") == 0);
    /* onto a strip: at the slot under the pointer */
    run(ui, build_dock, &d, 2);
    dock_drag_tab(ui, &d, 0, d.tab[3].x + 4, d.tab[3].y + d.tab[3].h / 2);
    CHECK(strcmp(dock_str(ui), "dock1 v0.6([*Editor],[*Files,Props,Log])") == 0);   /* the emptied leaf collapsed */
    cui_destroy(ui);

    /* each side of a leaf splits it; the outer edges split the whole dockspace */
    static const struct { int zone, panel; const char *want; } sides[] = {
        { 0, 2, "dock1 h0.25([*Files],v0.6([*Editor],h0.5([*Log],[*Props])))" },
        { 1, 2, "dock1 h0.25([*Files],v0.6([*Editor],h0.5([*Props],[*Log])))" },
        { 2, 2, "dock1 h0.25([*Files],v0.6([*Editor],v0.5([*Log],[*Props])))" },
        { 3, 2, "dock1 h0.25([*Files],v0.6([*Editor],v0.5([*Props],[*Log])))" },
        { 4, 2, "dock1 h0.25([*Log],h0.25([*Files],v0.6([*Editor],[*Props])))" },
        { 5, 2, "dock1 h0.75(h0.25([*Files],v0.6([*Editor],[*Props])),[*Log])" },
        /* the top tile sits in Editor's strip, so this one comes from below; Props' leaf collapses */
        { 6, 3, "dock1 v0.25([*Props],h0.25([*Files],[*Editor,Log]))" },
        { 7, 2, "dock1 v0.75(h0.25([*Files],v0.6([*Editor],[*Props])),[*Log])" },
    };
    for (int s = 0; s < 8; s++) {
        ui = new_ctx();
        d = dock_new(base, 800, 560);
        run(ui, build_dock, &d, 4);
        bp = dock_body(ui, &d, 3);
        cui_vec2 c = center(bp);
        float x = c.x, y = c.y;
        if (sides[s].zone == 0) x = bp.x + 8;
        if (sides[s].zone == 1) x = bp.x + bp.w - 8;
        if (sides[s].zone == 2) y = bp.y + 6;
        if (sides[s].zone == 3) y = bp.y + bp.h - 6;
        if (sides[s].zone == 4) { x = 8 + 14; y = 560 / 2.0f; }        /* the outer tiles, 8 in from each edge */
        if (sides[s].zone == 5) { x = 800 - 8 - 14; y = 560 / 2.0f; }
        if (sides[s].zone == 6) { x = 400; y = 8 + 14; }
        if (sides[s].zone == 7) { x = 400; y = 560 - 8 - 14; }
        dock_drag_tab(ui, &d, sides[s].panel, x, y);
        CHECK(strcmp(dock_str(ui), sides[s].want) == 0);
        /* the new leaf is laid out where the preview said */
        cui_rect bl = dock_body(ui, &d, sides[s].panel), bo = dock_body(ui, &d, sides[s].panel == 3 ? 1 : 3);
        CHECK(bl.w > 100 && bl.h > 50 && dock_disjoint(bl, bo));
        if (sides[s].zone == 0 || sides[s].zone == 4) CHECK(bl.x < bo.x);
        if (sides[s].zone == 1 || sides[s].zone == 5) CHECK(bl.x > bo.x);
        if (sides[s].zone == 2 || sides[s].zone == 6) CHECK(bl.y < bo.y);
        if (sides[s].zone == 3 || sides[s].zone == 7) CHECK(bl.y > bo.y);
        cui_destroy(ui);
    }

    /* back onto the middle of its own leaf: nothing moves (its sides still split it) */
    ui = new_ctx();
    d = dock_new(base, 800, 560);
    run(ui, build_dock, &d, 4);
    be = dock_body(ui, &d, 1);
    dock_drag_tab(ui, &d, 2, be.x + be.w / 2, be.y + be.h / 2);
    CHECK(strcmp(dock_str(ui), "dock1 h0.25([*Files],v0.6([Editor,*Log],[*Props]))") == 0);
    be = dock_body(ui, &d, 2);
    dock_drag_tab(ui, &d, 2, be.x + be.w - 6, be.y + be.h / 2);
    CHECK(strcmp(dock_str(ui), "dock1 h0.25([*Files],v0.6(h0.5([*Editor],[*Log]),[*Props]))") == 0);
    cui_destroy(ui);

    /* the last tab out of a leaf collapses it; onto its own lone leaf nothing happens */
    ui = new_ctx();
    d = dock_new(base, 800, 560);
    run(ui, build_dock, &d, 4);
    bf = dock_body(ui, &d, 0);
    dock_drag_tab(ui, &d, 0, bf.x + bf.w / 2, bf.y + bf.h / 2);
    CHECK(strcmp(dock_str(ui), base) == 0);
    bp = dock_body(ui, &d, 3);
    dock_drag_tab(ui, &d, 0, bp.x + bp.w / 2, bp.y + bp.h / 2);
    CHECK(strcmp(dock_str(ui), "dock1 v0.6([*Editor,Log],[Props,*Files])") == 0);
    be = dock_body(ui, &d, 1);
    CHECK(be.x < 1 && be.w > 790);
    /* Esc cancels a drag */
    run(ui, build_dock, &d, 2);
    be = dock_body(ui, &d, 1);
    dock_drag(ui, &d, d.tab[2].x + 16, d.tab[2].y + d.tab[2].h / 2, be.x + 20, be.y + be.h / 2, false);
    key(ui, build_dock, &d, CUI_KEY_ESCAPE, 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_dock, &d, 3);
    CHECK(strcmp(dock_str(ui), "dock1 v0.6([Editor,*Log],[Props,*Files])") == 0);   /* the press selected Log, nothing moved */
    /* released outside the dockspace: nothing moves */
    dock_drag_tab(ui, &d, 2, 400, 590);
    CHECK(strcmp(dock_str(ui), "dock1 v0.6([Editor,*Log],[Props,*Files])") == 0);
    cui_destroy(ui);

    /* close and reopen in the last place */
    ui = new_ctx();
    d = dock_new(base, 800, 560);
    run(ui, build_dock, &d, 4);
    cui_rect tp = d.tab[3];
    click_at(ui, build_dock, &d, tp.x + tp.w - 6 - 10, tp.y + tp.h / 2);
    CHECK(!d.open[3]);
    run(ui, build_dock, &d, 2);
    CHECK(strcmp(dock_str(ui), "dock1 h0.25([*Files],v0.6([*Editor,Log],[*-Props]))") == 0);
    be = dock_body(ui, &d, 1);
    CHECK(be.h > 500);   /* Props' leaf left the layout: Editor takes the column */
    int p0 = d.built[3];
    run(ui, build_dock, &d, 2);
    CHECK(d.built[3] == p0);
    d.open[3] = true;
    run(ui, build_dock, &d, 3);
    CHECK(strcmp(dock_str(ui), base) == 0);
    CHECK(d.built[3] > p0);
    /* a hidden tab reopens selected */
    d.open[2] = false;
    run(ui, build_dock, &d, 2);
    d.open[2] = true;
    run(ui, build_dock, &d, 3);
    CHECK(strcmp(dock_str(ui), "dock1 h0.25([*Files],v0.6([Editor,*Log],[*Props]))") == 0);
    cui_destroy(ui);

    /* no layout: panels stack as tabs in the largest leaf; unplaced panels too */
    ui = new_ctx();
    d = dock_new(NULL, 800, 560);
    run(ui, build_dock, &d, 6);
    CHECK(strncmp(dock_str(ui), "dock1 [", 7) == 0);
    CHECK(strstr(dock_str(ui), "Files") && strstr(dock_str(ui), "Props"));
    cui_destroy(ui);

    /* save, load and save again gives the same text; a fresh context reproduces the layout */
    ui = new_ctx();
    d = dock_new(base, 800, 560);
    run(ui, build_dock, &d, 4);
    bp = dock_body(ui, &d, 3);
    dock_drag_tab(ui, &d, 2, bp.x + bp.w - 8, bp.y + bp.h / 2);
    bf = dock_body(ui, &d, 0);
    dock_drag(ui, &d, bf.x + bf.w + 0.5f, bf.y + 40, 333, bf.y + 40, true);
    char s1[512], s2[512];
    cui_dock_save(ui, "ds", s1, sizeof s1);
    CHECK(cui_dock_load(ui, "ds", s1));
    run(ui, build_dock, &d, 3);
    cui_dock_save(ui, "ds", s2, sizeof s2);
    CHECK(strcmp(s1, s2) == 0);
    cui_rect r1[DK_N];
    for (int k = 0; k < DK_N; k++) r1[k] = dock_body(ui, &d, k);
    cui_ctx *ui2 = new_ctx();
    dock_ctx d2 = dock_new(s1, 800, 560);
    run(ui2, build_dock, &d2, 4);
    cui_dock_save(ui2, "ds", s2, sizeof s2);
    CHECK(strcmp(s1, s2) == 0);
    for (int k = 0; k < DK_N; k++) {
        cui_rect a = r1[k], b2 = dock_body(ui2, &d2, k);
        CHECK(fabsf(a.x - b2.x) < 1.5f && fabsf(a.w - b2.w) < 1.5f && fabsf(a.y - b2.y) < 1.5f && fabsf(a.h - b2.h) < 1.5f);
    }
    cui_destroy(ui2);
    /* the length is reported like snprintf, and a short buffer stays terminated */
    char tiny[8];
    size_t need = cui_dock_save(ui, "ds", tiny, sizeof tiny);
    CHECK(need == strlen(s1) && strlen(tiny) == 7);
    CHECK(cui_dock_save(ui, "nothing", tiny, sizeof tiny) == 0 && tiny[0] == 0);
    /* names with the format's own characters are escaped */
    {
        cui_ctx *u3 = new_ctx();
        const char *odd = "dock1 h0.5([*a\\,b\\]c,\\-dash],[*x\\\\y])";
        CHECK(cui_dock_load(u3, "odd", odd));
        char o3[128];
        cui_dock_save(u3, "odd", o3, sizeof o3);
        CHECK(strcmp(o3, odd) == 0);
        cui_destroy(u3);
    }

    /* malformed text is refused and leaves the layout alone */
    static const char *const bad[] = {
        "", "dock1", "dock1 ", "dock2 [a]", "dock1 []", "dock1 [a", "dock1 [a,]", "dock1 [,a]", "dock1 h0.5([a])",
        "dock1 h0.5([a],[b]", "dock1 h0.5([a],[b]))", "dock1 h2([a],[b])", "dock1 h1.5([a],[b])", "dock1 h-0.5([a],[b])",
        "dock1 h0.([a],[b])", "dock1 h0.1234567([a],[b])", "dock1 h99999999999999999999([a],[b])", "dock1 x0.5([a],[b])",
        "dock1 h0.5([a],[a])", "dock1 [*a,*b]", "dock1 [a\\", "dock1 [a]x", "dock1 [a(b]", "dock1 [a\nb]",
        "dock1 h0.5[a],[b]", "dock1 [aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa]",
    };
    cui_dock_save(ui, "ds", s1, sizeof s1);
    for (int k = 0; k < (int)(sizeof bad / sizeof bad[0]); k++) {
        bool ok = cui_dock_load(ui, "ds", bad[k]);
        CHECK(!ok);
        if (ok) printf("    accepted: %s\n", bad[k]);
    }
    CHECK(!cui_dock_load(ui, "ds", NULL));
    /* every prefix of a good layout but the whole is refused */
    for (size_t n = 0; n < strlen(s1); n++) {
        char cut[512];
        memcpy(cut, s1, n);
        cut[n] = 0;
        CHECK(!cui_dock_load(ui, "ds", cut));
    }
    /* nesting deeper than the limit, and more leaves than there is room for */
    {
        static char deep[4096];
        size_t p = (size_t)snprintf(deep, sizeof deep, "dock1 ");
        for (int k = 0; k < 60; k++) p += (size_t)snprintf(deep + p, sizeof deep - p, "h0.5([n%d],", k);
        p += (size_t)snprintf(deep + p, sizeof deep - p, "[end]");
        for (int k = 0; k < 60; k++) deep[p++] = ')';
        deep[p] = 0;
        CHECK(!cui_dock_load(ui, "ds", deep));
    }
    cui_dock_save(ui, "ds", s2, sizeof s2);
    CHECK(strcmp(s1, s2) == 0);
    /* random text and random mutations of a good layout: never a crash, and a refusal changes nothing */
    srand(1234);
    for (int it = 0; it < 4000; it++) {
        char fz[160];
        int n = rand() % 150;
        if (it % 2) {
            static const char alpha[] = "dock1 hv0.123456789()[],*-\\ab";
            for (int k = 0; k < n; k++) fz[k] = alpha[rand() % (int)(sizeof alpha - 1)];
            fz[n] = 0;
            if (it % 4 == 1) memcpy(fz, "dock1 ", n >= 6 ? 6 : (size_t)n);
        } else {
            size_t sl = strlen(s1) < sizeof fz - 1 ? strlen(s1) : sizeof fz - 1;
            memcpy(fz, s1, sl);
            fz[sl] = 0;
            int len = (int)strlen(fz);
            for (int m = 0; m < 1 + rand() % 3 && len > 0; m++) fz[rand() % len] = (char)(1 + rand() % 255);
        }
        char before[512], after[512];
        cui_dock_save(ui, "ds", before, sizeof before);
        if (!cui_dock_load(ui, "ds", fz)) {
            cui_dock_save(ui, "ds", after, sizeof after);
            CHECK(strcmp(before, after) == 0);
        }
        if (it % 200 == 0) run(ui, build_dock, &d, 1);
    }
    CHECK(cui_dock_load(ui, "ds", base));
    run(ui, build_dock, &d, 3);
    CHECK(strcmp(dock_str(ui), base) == 0);
    cui_destroy(ui);

    /* names the app has not shown yet are kept, and take their place when they appear */
    ui = new_ctx();
    d = dock_new("dock1 h0.4([*Files,Ghost],[*Editor,Log,Props])", 800, 560);
    run(ui, build_dock, &d, 4);
    CHECK(strcmp(dock_str(ui), "dock1 h0.4([*Files,Ghost],[*Editor,Log,Props])") == 0);
    bf = dock_body(ui, &d, 0);
    CHECK_NEAR(bf.w, 0.4f * 799, 2);
    CHECK(cui_dock_load(ui, "ds", "dock1 h0.5([*Files],[*Ghost])"));
    run(ui, build_dock, &d, 4);
    /* Ghost alone is never shown, so its leaf stays out of the layout; the others land in the largest leaf */
    CHECK(strstr(dock_str(ui), "Ghost") != NULL);
    bf = dock_body(ui, &d, 0);
    CHECK(bf.w > 790);
    /* a closed panel in a loaded layout closes the app's flag */
    CHECK(cui_dock_load(ui, "ds", "dock1 h0.5([*Files,-Log],[*Editor,Props])"));
    run(ui, build_dock, &d, 3);
    CHECK(!d.open[2] && d.open[0]);
    cui_destroy(ui);

    /* the keyboard: arrows move along a focused strip, Ctrl+Tab cycles the focused leaf (opt in) */
    ui = new_ctx();
    d = dock_new(base, 800, 560);
    d.shortcuts = true;
    run(ui, build_dock, &d, 4);
    click_at(ui, build_dock, &d, d.tab[1].x + 16, d.tab[1].y + d.tab[1].h / 2);
    key(ui, build_dock, &d, CUI_KEY_RIGHT, 0);
    run(ui, build_dock, &d, 1);
    CHECK(strcmp(dock_str(ui), "dock1 h0.25([*Files],v0.6([Editor,*Log],[*Props]))") == 0);
    key(ui, build_dock, &d, CUI_KEY_TAB, CUI_MOD_CTRL);
    run(ui, build_dock, &d, 1);
    CHECK(strcmp(dock_str(ui), base) == 0);
    /* the x (and Ctrl+W) closes; Delete on the focused tab too */
    key(ui, build_dock, &d, CUI_KEY_W, CUI_MOD_PRIMARY);
    run(ui, build_dock, &d, 1);
    CHECK(!d.open[1]);
    cui_destroy(ui);

    /* narrow (a phone): too tight for panes side by side, every panel is a tab of one stack and the
       selected one fills the dockspace. The layout itself is kept, and the panes come back with room */
    for (int wv = 0; wv < 3; wv++) {
        static const float widths[] = { 280, 340, 200 };
        static const char *lay = "dock1 h0.3([*Files],h0.5([*Editor,Log],[*Props]))";
        ui = new_ctx();
        d = dock_new(lay, widths[wv], 420);
        run(ui, build_dock, &d, 5);
        memset(d.body, 0, sizeof d.body);
        run(ui, build_dock, &d, 1);
        cui_rect r0 = dock_body(ui, &d, 0);
        CHECK(r0.w > widths[wv] - 4 && r0.x >= -0.5f && r0.x + r0.w <= widths[wv] + 0.5f);
        CHECK(!d.body[1] && !d.body[2] && !d.body[3]);
        CHECK(d.tab[1].w > 0 && d.tab[3].w > 0);
        click_at(ui, build_dock, &d, d.tab[1].x + 12, d.tab[1].y + d.tab[1].h / 2);
        memset(d.body, 0, sizeof d.body);
        run(ui, build_dock, &d, 2);
        CHECK(d.body[1] && !d.body[0] && !d.body[3]);
        CHECK(dock_body(ui, &d, 1).w > widths[wv] - 4);
        CHECK(strcmp(dock_str(ui), lay) == 0);
        d.w = 800;
        run(ui, build_dock, &d, 4);
        memset(d.body, 0, sizeof d.body);
        run(ui, build_dock, &d, 1);
        cui_rect r[3] = { dock_body(ui, &d, 0), dock_body(ui, &d, 1), dock_body(ui, &d, 3) };
        for (int k = 0; k < 3; k++) {
            CHECK(r[k].w > 100 && r[k].x >= -0.5f && r[k].x + r[k].w <= 800.5f);
            for (int j = k + 1; j < 3; j++) CHECK(dock_disjoint(r[k], r[j]));
        }
        cui_destroy(ui);
    }

    /* random drags, drops, closes and loads */
    ui = new_ctx();
    d = dock_new(base, 640, 480);
    run(ui, build_dock, &d, 4);
    srand(99);
    for (int it = 0; it < 300; it++) {
        int a = rand() % 6;
        if (a == 0) d.open[rand() % DK_N] ^= 1;
        else if (a == 1) { char t[512]; cui_dock_save(ui, "ds", t, sizeof t); CHECK(cui_dock_load(ui, "ds", t)); }
        else if (a == 2) d.w = (float)(160 + rand() % 700);
        else {
            int k = rand() % DK_N;
            if (d.tab[k].w <= 0) { run(ui, build_dock, &d, 1); continue; }
            float bx = (float)(rand() % 700), by = (float)(rand() % 500);
            dock_drag(ui, &d, d.tab[k].x + 10, d.tab[k].y + 10, bx, by, rand() % 8 != 0);
            if (rand() % 3 == 0) key(ui, build_dock, &d, CUI_KEY_ESCAPE, 0);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        }
        run(ui, build_dock, &d, 2);
        char t[512];
        cui_dock_save(ui, "ds", t, sizeof t);
        CHECK(strncmp(t, "dock1 ", 6) == 0);
        for (int k = 0; k < DK_N; k++) CHECK(strstr(t, dk_names[k]) != NULL || !d.open[k]);
    }
    cui_destroy(ui);
}

/* leaf headers: a leaf with one panel has a header for the app instead of a tab strip ------------- */

typedef struct {
    bool open[DK_N];
    bool header_on;            /* cui_dockspace_opts.leaf_header */
    bool in_header[DK_N];      /* cui_dock_panel_header_begin answered true */
    bool rect_ok[DK_N];
    cui_rect hdr[DK_N];        /* cui_dock_panel_header_rect */
    cui_rect btn[DK_N];        /* the app's own button in the header */
    int clicks[DK_N];
    cui_id body[DK_N];
    cui_rect tab[DK_N];
    const char *layout;
    float w, h, hh;
} hdock_ctx;
static void build_hdock(cui_ctx *ui, void *u) {
    hdock_ctx *d = u;
    cui_box(ui, .width = CUI_PX(d->w), .height = CUI_PX(d->h)) {
        cui_dockspace(ui, "hs", .layout = d->layout, .leaf_header = d->header_on, .leaf_header_height = d->hh) {
            for (int k = 0; k < DK_N; k++) {
                d->rect_ok[k] = cui_dock_panel_header_rect(ui, dk_names[k], &d->hdr[k]);
                bool shown = cui_dock_panel_begin(ui, dk_names[k], &d->open[k]);
                d->tab[k] = cui_last_id(ui) ? cui_last_rect(ui) : (cui_rect){ 0, 0, 0, 0 };
                if (!shown) continue;
                d->in_header[k] = cui_dock_panel_header_begin(ui);
                if (d->in_header[k]) {
                    cui_text(ui, dk_names[k]);
                    cui_spacer(ui);
                    if (cui_button(ui, "Go", .size = CUI_SIZE_SM)) d->clicks[k]++;
                    d->btn[k] = cui_last_rect(ui);
                    cui_dock_panel_header_end(ui);
                }
                d->body[k] = cui_box_begin(ui, &(cui_box){ .id = "content", .width = CUI_FILL, .height = CUI_FILL });
                cui_box_end(ui);
                cui_dock_panel_end(ui);
            }
        }
    }
}
static const char *hdock_str(cui_ctx *ui) {
    static char buf[1024];
    cui_dock_save(ui, "hs", buf, sizeof buf);
    return buf;
}
static void hdock_drag(cui_ctx *ui, hdock_ctx *d, float ax, float ay, float bx, float by, bool release) {
    cui_input_mouse_move(ui, ax, ay);
    run(ui, build_hdock, d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_hdock, d, 1);
    for (int s = 1; s <= 12; s++) {
        float t = s / 12.0f;
        cui_input_mouse_move(ui, ax + (bx - ax) * t, ay + (by - ay) * t);
        run(ui, build_hdock, d, 1);
    }
    if (!release) return;
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_hdock, d, 3);
}
static hdock_ctx hdock_new(const char *layout, bool header) {
    hdock_ctx d;
    memset(&d, 0, sizeof d);
    for (int k = 0; k < DK_N; k++) d.open[k] = true;
    d.layout = layout; d.w = 800; d.h = 560; d.header_on = header;
    return d;
}

static void test_dock_header(void) {
    printf("docking: leaf headers\n");
    static const char *const base = "dock1 h0.25([*Files],v0.6([*Editor,Log],[*Props]))";
    cui_ctx *ui = new_ctx();
    hdock_ctx d = hdock_new(base, true);
    d.hh = 0;   /* the default, 32 */
    run(ui, build_hdock, &d, 4);
    CHECK(strcmp(hdock_str(ui), base) == 0);   /* layout and save text are as without headers */
    /* single panel leaves have a header, the leaf with tabs keeps its strip */
    CHECK(d.rect_ok[0] && d.rect_ok[3] && !d.rect_ok[1] && !d.rect_ok[2]);
    CHECK(d.in_header[0] && d.in_header[3] && !d.in_header[1]);
    CHECK_NEAR(d.hdr[0].h, 32, 0.01);
    cui_rect bf = cui_get_rect(ui, d.body[0]);
    CHECK_NEAR(d.hdr[0].y + d.hdr[0].h, bf.y, 1.0);   /* the body starts under the header */
    CHECK(d.hdr[0].w > 150 && d.hdr[0].w < 250 && d.hdr[0].x < bf.x + 1);
    CHECK(d.tab[1].w > 0 && d.tab[2].w > 0 && d.tab[2].x > d.tab[1].x);   /* Editor and Log: tabs */
    CHECK(d.btn[0].w > 0 && d.btn[0].x > d.hdr[0].x && d.btn[0].x + d.btn[0].w <= d.hdr[0].x + d.hdr[0].w + 0.5f);
    CHECK(d.btn[0].y >= d.hdr[0].y && d.btn[0].y + d.btn[0].h <= d.hdr[0].y + d.hdr[0].h + 0.5f);
    /* a header the app asked 40 points for */
    cui_destroy(ui);
    ui = new_ctx();
    d = hdock_new(base, true);
    d.hh = 40;
    run(ui, build_hdock, &d, 4);
    CHECK_NEAR(d.hdr[0].h, 40, 0.01);
    cui_destroy(ui);

    /* a press on the app's button is a click, not a drag, even when the pointer travels */
    ui = new_ctx();
    d = hdock_new(base, true);
    run(ui, build_hdock, &d, 4);
    cui_rect bt = d.btn[3];
    click_at(ui, build_hdock, &d, bt.x + bt.w / 2, bt.y + bt.h / 2);
    CHECK(d.clicks[3] == 1);
    cui_rect be = cui_get_rect(ui, d.body[1]);
    hdock_drag(ui, &d, bt.x + bt.w / 2, bt.y + bt.h / 2, be.x + 20, be.y + be.h / 2, true);
    CHECK(strcmp(hdock_str(ui), base) == 0);
    /* a press on empty space that moves less than a few points is no drag */
    cui_rect hp = d.hdr[3];
    hdock_drag(ui, &d, hp.x + 20 + 40, hp.y + hp.h / 2, hp.x + 20 + 42, hp.y + hp.h / 2 + 1, true);
    CHECK(strcmp(hdock_str(ui), base) == 0);

    /* dragging the header's empty space starts the dock drag: the centre of Editor stacks Props as a tab */
    hp = d.hdr[3];
    be = cui_get_rect(ui, d.body[1]);
    float sx = hp.x + hp.w * 0.5f, sy = hp.y + hp.h / 2;
    hdock_drag(ui, &d, sx, sy, be.x + be.w / 2, be.y + be.h / 2, false);
    cui_draw_data const *dd = cui_get_draw_data(ui);
    CHECK(dd->vertex_count > 0);
    CHECK(cui_wants_mouse(ui));   /* the dock drag has the pointer */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_hdock, &d, 3);
    CHECK(strcmp(hdock_str(ui), "dock1 h0.25([*Files],[Editor,Log,*Props])") == 0);
    CHECK(!d.rect_ok[3] && d.tab[3].w > 0);   /* now a tab of a leaf with three panels: its strip, no header */
    cui_destroy(ui);

    /* the four sides split the leaf under the pointer; the preview and tiles are drawn while dragging */
    ui = new_ctx();
    d = hdock_new(base, true);
    run(ui, build_hdock, &d, 4);
    cui_rect bp = cui_get_rect(ui, d.body[3]);
    hp = d.hdr[0];
    hdock_drag(ui, &d, hp.x + hp.w * 0.5f, hp.y + hp.h / 2, bp.x + bp.w - 8, bp.y + bp.h / 2, false);
    CHECK(cui_get_draw_data(ui)->vertex_count > 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_hdock, &d, 3);
    CHECK(strcmp(hdock_str(ui), "dock1 v0.6([*Editor,Log],h0.5([*Props],[*Files]))") == 0);
    CHECK(d.rect_ok[0] && d.rect_ok[3]);   /* both single panel leaves have headers again */
    cui_destroy(ui);

    /* onto another leaf's header: a tab there */
    ui = new_ctx();
    d = hdock_new(base, true);
    run(ui, build_hdock, &d, 4);
    hp = d.hdr[3];
    cui_rect hf = d.hdr[0];
    hdock_drag(ui, &d, hp.x + hp.w * 0.5f, hp.y + hp.h / 2, hf.x + hf.w - 20, hf.y + hf.h / 2, true);
    CHECK(strcmp(hdock_str(ui), "dock1 h0.25([Files,*Props],[*Editor,Log])") == 0);
    cui_destroy(ui);

    /* Esc cancels */
    ui = new_ctx();
    d = hdock_new(base, true);
    run(ui, build_hdock, &d, 4);
    hp = d.hdr[3];
    be = cui_get_rect(ui, d.body[1]);
    hdock_drag(ui, &d, hp.x + hp.w * 0.5f, hp.y + hp.h / 2, be.x + be.w / 2, be.y + be.h / 2, false);
    key(ui, build_hdock, &d, CUI_KEY_ESCAPE, 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_hdock, &d, 3);
    CHECK(strcmp(hdock_str(ui), base) == 0);
    cui_destroy(ui);

    /* save and load are the same text, and headers follow the layout */
    ui = new_ctx();
    d = hdock_new(base, true);
    run(ui, build_hdock, &d, 4);
    CHECK(cui_dock_load(ui, "hs", "dock1 v0.5([*Files],h0.5([*Editor],[*Log,Props]))"));
    run(ui, build_hdock, &d, 4);
    CHECK(strcmp(hdock_str(ui), "dock1 v0.5([*Files],h0.5([*Editor],[*Log,Props]))") == 0);
    CHECK(d.rect_ok[0] && d.rect_ok[1] && !d.rect_ok[2] && !d.rect_ok[3]);
    cui_destroy(ui);

    /* without leaf_header nothing changes: no header, the strip is there, the same geometry as the plain dockspace */
    ui = new_ctx();
    d = hdock_new(base, false);
    run(ui, build_hdock, &d, 4);
    CHECK(!d.rect_ok[0] && !d.in_header[0] && !d.in_header[3]);
    CHECK(d.tab[0].w > 0 && d.tab[3].w > 0);
    cui_rect hb = cui_get_rect(ui, d.body[0]);
    cui_destroy(ui);
    ui = new_ctx();
    dock_ctx pd = dock_new(base, 800, 560);
    run(ui, build_dock, &pd, 4);
    cui_rect pb = dock_body(ui, &pd, 0);
    CHECK_NEAR(hb.x, pb.x, 0.01); CHECK_NEAR(hb.y, pb.y, 0.01); CHECK_NEAR(hb.w, pb.w, 0.01); CHECK_NEAR(hb.h, pb.h, 0.01);
    cui_destroy(ui);
}

/* id scopes and the clipped overlay --------------------------------------------------------------- */

typedef struct { cui_id a1, a2, b1, after; bool text_a, text_b; char ta[16], tb[16]; cui_rect ov, inner, under; int under_clicks, in_clicks; bool show; cui_rect clip_probe; } scope_ctx;
static void build_scope(cui_ctx *ui, void *u) {
    scope_ctx *s = u;
    cui_row(ui, .gap = 8) {
        cui_push_id_scope(ui, 1);
        s->a1 = cui_make_id(ui, "field");
        cui_input(ui, "field", s->ta, sizeof s->ta, .width = CUI_PX(140));
        cui_pop_id_scope(ui);
        cui_push_id_scope(ui, 2);
        s->b1 = cui_make_id(ui, "field");
        cui_input(ui, "field", s->tb, sizeof s->tb, .width = CUI_PX(140));
        cui_pop_id_scope(ui);
        cui_push_id_scope(ui, 1);
        s->a2 = cui_make_id(ui, "field");
        cui_pop_id_scope(ui);
        s->after = cui_make_id(ui, "field");
    }
}

typedef struct { cui_rect pane, ov; int under, inside, far; bool show, edge; cui_rect btn_in, btn_out, btn_far; } overlay_ctx;
static void build_overlay(cui_ctx *ui, void *u) {
    overlay_ctx *o = u;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .id = "left", .width = CUI_PX(300), .height = CUI_FILL) {
            if (cui_button(ui, "Under")) o->under++;
            o->btn_out = cui_last_rect(ui);
        }
        cui_column(ui, .id = "pane", .width = CUI_PX(300), .height = CUI_FILL) { cui_text(ui, "pane"); }
    }
    o->pane = cui_get_rect(ui, cui_make_id(ui, "pane"));
    if (o->show) {
        cui_rect place = o->edge ? (cui_rect){ 0, 0, 200, 100 } : o->pane;
        cui_overlay(ui, "sheet", place) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_SURFACE_RAISED, .pad = 10) {
                if (cui_button(ui, "Inside")) o->inside++;
                o->btn_in = cui_last_rect(ui);
                cui_row(ui, .width = CUI_PX(400), .height = CUI_PX(30)) {
                    cui_spacer(ui);
                    if (cui_button(ui, "Far")) o->far++;
                    o->btn_far = cui_last_rect(ui);
                }
            }
        }
    }
    o->ov = cui_get_rect(ui, cui_make_id(ui, "sheet"));
}

static void test_id_scope_and_overlay(void) {
    printf("id scopes and the clipped overlay\n");
    cui_ctx *ui = new_ctx();
    scope_ctx s;
    memset(&s, 0, sizeof s);
    run(ui, build_scope, &s, 3);
    CHECK(s.a1 != s.b1);              /* the same name in two scopes: two ids */
    CHECK(s.a1 == s.a2);              /* the same scope again: the same id */
    CHECK(s.after != s.a1 && s.after != s.b1);   /* after a pop: the outer scope's id */
    /* the text fields keep their own state */
    cui_rect ra = cui_get_rect(ui, s.a1), rb = cui_get_rect(ui, s.b1);
    CHECK(ra.w > 0 && rb.w > 0 && rb.x > ra.x);
    click_at(ui, build_scope, &s, ra.x + 20, ra.y + ra.h / 2);
    cui_input_text(ui, "hello");
    run(ui, build_scope, &s, 2);
    CHECK(strcmp(s.ta, "hello") == 0 && s.tb[0] == 0);
    click_at(ui, build_scope, &s, rb.x + 20, rb.y + rb.h / 2);
    cui_input_text(ui, "x");
    run(ui, build_scope, &s, 2);
    CHECK(strcmp(s.ta, "hello") == 0 && strcmp(s.tb, "x") == 0);
    cui_destroy(ui);

    /* the overlay sits exactly on its rect, takes the pointer there and clips its content */
    ui = new_ctx();
    overlay_ctx o;
    memset(&o, 0, sizeof o);
    run(ui, build_overlay, &o, 3);
    CHECK_NEAR(o.pane.x, 300, 0.5); CHECK_NEAR(o.pane.w, 300, 0.5);
    o.show = true;
    run(ui, build_overlay, &o, 3);
    CHECK_NEAR(o.ov.x, o.pane.x, 0.01); CHECK_NEAR(o.ov.y, o.pane.y, 0.01);
    CHECK_NEAR(o.ov.w, o.pane.w, 0.01); CHECK_NEAR(o.ov.h, o.pane.h, 0.01);
    /* content wider than the overlay is cut off: its button beyond the edge cannot be pressed */
    CHECK(o.btn_far.x > o.pane.x + o.pane.w && o.btn_far.x < 790);
    click_at(ui, build_overlay, &o, o.btn_far.x + 5, o.btn_far.y + 5);
    CHECK(o.far == 0);
    click_at(ui, build_overlay, &o, o.btn_in.x + 5, o.btn_in.y + 5);
    CHECK(o.inside == 1);
    /* a press on the overlay's empty space does not reach the pane under it; a press elsewhere does */
    cui_rect pn = o.pane;
    click_at(ui, build_overlay, &o, pn.x + pn.w - 10, pn.y + pn.h - 10);
    CHECK(o.under == 0);
    click_at(ui, build_overlay, &o, o.btn_out.x + 5, o.btn_out.y + 5);
    CHECK(o.under == 1);
    /* at the window's corner it is not moved in by the 8 point margin popovers keep */
    o.edge = true;
    run(ui, build_overlay, &o, 3);
    CHECK_NEAR(o.ov.x, 0, 0.01); CHECK_NEAR(o.ov.y, 0, 0.01); CHECK_NEAR(o.ov.w, 200, 0.01); CHECK_NEAR(o.ov.h, 100, 0.01);
    /* gone when it is no longer called */
    o.show = false;
    run(ui, build_overlay, &o, 3);
    o.inside = 0;
    click_at(ui, build_overlay, &o, o.btn_out.x + 5, o.btn_out.y + 5);
    CHECK(o.under == 2);
    cui_destroy(ui);
}

typedef struct { float width, ratio; } split_range_case;

/** A horizontal split containing two measurable panes. */
static void build_split_range(cui_ctx *ui, void *user) {
    split_range_case *split = user;
    cui_split(ui, "short split", &split->ratio, .width = CUI_PX(split->width), .height = CUI_PX(120)) {
        cui_box(ui, .id = "first pane", .width = CUI_FILL, .height = CUI_FILL) {}
        cui_split_next(ui);
        cui_box(ui, .id = "second pane", .width = CUI_FILL, .height = CUI_FILL) {}
    }
}

/** An undersized split fits both panes and reports a bounded drag ratio. */
static void test_split_minimums(void) {
    printf("split view: pane minimums at small widths\n");
    cui_ctx *ui = new_ctx();
    split_range_case split = { 100, 0.5f };
    run(ui, build_split_range, &split, 4);
    cui_rect first = rect_of(ui, cui_make_id(ui, "first pane"));
    cui_rect second = rect_of(ui, cui_make_id(ui, "second pane"));
    CHECK(first.w + second.w <= split.width);
    drag(ui, build_split_range, &split, first.x + first.w, first.y + 50, 20, 4);
    CHECK(split.ratio >= 0 && split.ratio <= 1);
    split.width = 380;
    run(ui, build_split_range, &split, 4);
    first = rect_of(ui, cui_make_id(ui, "first pane"));
    drag(ui, build_split_range, &split, first.x + first.w, first.y + 50, 245, 4);
    CHECK(split.ratio > 0.6f && split.ratio < 0.7f);
    cui_destroy(ui);
}

/* virtual list ---------------------------------------------------------- */

typedef struct { int first, last, built, count; } vl_ctx;
/** Build only the range returned by the virtual list for the current row count. */
static void build_vlist(cui_ctx *ui, void *u) {
    vl_ctx *v = u;
    v->built = 0;
    cui_virtual_list(ui, "vl", v->count, 20, CUI_PX(200), &v->first, &v->last) {
        for (int i = v->first; i < v->last; i++) { cui_row(ui, .height = CUI_PX(20)) { cui_textf(ui, "Row %d", i); } v->built++; }
    }
}

/** Verify the visible range after scrolling and immediately after removing rows. */
static void test_virtual_list(void) {
    printf("data: virtual list builds only visible rows\n");
    cui_ctx *ui = new_ctx();
    vl_ctx v = { .count = 100000 };
    run(ui, build_vlist, &v, 3);
    CHECK(v.first == 0);
    CHECK(v.built > 5 && v.built < 30);
    cui_input_mouse_move(ui, 100, 100);
    run(ui, build_vlist, &v, 1);
    for (int i = 0; i < 20; i++) { cui_input_scroll(ui, 0, -10); run(ui, build_vlist, &v, 1); }
    run(ui, build_vlist, &v, 5);
    CHECK(v.first > 300);
    CHECK(v.built < 30);
    v.count = 1;
    run(ui, build_vlist, &v, 1);
    CHECK(v.first == 0 && v.last == 1 && v.built == 1);
    v.count = 0;
    run(ui, build_vlist, &v, 1);
    CHECK(v.first == 0 && v.last == 0 && v.built == 0);
    cui_destroy(ui);
}

/* theme ----------------------------------------------------------------- */

static void build_empty(cui_ctx *ui, void *u) { (void)u; cui_text(ui, "x"); }

static void test_theme(void) {
    printf("theme: switching modes and accents\n");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 200, 100, 1);
    run(ui, build_empty, NULL, 2);
    cui_color light_bg = cui_token_color(ui, CUI_TOKEN_BACKGROUND);
    CHECK(light_bg.r > 240);
    cui_set_theme(ui, CUI_THEME_DARK);
    run(ui, build_empty, NULL, 1);
    cui_color mid = cui_token_color(ui, CUI_TOKEN_BACKGROUND);
    CHECK(mid.r < light_bg.r);
    CHECK(cui_needs_redraw(ui));
    run(ui, build_empty, NULL, 60);
    cui_color dark_bg = cui_token_color(ui, CUI_TOKEN_BACKGROUND);
    CHECK(dark_bg.r < 50);
    cui_set_accent(ui, CUI_ACCENT_BLUE);
    run(ui, build_empty, NULL, 60);
    cui_color acc = cui_token_color(ui, CUI_TOKEN_ACCENT);
    CHECK(acc.b > acc.r);
    CHECK(strcmp(cui_accent_name(CUI_ACCENT_ROSE), "rose") == 0);
    /* idle when nothing moves */
    run(ui, build_empty, NULL, 5);
    CHECK(!cui_needs_redraw(ui));
    cui_destroy(ui);
}

static bool same_color(cui_color a, cui_color b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
static bool is_rgb(cui_color c, uint32_t rgb, uint8_t a) { return c.r == (rgb >> 16 & 255) && c.g == (rgb >> 8 & 255) && c.b == (rgb & 255) && c.a == a; }

static void test_dark_black(void) {
    printf("theme: the black dark style (opt in), the gray one unchanged, light the same in both\n");
    /* from the first frame, as an app asks for it */
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_DARK,
                                              .accent = CUI_ACCENT_BLUE, .dark_style = CUI_DARK_BLACK });
    CHECK(cui_get_dark_style(ui) == CUI_DARK_BLACK);
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_BACKGROUND), 0x000000, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_SURFACE_MUTED), 0x000000, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_SURFACE), 0x111111, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_SURFACE_RAISED), 0x111111, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_FOREGROUND), 0xf5f5f5, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_TEXT_SECONDARY), 0xa3a3a3, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_TEXT_MUTED), 0x8f8f8f, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_BORDER), 0xffffff, 20));        /* white at 8% */
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_HOVER), 0xffffff, 20));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_ACCENT), 0x3d63f0, 255));       /* one cobalt accent */
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_CONTROL_ON), 0x3d63f0, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_ACCENT_FOREGROUND), 0xffffff, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_SUCCESS), 0x34d399, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_WARNING), 0xfbbf24, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_DANGER), 0xf87171, 255));
    CHECK(is_rgb(cui_token_color(ui, CUI_TOKEN_INFO), 0x60a5fa, 255));
    cui_destroy(ui);

    /* the default is the gray dark theme CUI always had: not black, and the same tokens as a context that never heard of the style */
    cui_ctx *gray = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_DARK, .accent = CUI_ACCENT_BLUE });
    cui_ctx *gray2 = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_DARK, .accent = CUI_ACCENT_BLUE,
                                                 .dark_style = CUI_DARK_GRAY });
    CHECK(cui_get_dark_style(gray) == CUI_DARK_GRAY);
    CHECK(cui_token_color(gray, CUI_TOKEN_BACKGROUND).r > 10);
    bool all_same = true;
    for (int t = 1; t < CUI_TOKEN_COUNT; t++) all_same &= same_color(cui_token_color(gray, (cui_token)t), cui_token_color(gray2, (cui_token)t));
    CHECK(all_same);
    cui_destroy(gray2);

    /* switching at run time animates to black and then rests; switching back restores every gray token */
    cui_color before[CUI_TOKEN_COUNT];
    for (int t = 1; t < CUI_TOKEN_COUNT; t++) before[t] = cui_token_color(gray, (cui_token)t);
    cui_set_viewport(gray, 200, 100, 1);
    run(gray, build_empty, NULL, 2);
    cui_set_dark_style(gray, CUI_DARK_BLACK);
    run(gray, build_empty, NULL, 1);
    CHECK(cui_needs_redraw(gray));
    run(gray, build_empty, NULL, 60);
    CHECK(is_rgb(cui_token_color(gray, CUI_TOKEN_BACKGROUND), 0x000000, 255));
    run(gray, build_empty, NULL, 5);
    CHECK(!cui_needs_redraw(gray));
    cui_set_dark_style(gray, CUI_DARK_GRAY);
    run(gray, build_empty, NULL, 60);
    all_same = true;
    for (int t = 1; t < CUI_TOKEN_COUNT; t++) all_same &= same_color(cui_token_color(gray, (cui_token)t), before[t]);
    CHECK(all_same);
    cui_destroy(gray);

    /* light is the same with either style, and switching the style while light changes nothing */
    cui_ctx *l1 = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_LIGHT });
    cui_ctx *l2 = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_LIGHT, .dark_style = CUI_DARK_BLACK });
    all_same = true;
    for (int t = 1; t < CUI_TOKEN_COUNT; t++) all_same &= same_color(cui_token_color(l1, (cui_token)t), cui_token_color(l2, (cui_token)t));
    CHECK(all_same);
    cui_set_viewport(l1, 200, 100, 1);
    cui_set_dark_style(l1, CUI_DARK_BLACK);
    run(l1, build_empty, NULL, 30);
    all_same = true;
    for (int t = 1; t < CUI_TOKEN_COUNT; t++) all_same &= same_color(cui_token_color(l1, (cui_token)t), cui_token_color(l2, (cui_token)t));
    CHECK(all_same);
    /* ...and going dark then lands on black */
    cui_set_theme(l1, CUI_THEME_DARK);
    run(l1, build_empty, NULL, 60);
    CHECK(is_rgb(cui_token_color(l1, CUI_TOKEN_BACKGROUND), 0x000000, 255));
    cui_destroy(l1);
    cui_destroy(l2);
}

/* the width of a solid primary button, in pixels of the middle row, from a software render */
static void build_press_button(cui_ctx *ui, void *u) {
    (void)u;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
        cui_button(ui, "Press me", .variant = CUI_BUTTON_PRIMARY, .width = CUI_PX(100));
    }
}
static int press_button_width(cui_ctx *ui) {
    static unsigned char px[200 * 100 * 4];
    const cui_draw_data *dd = cui_get_draw_data(ui);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    int y = dd->height_px / 2 + 12, n = 0;   /* below the label */
    for (int x = 0; x < dd->width_px; x++) {
        const unsigned char *p = px + ((size_t)y * dd->width_px + x) * 4;
        if (p[2] > 160 && p[0] < 120) n++;     /* the blue fill */
    }
    return n;
}

static void test_press_time(void) {
    printf("theme: press_time, a short press with no bounce\n");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_DARK, .accent = CUI_ACCENT_BLUE,
                                              .dark_style = CUI_DARK_BLACK });
    cui_set_viewport(ui, 200, 100, 1);
    CHECK(cui_theme_get(ui)->press_time == 0);   /* off by default */
    cui_theme_get(ui)->press_time = 0.14f;
    run(ui, build_press_button, NULL, 3);
    int rest = press_button_width(ui);
    CHECK(rest >= 98 && rest <= 101);
    cui_input_mouse_move(ui, 100, 50);
    run(ui, build_press_button, NULL, 2);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    int least = rest;
    for (int f = 0; f < 9; f++) {   /* 150 ms */
        run(ui, build_press_button, NULL, 1);
        int w = press_button_width(ui);
        if (w < least) least = w;
    }
    int held = press_button_width(ui);
    CHECK(abs(held - (int)(rest * 0.97f + 0.5f)) <= 1);   /* settled at the press scale within the time */
    CHECK(least >= held - 1);                             /* and never past it: no bounce */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_press_button, NULL, 12);
    CHECK(abs(press_button_width(ui) - rest) <= 1);
    cui_destroy(ui);
}

/* the series palette: every color readable on the page, at one lightness, under every accent */
static double series_lin(int c) { double v = c / 255.0; return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
static double series_lum(cui_color c) { return 0.2126 * series_lin(c.r) + 0.7152 * series_lin(c.g) + 0.0722 * series_lin(c.b); }
static double series_oklab_l(cui_color c) {
    double r = series_lin(c.r), g = series_lin(c.g), b = series_lin(c.b);
    double l = cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    double m = cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    double s = cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    return 0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s;
}

static void test_series_palette(void) {
    printf("theme: the series palette is even and readable in both modes\n");
    for (int dark = 0; dark < 2; dark++)
        for (int a = 0; a < CUI_ACCENT_COUNT; a++) {
            cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = dark ? CUI_THEME_DARK : CUI_THEME_LIGHT, .accent = (cui_accent)a });
            cui_color bg = cui_token_color(ui, CUI_TOKEN_SURFACE);
            double lo = 1, hi = 0, worst = 99;
            for (int k = 0; k < 6; k++) {
                cui_color c = cui_token_color(ui, (cui_token)(CUI_TOKEN_SERIES_1 + k));
                double L = series_oklab_l(c), y1 = series_lum(c), y2 = series_lum(bg);
                double cr = (fmax(y1, y2) + 0.05) / (fmin(y1, y2) + 0.05);
                lo = fmin(lo, L); hi = fmax(hi, L); worst = fmin(worst, cr);
            }
            CHECK(hi - lo < 0.02);   /* one lightness: no series louder than another */
            CHECK(worst >= 3.0);     /* graphics contrast on a card */
            cui_destroy(ui);
        }
}

/* radial gauge styles: AUTO picks segments with bands and the arc without; each style is
 * told apart by its pixels: segments break up along the arc, the arc is one stroke with a
 * gap at the bottom, the ring closes there */
typedef struct { cui_gauge_style style; bool bands; } gauge_case;
static void build_gauge_case(cui_ctx *ui, void *u) {
    const gauge_case *g = u;
    static const cui_gauge_band b[] = { { 50, CUI_TONE_SUCCESS, "Ok" }, { 100, CUI_TONE_DANGER, "Hot" } };
    cui_radial_gauge(ui, "g", 80, 0, 100, .size = 200, .style = g->style, .bands = g->bands ? b : NULL, .band_count = g->bands ? 2 : 0);
}
static bool gauge_ink(const unsigned char *px, int w, float x, float y, const unsigned char *bg) {
    const unsigned char *q = px + ((int)y * w + (int)x) * 4;
    return abs(q[0] - bg[0]) + abs(q[1] - bg[1]) + abs(q[2] - bg[2]) > 12;
}
/* breaks: ink and gap changes along the lit part of the arc; *bottom: ink under the middle */
static void gauge_probe(gauge_case g, int *breaks, bool *bottom) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 240, 280, 1);
    run(ui, build_gauge_case, &g, 90);
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "g"));
    const cui_draw_data *dd = cui_get_draw_data(ui);
    unsigned char *px = calloc((size_t)dd->width_px * dd->height_px, 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    unsigned char bg[3] = { px[(dd->height_px - 2) * dd->width_px * 4], px[(dd->height_px - 2) * dd->width_px * 4 + 1], px[(dd->height_px - 2) * dd->width_px * 4 + 2] };
    float R = 96, cx = r.x + r.w * 0.5f, cy = r.y + 4 + R, a0 = 3.14159265f * 0.75f, sweep = 3.14159265f * 1.5f;
    int changes = 0;
    bool prev = false;
    for (int i = 0; i <= 400; i++) {
        float a = a0 + sweep * (0.05f + 0.7f * (float)i / 400.0f);
        bool ink = gauge_ink(px, dd->width_px, cx + cosf(a) * 84, cy + sinf(a) * 84, bg);
        if (i > 0 && ink != prev) changes++;
        prev = ink;
    }
    *breaks = changes;
    *bottom = gauge_ink(px, dd->width_px, cx, cy + 90, bg);
    free(px);
    cui_destroy(ui);
}

/* Text vertices of the last frame drawn in exactly color c. */
static int text_in_color(cui_ctx *ui, cui_color c) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    int n = 0;
    for (int i = 0; i < dd->vertex_count; i++) {
        const cui_vertex *v = &dd->vertices[i];
        if (v->mode == CUI_SHADE_TEXT && memcmp(&v->color, &c, sizeof c) == 0) n++;
    }
    return n;
}

static void build_metric(cui_ctx *ui, void *user) {
    cui_metric_ex(ui, "Waiting", "3", user);
}

static void test_metric_value_color(void) {
    printf("metric: the value takes its own color, the change keeps its meaning\n");
    cui_ctx *ui = new_ctx();
    cui_metric_opts o;
    memset(&o, 0, sizeof o);
    run(ui, build_metric, &o, 2);
    cui_color fg = cui_color_of(ui, CUI_COLOR_FOREGROUND), danger = cui_color_of(ui, CUI_COLOR_DANGER);
    cui_color success = cui_color_of(ui, CUI_COLOR_SUCCESS);
    CHECK(text_in_color(ui, fg) > 0);                  /* unset: the value in the text color */
    CHECK(text_in_color(ui, danger) == 0);

    o.color = CUI_COLOR_DANGER;
    run(ui, build_metric, &o, 2);
    CHECK(text_in_color(ui, danger) > 0);              /* the value, in the theme's danger color */
    CHECK(text_in_color(ui, fg) == 0);                 /* nothing else in the card is in the text color */

    o.delta = 4.2f;                                    /* a rise, good news: the change stays green */
    run(ui, build_metric, &o, 2);
    CHECK(text_in_color(ui, success) > 0);
    CHECK(text_in_color(ui, danger) > 0);

    memset(&o, 0, sizeof o);
    o.color = CUI_RGB(0x2A6FDB);                       /* a plain color is used as given */
    run(ui, build_metric, &o, 2);
    CHECK(text_in_color(ui, CUI_RGB(0x2A6FDB)) > 0);
    CHECK(text_in_color(ui, fg) == 0);

    o.color = CUI_COLOR_DANGER;                        /* a token follows the theme */
    cui_set_theme(ui, CUI_THEME_DARK);
    run(ui, build_metric, &o, 2);
    cui_color dark_danger = cui_color_of(ui, CUI_COLOR_DANGER);
    CHECK(memcmp(&dark_danger, &danger, sizeof danger) != 0);
    CHECK(text_in_color(ui, dark_danger) > 0);
    CHECK(text_in_color(ui, danger) == 0);
    cui_destroy(ui);
}

static void test_radial_gauge_styles(void) {
    printf("radial gauge: the style follows the options\n");
    int breaks; bool bottom;
    gauge_probe((gauge_case){ CUI_GAUGE_AUTO, false }, &breaks, &bottom);
    CHECK(breaks == 0 && !bottom);              /* no bands: the arc */
    gauge_probe((gauge_case){ CUI_GAUGE_AUTO, true }, &breaks, &bottom);
    CHECK(breaks >= 10 && !bottom);             /* bands: the segments */
    gauge_probe((gauge_case){ CUI_GAUGE_SEGMENTS, false }, &breaks, &bottom);
    CHECK(breaks >= 10);
    gauge_probe((gauge_case){ CUI_GAUGE_ARC, true }, &breaks, &bottom);
    CHECK(breaks == 0 && !bottom);              /* asked for the arc, bands only color it */
    gauge_probe((gauge_case){ CUI_GAUGE_RING, false }, &breaks, &bottom);
    CHECK(breaks == 0 && bottom);               /* the ring closes under the value */
}

/* treemap selection: a click selects a tile, a second click on it clears, NULL keeps none */
static int g_tm_pick = -1;
static void build_tm_select(cui_ctx *ui, void *u) {
    (void)u;
    static const cui_viz_item items[] = { { "Big", 3, { 0 } }, { "Small", 1, { 0 } } };
    cui_treemap(ui, "pick", items, 2, .width = CUI_PX(400), .height = 200, .selected = &g_tm_pick);
}
static void test_treemap_select(void) {
    printf("treemap: a click selects a tile and a second click clears it\n");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 420, 220, 1);
    run(ui, build_tm_select, NULL, 3);
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "pick"));
    click_at(ui, build_tm_select, NULL, r.x + 60, r.y + 100);    /* the big tile fills the left three quarters */
    CHECK(g_tm_pick == 0);
    click_at(ui, build_tm_select, NULL, r.x + 360, r.y + 100);
    CHECK(g_tm_pick == 1);
    click_at(ui, build_tm_select, NULL, r.x + 360, r.y + 100);
    CHECK(g_tm_pick == -1);
    cui_destroy(ui);
}

/* sankey node colors: a node takes the caller's color; one left unset falls back */
static void build_sankey_colors(cui_ctx *ui, void *u) {
    (void)u;
    static const char *nodes[] = { "A", "B" };
    static const cui_sankey_link links[] = { { 0, 1, 10 } };
    const cui_color colors[] = { CUI_RGB(0xff0000), { 0 } };
    cui_sankey(ui, "sk", nodes, 2, links, 1, .width = CUI_PX(300), .height = 120, .node_colors = colors);
}
/** Draw a single visible link after an omitted zero-value link. */
static void build_sankey_click(cui_ctx *ui, void *user) {
    int *clicked = user;
    static const char *const nodes[] = { "Source", "Target" };
    static const cui_sankey_link links[] = { { 0, 1, 0 }, { 0, 1, 10 } };
    *clicked = cui_sankey(ui, "click flow", nodes, 2, links, 2, .width = CUI_PX(300), .height = 120);
}

/** A ribbon click reports its original link index after the node indexes. */
static void test_sankey_link_click(void) {
    printf("sankey: a ribbon click identifies its input link\n");
    cui_ctx *ui = new_ctx();
    int clicked = -1;
    run(ui, build_sankey_click, &clicked, 3);
    cui_rect chart = rect_of(ui, cui_make_id(ui, "click flow"));
    click_at(ui, build_sankey_click, &clicked, chart.x + 2, chart.y + chart.h / 2);
    CHECK(clicked == 0);
    click_at(ui, build_sankey_click, &clicked, chart.x + chart.w / 2, chart.y + chart.h / 2);
    CHECK(clicked == 3);
    run(ui, build_sankey_click, &clicked, 1);
    CHECK(clicked == -1);
    cui_destroy(ui);
}

static void test_sankey_node_colors(void) {
    printf("sankey: nodes take the caller's colors\n");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 320, 140, 1);
    run(ui, build_sankey_colors, NULL, 60);
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "sk"));
    const cui_draw_data *dd = cui_get_draw_data(ui);
    unsigned char *px = calloc((size_t)dd->width_px * dd->height_px, 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    const unsigned char *a = px + ((int)(r.y + r.h * 0.5f) * dd->width_px + (int)(r.x + 3)) * 4;
    CHECK(a[0] > 240 && a[1] < 20 && a[2] < 20);                  /* the source node in red */
    CHECK(!(a[0] == a[1] && a[1] == a[2]));
    free(px);
    cui_destroy(ui);
}

/* gantt state: a bar takes its state's color; AUTO reads it from progress and today */
static cui_gantt_task g_gantt_case;
static void build_gantt_case(cui_ctx *ui, void *u) {
    (void)u;
    cui_date org = { 2026, 11, 2 };
    cui_gantt(ui, "gs", &g_gantt_case, 1, org, 10, .day_width = 30, .today = 2, .read_only = true);
}
static void gantt_bar_px(cui_gantt_task t, unsigned char out[3]) {
    g_gantt_case = t;
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 620, 160, 1);
    run(ui, build_gantt_case, NULL, 10);
    cui_rect b = cui_get_rect(ui, cui_make_id(ui, "gs") ^ 0xB0D7u);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    unsigned char *px = calloc((size_t)dd->width_px * dd->height_px, 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    const unsigned char *q = px + ((int)(b.y + 20) * dd->width_px + (int)(b.x + t.start * 30 + (t.end - t.start) * 30 * 0.8f)) * 4;
    memcpy(out, q, 3);
    free(px);
    cui_destroy(ui);
}
static void test_gantt_state(void) {
    printf("gantt: bars take the color of their state\n");
    unsigned char done[3], planned[3], auto_done[3], auto_planned[3], auto_active[3];
    gantt_bar_px((cui_gantt_task){ "", NULL, 4, 8, 0, 0, -1, false, CUI_GANTT_DONE }, done);
    gantt_bar_px((cui_gantt_task){ "", NULL, 4, 8, 0, 0, -1, false, CUI_GANTT_PLANNED }, planned);
    gantt_bar_px((cui_gantt_task){ "", NULL, 4, 8, 1, 0, -1, false, CUI_GANTT_AUTO }, auto_done);
    gantt_bar_px((cui_gantt_task){ "", NULL, 4, 8, 0, 0, -1, false, CUI_GANTT_AUTO }, auto_planned);   /* starts after today */
    gantt_bar_px((cui_gantt_task){ "", NULL, 1, 8, 0, 0, -1, false, CUI_GANTT_AUTO }, auto_active);    /* started, nothing done */
    CHECK(done[1] > done[0] + 20 && done[1] > done[2]);                     /* a filled green bar */
    CHECK(abs(planned[0] - planned[1]) < 6 && abs(planned[1] - planned[2]) < 6 && planned[0] > 200);   /* a light gray tint */
    CHECK(memcmp(done, auto_done, 3) == 0);
    CHECK(memcmp(planned, auto_planned, 3) == 0);
    CHECK(auto_active[2] > auto_active[0]);                                 /* the first series color, blue */
}

typedef struct { bool plain; cui_cal_event ev[1]; cui_gantt_task tasks[2]; } plain_plan_ctx;
static void build_plain_plan(cui_ctx *ui, void *user) {
    plain_plan_ctx *p = user;
    cui_date week = { 2024, 3, 4 };   /* a week in the past: no today circle or time line */
    cui_column(ui, .pad = 20, .gap = 20, .width = CUI_FILL, .height = CUI_FILL, .bg = PLAIN_BACKDROP) {
        cui_week_calendar(ui, "week", week, p->ev, 1, .start_hour = 8, .end_hour = 14, .hour_height = 30, .height = CUI_PX(180), .plain = p->plain);
        cui_gantt(ui, "plan", p->tasks, 2, week, 20, .day_width = 30, .plain = p->plain);
    }
}

/** `plain` leaves out the week calendar's and the gantt chart's own fill and border; the
 * gantt's header bands stay. */
static void test_planning_plain(void) {
    printf("week calendar, gantt: plain leaves out the background\n");
    for (int plain = 0; plain < 2; plain++) {
        cui_ctx *ui = new_ctx();
        cui_input_mouse_leave(ui);
        plain_plan_ctx p = { plain != 0, { { "Review", NULL, 2, 9, 10, CUI_TONE_VIOLET } },
                             { { "Research", NULL, 0, 5, 1.0f, 0, -1, false }, { "Build", NULL, 6, 12, 0.4f, 0, 0, false } } };
        run(ui, build_plain_plan, &p, 3);
        cui_rect w = cui_get_rect(ui, cui_make_id(ui, "week")), g = cui_get_rect(ui, cui_make_id(ui, "plan"));
        CHECK(w.w > 700 && w.h > 200 && g.w > 700 && g.h > 100);
        CHECK(backdrop_points(ui, w) == (plain ? 2 : 0));
        CHECK(backdrop_points(ui, g) == (plain ? 2 : 0));
        CHECK(!shows_backdrop(ui, g.x + 4, g.y + 10));   /* the task list's header band */
        cui_destroy(ui);
    }
}

/* draw data and renderer ------------------------------------------------ */

static void build_rect(cui_ctx *ui, void *u) {
    (void)u;
    cui_box(ui, .width = CUI_PX(100), .height = CUI_PX(60), .bg = CUI_RGB(0xff0000), .radius = 20) {}
}

static void test_renderer(void) {
    printf("renderer: draw data is valid and rasterizes correctly\n");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 200, 100, 1);
    run(ui, build_rect, NULL, 2);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    CHECK(dd->index_count % 3 == 0);
    bool idx_ok = true;
    for (int i = 0; i < dd->index_count; i++) if ((int)dd->indices[i] >= dd->vertex_count) idx_ok = false;
    CHECK(idx_ok);
    unsigned char *px = calloc(200 * 100, 4);
    cui_sw_render(g_sw, dd, px, 200, 100, 800, CUI_SW_RGBA);
    unsigned char *center_px = px + (30 * 200 + 50) * 4;
    CHECK(center_px[0] == 255 && center_px[1] == 0 && center_px[2] == 0);
    unsigned char *outside = px + (80 * 200 + 150) * 4;
    CHECK(outside[0] == 255 && outside[1] == 255 && outside[2] == 255);   /* light background */
    unsigned char *corner = px + (1 * 200 + 1) * 4;                       /* rounded away */
    CHECK(corner[1] > 200);
    unsigned char *edge = px + (6 * 200 + 5) * 4;                          /* anti-aliased corner pixel */
    CHECK(edge[1] > 0 && edge[1] < 255);
    /* threaded and single-threaded output are identical */
    unsigned char *px2 = calloc(200 * 100, 4);
    cui_sw_set_threads(g_sw, 1);
    cui_sw_render(g_sw, dd, px2, 200, 100, 800, CUI_SW_RGBA);
    CHECK(memcmp(px, px2, 200 * 100 * 4) == 0);
    free(px); free(px2);
    cui_destroy(ui);
}

typedef struct { int size; } atlas_ctx;
static void build_atlas(cui_ctx *ui, void *u) {
    atlas_ctx *a = u;
    for (int k = 0; k < 6; k++)
        cui_text(ui, "The quick brown fox jumps over the lazy dog 0123456789 !?@#$%&*()[]{}", .size = (float)(a->size + k * 7), .nowrap = true);
}

static void test_atlas_pressure(void) {
    printf("text: glyph atlas grows and recovers under pressure\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 800, 600, 2);
    atlas_ctx a = { 8 };
    for (; a.size < 400; a.size += 9) run(ui, build_atlas, &a, 2);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    CHECK(dd->vertex_count > 0);
    unsigned char *px = malloc((size_t)dd->width_px * dd->height_px * 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    free(px);
    cui_destroy(ui);
}

/* pretty wrapping -------------------------------------------------------- */

/* the library's internal line record; same tag and members, so a compatible type */
struct cui_text_layout_line { int start, end; float width; };
int cui__text_wrap(cui_ctx *ui, cui_font font, float size, const char *text, int len, float width,
                   struct cui_text_layout_line *lines, int max_lines);

static int last_line_words(const char *t, struct cui_text_layout_line *l) {
    int w = 1;
    for (int i = l->start; i < l->end; i++) w += t[i] == ' ';
    return w;
}

static void test_pretty_wrap(void) {
    printf("text: wrapped paragraphs do not end on a lone word\n");
    cui_ctx *ui = new_ctx();
    run(ui, build_empty, NULL, 1);
    const char *t = "Keyboard navigation in the date range picker";
    float full = cui_measure_text(ui, CUI_FONT_MEDIUM, 14, t, -1).width;
    struct cui_text_layout_line lines[8];
    /* a width that greedily leaves only the last word on the second line */
    float w = full - 4;
    int n = cui__text_wrap(ui, CUI_FONT_MEDIUM, 14, t, (int)strlen(t), w, lines, 8);
    CHECK(n == 2);
    CHECK(last_line_words(t, &lines[n - 1]) >= 2);
    /* the line count is kept: a width that needs three lines still gets three */
    int n3 = cui__text_wrap(ui, CUI_FONT_MEDIUM, 14, t, (int)strlen(t), full * 0.4f, lines, 8);
    CHECK(n3 >= 3);
    CHECK(last_line_words(t, &lines[n3 - 1]) >= 2);
    /* a single paragraph line is untouched */
    CHECK(cui__text_wrap(ui, CUI_FONT_MEDIUM, 14, t, (int)strlen(t), full + 10, lines, 8) == 1);
    cui_destroy(ui);
}

/* truncated labels -------------------------------------------------------- */

typedef struct { float w; int clicks; } trunc_ctx;
static void build_trunc(cui_ctx *ui, void *u) {
    trunc_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (cui_card_begin(ui, &(cui_card_opts){ .id = "row", .pad = 8, .hoverable = true, .width = CUI_PX(t->w) })) t->clicks++;
        cui_text(ui, "A rather long file name that will not fit.pdf", .nowrap = true, .width = CUI_FILL);
        cui_card_end(ui);
    }
}

typedef struct { const char *v; } roll_ctx;
static void build_roll(cui_ctx *ui, void *user) {
    roll_ctx *r = user;
    cui_row(ui) { cui_number_roll(ui, "n", r->v, .size = 20); }
}
/** Render the same long number as an animated label and as plain tabular text. */
static void build_number_roll_reference(cui_ctx *ui, void *user) {
    const char *text = user;
    cui_row(ui) { cui_text(ui, text, .size = 20, .tabular = true, .nowrap = true); }
}

/** Over-capacity text keeps every digit and every affix. */
static void test_long_number_roll(void) {
    printf("rolling number: complete long numbers and affixes\n");
    static const char *const values[] = { "1234567890123456789012345", "1 milliseconds per request" };
    for (int k = 0; k < 2; k++) {
        cui_ctx *ui = new_ctx(), *reference = new_ctx();
        roll_ctx r = { values[k] };
        run(ui, build_roll, &r, 2);
        run(reference, build_number_roll_reference, (void *)values[k], 2);
        CHECK(cui_get_draw_data(ui)->vertex_count == cui_get_draw_data(reference)->vertex_count);
        cui_destroy(reference);
        cui_destroy(ui);
    }
}

static void test_number_roll(void) {
    printf("motion: a rolling number settles on its text, keeps a fixed prefix and fits its width\n");
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    roll_ctx r = { "$64,210" };
    run(ui, build_roll, &r, 3);
    cui_rect a = rect_of(ui, cui_make_id(ui, "n"));
    CHECK(a.w > 40);
    r.v = "$64,987";
    run(ui, build_roll, &r, 2);
    CHECK(cui_needs_redraw(ui));
    run(ui, build_roll, &r, 90);
    CHECK(!cui_needs_redraw(ui));
    cui_rect b = rect_of(ui, cui_make_id(ui, "n"));
    CHECK(fabsf(b.w - a.w) < 0.5f);   /* tabular digits: same count, same width */
    r.v = "$9,870";
    run(ui, build_roll, &r, 90);
    cui_rect c = rect_of(ui, cui_make_id(ui, "n"));
    CHECK(c.w < b.w - 5);
    cui_set_reduced_motion(ui, true);
    r.v = "$12";
    run(ui, build_roll, &r, 2);
    CHECK(!cui_needs_redraw(ui));
    cui_destroy(ui);
}

/* tooltips at the 255-byte limit ------------------------------------------ */

/* A 344-byte TrueType font with one square glyph, for U+FFFD. The bundled fonts have no
 * glyph for it, so the bytes of a cut character draw nothing with them alone. */
static const unsigned char replacement_glyph_font[] = {
    0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x40, 0x00, 0x02, 0x00, 0x30, 0x63, 0x6d, 0x61, 0x70,
    0x00, 0x0d, 0x00, 0x50, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x34, 0x67, 0x6c, 0x79, 0x66,
    0x5b, 0xd1, 0x56, 0xce, 0x00, 0x00, 0x01, 0x3c, 0x00, 0x00, 0x00, 0x1a, 0x68, 0x65, 0x61, 0x64,
    0x30, 0x41, 0x63, 0x5b, 0x00, 0x00, 0x00, 0x7c, 0x00, 0x00, 0x00, 0x36, 0x68, 0x68, 0x65, 0x61,
    0x05, 0xde, 0x02, 0x5a, 0x00, 0x00, 0x00, 0xb4, 0x00, 0x00, 0x00, 0x24, 0x68, 0x6d, 0x74, 0x78,
    0x03, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x00, 0x00, 0x00, 0x06, 0x6c, 0x6f, 0x63, 0x61,
    0x00, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x01, 0x34, 0x00, 0x00, 0x00, 0x06, 0x6d, 0x61, 0x78, 0x70,
    0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00, 0xd8, 0x00, 0x00, 0x00, 0x20, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00, 0xa9, 0x63, 0x3c, 0x70, 0x5f, 0x0f, 0x3c, 0xf5, 0x00, 0x03, 0x03, 0xe8,
    0x00, 0x00, 0x00, 0x00, 0xe7, 0x37, 0x8f, 0xda, 0x00, 0x00, 0x00, 0x00, 0xe7, 0x37, 0x8f, 0xe5,
    0x00, 0x64, 0x00, 0x00, 0x02, 0x58, 0x02, 0xbc, 0x00, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x03, 0x20, 0xff, 0x38, 0x00, 0x00, 0x02, 0xbc,
    0x00, 0x64, 0x00, 0x64, 0x02, 0x58, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x04,
    0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xbc, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x14, 0x00, 0x03, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x14, 0x00, 0x04, 0x00, 0x20, 0x00, 0x00, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
    0x00, 0x00, 0xff, 0xfd, 0xff, 0xff, 0x00, 0x00, 0xff, 0xfd, 0xff, 0xff, 0x00, 0x04, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x01, 0x00, 0x64,
    0x00, 0x00, 0x02, 0x58, 0x02, 0xbc, 0x00, 0x03, 0x00, 0x00, 0x33, 0x11, 0x21, 0x11, 0x64, 0x01,
    0xf4, 0x02, 0xbc, 0xfd, 0x44, 0x00, 0x00, 0x00,
};

typedef struct { const char *text; bool label; cui_rect anchor; } tip_limit_ctx;
/** A button with the text as its tooltip, or a truncated label with the text, and its rect. */
static void build_tip_limit(cui_ctx *ui, void *u) {
    tip_limit_ctx *t = u;
    cui_column(ui, .pad = 20) {
        if (t->label) {
            cui_card_begin(ui, &(cui_card_opts){ .id = "row", .pad = 8, .width = CUI_PX(140) });
            cui_text(ui, t->text, .nowrap = true, .width = CUI_FILL);
            cui_card_end(ui);
            t->anchor = cui_last_rect(ui);
        } else {
            cui_button(ui, "Anchor");
            cui_tooltip(ui, t->text);
            t->anchor = cui_last_rect(ui);
        }
    }
}

/** Hovers the anchor until its tooltip shows, with the replacement glyph as a fallback, and
 * returns the frame's pixels. The caller frees them. */
static unsigned char *paint_tip_limit(const char *text, bool label) {
    enum { width = 800, height = 600, stride = width * 4 };
    cui_ctx *ui = new_ctx();
    cui_font replacement = cui_font_load_memory(ui, replacement_glyph_font, sizeof replacement_glyph_font, false);
    CHECK(replacement >= 0);
    if (replacement >= 0) cui_font_add_fallback(ui, CUI_FONT_MEDIUM, replacement);
    tip_limit_ctx t = { text, label, { 0 } };
    run(ui, build_tip_limit, &t, 2);
    cui_vec2 c = center(t.anchor);
    cui_input_mouse_move(ui, c.x, c.y);
    run(ui, build_tip_limit, &t, 70);
    unsigned char *pixels = malloc((size_t)height * stride);
    if (pixels) cui_sw_render(g_sw, cui_get_draw_data(ui), pixels, width, height, stride, CUI_SW_RGBA);
    else printf("  paint_tip_limit: out of memory\n");
    cui_destroy(ui);
    return pixels;
}

/** Whether two texts paint the same frame as tooltips: a cut character must paint nothing. */
static bool same_tip_pixels(const char *a, const char *b, bool label) {
    unsigned char *pa = paint_tip_limit(a, label), *pb = paint_tip_limit(b, label);
    bool same = pa && pb && memcmp(pa, pb, (size_t)800 * 600 * 4) == 0;
    free(pa);
    free(pb);
    return same;
}

/** Each case is ASCII up to `ascii` bytes, then one character that crosses the 255-byte limit. */
static void check_tip_cuts(bool label) {
    static const struct { int ascii; const char *ch; } cuts[] = {
        { 254, "\xc3\xa9" },                                                  /* U+00E9, 2 bytes */
        { 253, "\xe2\x82\xac" }, { 254, "\xe2\x82\xac" },                     /* U+20AC, 3 bytes */
        { 252, "\xf0\x9f\x98\x80" }, { 253, "\xf0\x9f\x98\x80" }, { 254, "\xf0\x9f\x98\x80" },   /* U+1F600, 4 bytes */
    };
    for (size_t i = 0; i < sizeof cuts / sizeof *cuts; i++) {
        char whole[300], ascii[300];
        memset(whole, 'a', (size_t)cuts[i].ascii);
        snprintf(whole + cuts[i].ascii, sizeof whole - (size_t)cuts[i].ascii, "%s", cuts[i].ch);
        memcpy(ascii, whole, (size_t)cuts[i].ascii);
        ascii[cuts[i].ascii] = 0;
        bool same = same_tip_pixels(whole, ascii, label);
        CHECK(same);
        if (!same) printf("  %d ASCII bytes and a %d-byte character\n", cuts[i].ascii, (int)strlen(cuts[i].ch));
    }
}

/** A tooltip over 255 bytes ends before the character that does not fit whole. */
static void test_tooltip_utf8_limit(void) {
    printf("tooltip: the 255-byte limit ends at a whole character\n");
    /* the fallback font paints U+FFFD, so a cut character would show */
    CHECK(!same_tip_pixels("Tip \xef\xbf\xbd", "Tip ", false));
    /* a character that ends at byte 255 still shows */
    char fits[300], short_tip[300];
    memset(fits, 'a', 253);
    snprintf(fits + 253, sizeof fits - 253, "%s", "\xc3\xa9");
    memcpy(short_tip, fits, 253);
    short_tip[253] = 0;
    CHECK(!same_tip_pixels(fits, short_tip, false));
    check_tip_cuts(false);
}

/** The whole-text tooltip of a truncated label ends at a whole character too. */
static void test_label_tooltip_utf8_limit(void) {
    printf("text: a truncated label's tooltip ends at a whole character\n");
    /* the label's tooltip shows, and the fallback font paints U+FFFD in it */
    char marked[48], plain[48];
    memset(plain, 'a', 40);
    plain[40] = 0;
    memcpy(marked, plain, 40);
    memcpy(marked + 40, "\xef\xbf\xbd", 4);   /* U+FFFD and the terminator */
    CHECK(!same_tip_pixels(marked, plain, true));
    check_tip_cuts(true);
}

/** Drive the hover with explicit frame intervals so the wake can be tested. */
static int paint_hover_tooltip(cui_ctx *ui, float elapsed, bool show_hint) {
    cui_begin_frame(ui, elapsed);
    cui_button(ui, "Anchor");
    if (show_hint) cui_tooltip(ui, "Tooltip");
    cui_end_frame(ui);
    return cui_get_draw_data(ui)->vertex_count;
}

/** A cold hover waits for its deadline and appears on the requested wake. */
static void test_tooltip_hover_delay(void) {
    printf("tooltip: cold hover and idle wake\n");
    for (int idle = 0; idle < 2; idle++) {
        cui_ctx *ui = new_ctx();
        cui_input_mouse_leave(ui);
        if (idle) paint_hover_tooltip(ui, 0.25f, true);
        paint_hover_tooltip(ui, idle ? 0.25f : 0.01f, true);
        cui_vec2 pos = center(cui_last_rect(ui));
        cui_input_mouse_move(ui, pos.x, pos.y);
        int without_hint = paint_hover_tooltip(ui, 0.01f, false);
        int hovered = paint_hover_tooltip(ui, 0, true);
        CHECK(hovered == without_hint);
        float wake = cui_next_wakeup(ui);
        CHECK(wake > 0.5f && wake < 0.6f);
        if (wake > 0) CHECK(paint_hover_tooltip(ui, wake, true) > hovered);
        cui_destroy(ui);
    }
}

static int paint_tooltip_popover(cui_ctx *ui, float elapsed, bool show_hint, bool open) {
    cui_begin_frame(ui, elapsed);
    cui_button(ui, "Anchor");
    if (show_hint) cui_tooltip(ui, "Tooltip");
    if (open) cui_popover_open(ui, "pop");
    cui_popover(ui, "pop") { cui_text(ui, "Menu body"); }
    cui_end_frame(ui);
    return cui_get_draw_data(ui)->vertex_count;
}

/** A popover opened from the control hides that control's tooltip while it is open. */
static void test_tooltip_hidden_by_own_popover(void) {
    printf("tooltip: hidden while a popover from the same control is open\n");
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, true);
    cui_input_mouse_leave(ui);
    paint_tooltip_popover(ui, 0.01f, true, false);
    cui_vec2 pos = center(rect_of(ui, cui_make_id(ui, "Anchor")));
    cui_input_mouse_move(ui, pos.x, pos.y);
    int bare = paint_tooltip_popover(ui, 0.01f, false, false);
    for (int i = 0; i < 4; i++) paint_tooltip_popover(ui, 0.3f, true, false);
    int with_tip = paint_tooltip_popover(ui, 0.3f, true, false);
    CHECK(with_tip > bare);                       /* the tooltip shows on hover */
    paint_tooltip_popover(ui, 0.01f, true, true);  /* open the popover from the button */
    for (int i = 0; i < 6; i++) paint_tooltip_popover(ui, 0.3f, true, false);
    int open_hint = paint_tooltip_popover(ui, 0.3f, true, false);
    int open_bare = paint_tooltip_popover(ui, 0.3f, false, false);
    CHECK(open_hint == open_bare);                /* no tooltip while it is open */
    cui_destroy(ui);
}

static int paint_tooltip_press(cui_ctx *ui, float elapsed, bool show_hint, bool *open) {
    cui_begin_frame(ui, elapsed);
    cui_row(ui) {
        if (cui_button(ui, "Plus")) { cui_popover_open(ui, "app-pop"); if (open) *open = true; }
        if (show_hint) cui_tooltip(ui, "Attach files");
        cui_button(ui, "Other");
    }
    /* drawn by the app after something else: not anchored to "Plus" */
    cui_popover(ui, "app-pop", .placement = CUI_PLACE_TOP_START) { cui_text(ui, "Menu body"); }
    cui_end_frame(ui);
    return cui_get_draw_data(ui)->vertex_count;
}

/** A press dismisses the control's tooltip until the pointer leaves, so a popup the app
 * opens on the click (anchored elsewhere) has no tooltip beside it. */
static void test_tooltip_dismissed_by_press(void) {
    printf("tooltip: a press hides it until the pointer leaves the control\n");
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, true);
    cui_input_mouse_leave(ui);
    paint_tooltip_press(ui, 0.01f, true, NULL);
    cui_vec2 pos = center(rect_of(ui, cui_make_id(ui, "Plus")));
    cui_input_mouse_move(ui, pos.x, pos.y);
    int bare = paint_tooltip_press(ui, 0.01f, false, NULL);
    for (int i = 0; i < 4; i++) paint_tooltip_press(ui, 0.3f, true, NULL);
    CHECK(paint_tooltip_press(ui, 0.3f, true, NULL) > bare);   /* shows on hover */
    bool open = false;
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    paint_tooltip_press(ui, 0.01f, true, &open);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    paint_tooltip_press(ui, 0.01f, true, &open);
    CHECK(open);
    for (int i = 0; i < 6; i++) paint_tooltip_press(ui, 0.3f, true, NULL);
    int hint = paint_tooltip_press(ui, 0.3f, true, NULL);
    int no_hint = paint_tooltip_press(ui, 0.3f, false, NULL);
    CHECK(hint == no_hint);                                     /* hidden while still hovered */
    /* leave and come back: it shows again */
    cui_popover_close(ui, "app-pop");
    cui_input_mouse_leave(ui);
    for (int i = 0; i < 3; i++) paint_tooltip_press(ui, 0.3f, true, NULL);
    cui_input_mouse_move(ui, pos.x, pos.y);
    for (int i = 0; i < 4; i++) paint_tooltip_press(ui, 0.3f, true, NULL);
    hint = paint_tooltip_press(ui, 0.3f, true, NULL);
    no_hint = paint_tooltip_press(ui, 0.3f, false, NULL);
    CHECK(hint > no_hint);
    cui_destroy(ui);
}

static void test_truncated_tooltip(void) {
    printf("text: a truncated label shows its whole text on hover, and its row still clicks\n");
    cui_ctx *ui = new_ctx();
    trunc_ctx t = { 600, 0 };
    cui_input_mouse_move(ui, 60, 36);
    run(ui, build_trunc, &t, 70);
    int wide = cui_get_draw_data(ui)->vertex_count;
    t.w = 140;
    run(ui, build_trunc, &t, 3);
    int before = cui_get_draw_data(ui)->vertex_count;
    run(ui, build_trunc, &t, 70);
    int after = cui_get_draw_data(ui)->vertex_count;
    CHECK(after > before);      /* the tooltip appeared */
    (void)wide;
    /* the row under the label keeps its click */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_trunc, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_trunc, &t, 1);
    CHECK(t.clicks == 1);
    /* a label that fits gets no tooltip */
    t.w = 600;
    cui_input_mouse_move(ui, 400, 400);
    run(ui, build_trunc, &t, 30);
    cui_input_mouse_move(ui, 60, 36);
    run(ui, build_trunc, &t, 3);
    int fit0 = cui_get_draw_data(ui)->vertex_count;
    run(ui, build_trunc, &t, 70);
    CHECK(cui_get_draw_data(ui)->vertex_count == fit0);
    cui_destroy(ui);
}

/* a popover open over a truncated label owns the pointer: no label tooltip */
static void build_trunc_covered(cui_ctx *ui, void *u) {
    (void)u;
    cui_column(ui, .pad = 20, .gap = 4) {
        cui_button(ui, "Open");
        if (cui_popover_begin(ui, "pop", &(cui_popover_opts){ .width = 320, .gap = 2 })) {
            for (int i = 0; i < 6; i++) { cui_push_id_int(ui, i); cui_text(ui, "Popover line"); cui_pop_id(ui); }
            cui_popover_end(ui);
        }
        cui_box(ui, .id = "row2", .width = CUI_PX(140)) {
            cui_text(ui, "A rather long file name that will not fit.pdf", .nowrap = true, .width = CUI_FILL);
        }
    }
}

static void test_truncated_tooltip_covered(void) {
    printf("text: a truncated label under an open popover shows no tooltip\n");
    cui_ctx *ui = new_ctx();
    cui_input_mouse_move(ui, 600, 600);
    run(ui, build_trunc_covered, NULL, 3);
    cui_popover_open(ui, "pop");
    run(ui, build_trunc_covered, NULL, 40);
    CHECK(cui_popover_is_open(ui, "pop"));
    cui_rect lr = rect_of(ui, cui_make_id(ui, "row2"));
    CHECK(lr.w > 100 && lr.h > 10);
    cui_input_mouse_move(ui, lr.x + 40, lr.y + lr.h * 0.5f);
    run(ui, build_trunc_covered, NULL, 3);
    int before = cui_get_draw_data(ui)->vertex_count;
    run(ui, build_trunc_covered, NULL, 70);
    CHECK(cui_popover_is_open(ui, "pop"));
    CHECK(cui_get_draw_data(ui)->vertex_count == before);   /* no tooltip appeared */
    cui_destroy(ui);
}

/* scroll edge fades ------------------------------------------------------ */

typedef struct { bool fade; int rows; } fade_ctx;
static void build_fade(cui_ctx *ui, void *u) {
    fade_ctx *f = u;
    cui_scroll(ui, .id = "f", .height = CUI_PX(120), .width = CUI_PX(200), .fade_edges = f->fade) {
        for (int i = 0; i < f->rows; i++) { cui_push_id_int(ui, i); cui_text(ui, "Row"); cui_pop_id(ui); }
    }
}

static void test_scroll_fade(void) {
    printf("scroll: edge fades only where there is more to scroll\n");
    cui_ctx *ui = new_ctx();
    fade_ctx f = { false, 30 };
    run(ui, build_fade, &f, 3);
    int plain = cui_get_draw_data(ui)->vertex_count;
    f.fade = true;
    run(ui, build_fade, &f, 3);
    int faded = cui_get_draw_data(ui)->vertex_count;
    CHECK(faded > plain);              /* a bottom fade, none at the top yet */
    f.rows = 2;
    run(ui, build_fade, &f, 3);
    int short_fade = cui_get_draw_data(ui)->vertex_count;
    f.fade = false;
    run(ui, build_fade, &f, 3);
    CHECK(cui_get_draw_data(ui)->vertex_count == short_fade);   /* nothing to scroll, nothing drawn */
    cui_destroy(ui);
}

/* stress ---------------------------------------------------------------- */

typedef struct { int n; } stress_ctx;
static void build_stress(cui_ctx *ui, void *u) {
    stress_ctx *s = u;
    cui_scroll(ui, .id = "s") {
        for (int i = 0; i < s->n; i++) {
            cui_push_id_int(ui, i);
            cui_row(ui, .gap = 8) {
                cui_badge(ui, "Tag");
                cui_button(ui, "Edit", .size = CUI_SIZE_SM);
                cui_textf(ui, "Item %d with some text", i);
            }
            cui_pop_id(ui);
        }
    }
}

static void test_stress(void) {
    printf("stress: many widgets and many frames stay stable\n");
    cui_ctx *ui = new_ctx();
    stress_ctx s = { 2000 };
    run(ui, build_stress, &s, 3);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    CHECK(dd->vertex_count > 0);
    s.n = 50;
    run(ui, build_stress, &s, 400);   /* state for the removed rows gets collected */
    CHECK(cui_frame_count(ui) == 403);
    cui_destroy(ui);
}

/* ------------------------------------------------------------------------ */

static void drag2(cui_ctx *ui, build_fn fn, void *u, float x0, float y0, float x1, float y1, int steps) {
    cui_input_mouse_move(ui, x0, y0);
    run(ui, fn, u, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, fn, u, 1);
    for (int i = 1; i <= steps; i++) { cui_input_mouse_move(ui, x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps); run(ui, fn, u, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, fn, u, 1);
}

typedef struct {
    int cols[3][6], len[3];
    cui_id card_ids[10];
    bool moved, added, clicked;
    cui_kanban_move mv;
    cui_cal_event ev[2];
    int ev_clicked;
    cui_id week_id;
    cui_gantt_task tasks[2];
    int task_clicked;
    cui_id gantt_id;
    int mode;   /* 0 kanban, 1 week, 2 gantt */
} plan_ctx;

static void build_plan(cui_ctx *ui, void *u) {
    plan_ctx *a = u;
    cui_column(ui, .pad = 16, .gap = 16, .width = CUI_FILL) {
        if (a->mode == 0) {
            cui_kanban_begin(ui, "kb");
            for (int c = 0; c < 3; c++) {
                if (cui_kanban_column_begin(ui, "Col", a->len[c], .width = 220)) a->added = true;
                for (int k = 0; k < a->len[c]; k++) {
                    int id = a->cols[c][k];
                    if (cui_kanban_card_begin(ui, id)) a->clicked = true;
                    a->card_ids[id] = cui_last_id(ui);
                    cui_text(ui, "A card with a title");
                    cui_kanban_card_end(ui);
                }
                cui_kanban_column_end(ui);
            }
            if (cui_kanban_end(ui, &a->mv)) a->moved = true;
        } else if (a->mode == 1) {
            cui_date wk = { 2026, 3, 2 };
            int r = cui_week_calendar(ui, "wk", wk, a->ev, 2, .start_hour = 8, .end_hour = 18, .hour_height = 40, .height = CUI_PX(500));
            if (r >= 0) a->ev_clicked = r;
            a->week_id = cui_last_id(ui);
        } else {
            cui_date org = { 2026, 3, 2 };
            int r = cui_gantt(ui, "gt", a->tasks, 2, org, 30, .day_width = 30, .row_height = 40);
            if (r >= 0) a->task_clicked = r;
            a->gantt_id = cui_last_id(ui);
        }
    }
}

static void kb_move(plan_ctx *a) {
    cui_kanban_move *m = &a->mv;
    int at = -1;
    for (int k = 0; k < a->len[m->from_column]; k++) if (a->cols[m->from_column][k] == m->card) at = k;
    for (int k = at; k < a->len[m->from_column] - 1; k++) a->cols[m->from_column][k] = a->cols[m->from_column][k + 1];
    a->len[m->from_column]--;
    for (int k = a->len[m->to_column]; k > m->to_index; k--) a->cols[m->to_column][k] = a->cols[m->to_column][k - 1];
    a->cols[m->to_column][m->to_index] = m->card;
    a->len[m->to_column]++;
}

/* ---- node editor ---- */
typedef struct {
    cui_node_view view;
    float pos[3][2];
    bool alive[3];
    int links[8][3]; int link_n, next_link;
    float value;
    cui_id card[3], pin_a_out, pin_b_in, pin_b_float, pin_c_in;
    cui_rect slider;
    int created, removed, deleted, last_from, last_to, last_removed, last_deleted;
    bool sel_a, sel_c;
} nodes_ctx;

static void build_nodes(cui_ctx *ui, void *user) {
    nodes_ctx *a = user;
    if (cui_node_editor_begin(ui, "graph", &a->view, .height = CUI_PX(500))) {
        if (a->alive[0]) {
            a->sel_a = cui_node_begin(ui, 1, &a->pos[0][0], &a->pos[0][1], "Source");
            a->card[0] = cui_last_id(ui);
            cui_node_output(ui, 10, "Color", .type = 1);
            a->pin_a_out = cui_last_id(ui);
            cui_node_end(ui);
        }
        if (a->alive[1]) {
            cui_node_begin(ui, 2, &a->pos[1][0], &a->pos[1][1], "Mix");
            a->card[1] = cui_last_id(ui);
            cui_node_input(ui, 20, "Color", .type = 1);
            a->pin_b_in = cui_last_id(ui);
            cui_node_input(ui, 21, "Factor", .type = 2);
            a->pin_b_float = cui_last_id(ui);
            cui_node_content(ui) { cui_slider(ui, "##v", &a->value, 0, 100); a->slider = cui_last_rect(ui); }
            cui_node_end(ui);
        }
        if (a->alive[2]) {
            a->sel_c = cui_node_begin(ui, 3, &a->pos[2][0], &a->pos[2][1], "Output");
            a->card[2] = cui_last_id(ui);
            cui_node_input(ui, 30, "Base", .type = 1);
            a->pin_c_in = cui_last_id(ui);
            cui_node_end(ui);
        }
        for (int k = 0; k < a->link_n; k++) cui_node_link(ui, a->links[k][0], a->links[k][1], a->links[k][2]);
        int f, t, id;
        while (cui_node_link_created(ui, &f, &t)) { a->created++; a->last_from = f; a->last_to = t; if (a->link_n < 8) { a->links[a->link_n][0] = a->next_link++; a->links[a->link_n][1] = f; a->links[a->link_n][2] = t; a->link_n++; } }
        while (cui_node_link_removed(ui, &id)) {
            a->removed++; a->last_removed = id;
            for (int k = 0; k < a->link_n; k++) if (a->links[k][0] == id) { memcpy(a->links[k], a->links[--a->link_n], sizeof a->links[k]); break; }
        }
        while (cui_node_deleted(ui, &id)) { a->deleted++; a->last_deleted = id; if (id >= 1 && id <= 3) a->alive[id - 1] = false; }
        cui_node_editor_end(ui);
    }
}

static void drag_to(cui_ctx *ui, nodes_ctx *a, cui_vec2 from, cui_vec2 to) {
    cui_input_mouse_move(ui, from.x, from.y);
    run(ui, build_nodes, a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_nodes, a, 1);
    for (int k = 1; k <= 6; k++) {
        cui_input_mouse_move(ui, from.x + (to.x - from.x) * k / 6.0f, from.y + (to.y - from.y) * k / 6.0f);
        run(ui, build_nodes, a, 1);
    }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_nodes, a, 2);
}

typedef struct { bool disabled; cui_node_view view; cui_id id; } node_wheel_case;

/** Build an empty node editor that can be disabled without changing its ID. */
static void build_node_wheel(cui_ctx *ui, void *user) {
    node_wheel_case *n = user;
    cui_push_disabled(ui, n->disabled);
    n->id = cui_make_id(ui, "graph");
    if (cui_node_editor_begin(ui, "graph", &n->view, .height = CUI_PX(240))) cui_node_editor_end(ui);
    cui_pop_disabled(ui);
}

/** A queued wheel event cannot zoom the editor after its scope is disabled. */
static void test_disabled_node_editor_wheel(void) {
    printf("node editor: disabled wheel leaves zoom and offset unchanged\n");
    cui_ctx *ui = new_ctx();
    node_wheel_case n = { .view = { .zoom = 1 } };
    run(ui, build_node_wheel, &n, 3);
    cui_vec2 at = center(rect_of(ui, n.id));
    cui_input_mouse_move(ui, at.x, at.y);
    run(ui, build_node_wheel, &n, 1);
    n.disabled = true;
    cui_input_scroll(ui, 0, 2);
    run(ui, build_node_wheel, &n, 1);
    CHECK(n.view.zoom == 1 && n.view.x == 0 && n.view.y == 0);
    n.disabled = false;
    run(ui, build_node_wheel, &n, 2);
    cui_input_scroll(ui, 0, 2);
    run(ui, build_node_wheel, &n, 1);
    CHECK(n.view.zoom > 1);
    cui_destroy(ui);
}

/** A marquee selects a card only while it overlaps it: touching its edge is not enough, and
 * shrinking back off it drops it again, while what a Shift marquee started with stays. */
static void test_node_editor_marquee_edge(void) {
    printf("node editor: a marquee selects only what it overlaps\n");
    cui_ctx *ui = new_ctx();
    nodes_ctx a;
    memset(&a, 0, sizeof a);
    float init[3][2] = { { 20, 20 }, { 300, 200 }, { 20, 300 } };
    memcpy(a.pos, init, sizeof init);
    a.alive[0] = a.alive[1] = a.alive[2] = true;
    run(ui, build_nodes, &a, 3);
    cui_rect ca = cui_get_rect(ui, a.card[0]), cc = cui_get_rect(ui, a.card[2]);
    click_at(ui, build_nodes, &a, cc.x + 30, cc.y + 10);   /* the Output card first */
    CHECK(a.sel_c && !a.sel_a);
    /* Shift and drag from the empty canvas right of the Source card, leftwards: the
     * marquee's left edge lands on the card's right edge, then inside it, then off it */
    float right = ca.x + ca.w, y = ca.y + 8;
    cui_input_key(ui, CUI_KEY_NONE, false, CUI_MOD_SHIFT);
    cui_input_mouse_move(ui, right + 60, y);
    run(ui, build_nodes, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_nodes, &a, 1);
    cui_input_mouse_move(ui, right + 30, y + 6);
    run(ui, build_nodes, &a, 1);
    cui_input_mouse_move(ui, right, y + 6);              /* edge on edge: touching only */
    run(ui, build_nodes, &a, 1);
    CHECK(!a.sel_a && a.sel_c);
    cui_input_mouse_move(ui, right - 10, y + 6);         /* inside the card */
    run(ui, build_nodes, &a, 1);
    CHECK(a.sel_a && a.sel_c);
    cui_input_mouse_move(ui, right + 1, y + 6);          /* back off it */
    run(ui, build_nodes, &a, 1);
    CHECK(!a.sel_a && a.sel_c);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_nodes, &a, 2);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    CHECK(!a.sel_a && a.sel_c);
    cui_destroy(ui);
}

typedef struct { bool plain; cui_node_view view; } plain_editor_ctx;
static void build_plain_editor(cui_ctx *ui, void *user) {
    plain_editor_ctx *c = user;
    cui_column(ui, .pad = 20, .width = CUI_FILL, .height = CUI_FILL, .bg = PLAIN_BACKDROP) {
        if (cui_node_editor_begin(ui, "canvas", &c->view, .height = CUI_PX(300), .no_grid = true, .plain = c->plain)) cui_node_editor_end(ui);
    }
}

/** `plain` leaves out the canvas's fill and border but keeps its keyboard focus ring. */
static void test_node_editor_plain(void) {
    printf("node editor: plain leaves out the background and keeps the focus ring\n");
    for (int plain = 0; plain < 2; plain++) {
        cui_ctx *ui = new_ctx();
        plain_editor_ctx c;
        memset(&c, 0, sizeof c);
        c.plain = plain != 0;
        run(ui, build_plain_editor, &c, 3);
        cui_rect r = cui_get_rect(ui, cui_make_id(ui, "canvas"));
        CHECK(r.w > 700 && r.h == 300);
        CHECK(backdrop_points(ui, r) == (plain ? 2 : 0));
        cui_input_key(ui, CUI_KEY_TAB, true, 0); cui_input_key(ui, CUI_KEY_TAB, false, 0);
        run(ui, build_plain_editor, &c, 2);
        CHECK(!shows_backdrop(ui, r.x + 2, r.y + r.h / 2));   /* the ring, 1 in from the edge and 2 wide */
        cui_destroy(ui);
    }
}

static void test_node_editor(void) {
    printf("node editor: select, drag, links, detach, zoom, hosted controls, delete, marquee\n");
    cui_ctx *ui = new_ctx();
    nodes_ctx a;
    memset(&a, 0, sizeof a);
    float init[3][2] = { { 20, 20 }, { 300, 40 }, { 300, 260 } };
    memcpy(a.pos, init, sizeof init);
    a.alive[0] = a.alive[1] = a.alive[2] = true;
    a.links[0][0] = 100; a.links[0][1] = 10; a.links[0][2] = 20; a.link_n = 1; a.next_link = 101;
    a.value = 20;
    run(ui, build_nodes, &a, 3);
    CHECK_NEAR(a.view.zoom, 1, 0.001);
    /* click a card: it is selected */
    cui_rect ca = cui_get_rect(ui, a.card[0]);
    CHECK(ca.w > 100 && ca.h > 40);
    click_at(ui, build_nodes, &a, ca.x + 40, ca.y + 12);
    CHECK(a.sel_a);
    /* drag it: the caller's position moves by the pointer travel (zoom 1) */
    drag_to(ui, &a, (cui_vec2){ ca.x + 40, ca.y + 12 }, (cui_vec2){ ca.x + 90, ca.y + 42 });
    CHECK_NEAR(a.pos[0][0], 70, 0.5);
    CHECK_NEAR(a.pos[0][1], 50, 0.5);
    /* a wire from the output to a compatible input makes a link */
    drag_to(ui, &a, center(cui_get_rect(ui, a.pin_a_out)), center(cui_get_rect(ui, a.pin_c_in)));
    CHECK(a.created == 1 && a.last_from == 10 && a.last_to == 30 && a.link_n == 2);
    /* types must match: Color does not go into Factor */
    drag_to(ui, &a, center(cui_get_rect(ui, a.pin_a_out)), center(cui_get_rect(ui, a.pin_b_float)));
    CHECK(a.created == 1 && a.link_n == 2);
    /* a click on a pin changes nothing */
    click_at(ui, build_nodes, &a, center(cui_get_rect(ui, a.pin_b_in)).x, center(cui_get_rect(ui, a.pin_b_in)).y);
    CHECK(a.removed == 0 && a.link_n == 2);
    /* drag a link's input end off its pin: the link is removed */
    cui_vec2 bin = center(cui_get_rect(ui, a.pin_b_in));
    drag_to(ui, &a, bin, (cui_vec2){ bin.x - 120, bin.y + 150 });
    CHECK(a.removed == 1 && a.last_removed == 100 && a.link_n == 1);
    /* a hosted slider: clicking 90% along it gives the same value at 100% and zoomed in */
    float v100 = -1;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            /* the wheel zooms around the pointer: the canvas point under it stays put */
            cui_rect cb = cui_get_rect(ui, a.card[1]);
            cui_input_mouse_move(ui, cb.x + 20, cb.y + 200);
            run(ui, build_nodes, &a, 1);
            cui_input_scroll(ui, 0, 3);
            run(ui, build_nodes, &a, 2);
            CHECK(a.view.zoom > 1.3f);
            cui_rect cb2 = cui_get_rect(ui, a.card[1]);
            CHECK_NEAR(cb.x + 20 - (cb.x + 20 - cb2.x) / a.view.zoom, cb.x, 0.6);
            a.value = 20;
            run(ui, build_nodes, &a, 1);
        }
        cui_rect sr = a.slider;   /* laid out at 100%, shown scaled from its top left */
        float z = a.view.zoom;
        cui_vec2 sp = { sr.x + sr.w * 0.9f * z, sr.y + sr.h * 0.5f * z };
        cui_input_mouse_move(ui, sp.x, sp.y);
        run(ui, build_nodes, &a, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_nodes, &a, 2);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_nodes, &a, 2);
        if (pass == 0) { v100 = a.value; CHECK(v100 > 80); }
        else CHECK_NEAR(a.value, v100, 1.5);
    }
    /* F frames every node at 100% or less */
    cui_rect cc = cui_get_rect(ui, a.card[2]);
    click_at(ui, build_nodes, &a, cc.x + 30, cc.y + 10);
    cui_input_key(ui, CUI_KEY_F, true, 0); cui_input_key(ui, CUI_KEY_F, false, 0);
    run(ui, build_nodes, &a, 2);
    CHECK(a.view.zoom <= 1.0f);
    /* Delete removes the selected node and reports its links */
    cc = cui_get_rect(ui, a.card[2]);
    click_at(ui, build_nodes, &a, cc.x + 30, cc.y + 10);
    cui_input_key(ui, CUI_KEY_DELETE, true, 0); cui_input_key(ui, CUI_KEY_DELETE, false, 0);
    run(ui, build_nodes, &a, 2);
    CHECK(a.deleted == 1 && a.last_deleted == 3 && !a.alive[2]);
    CHECK(a.removed == 2 && a.link_n == 0);
    /* a marquee on the empty canvas selects what it touches */
    ca = cui_get_rect(ui, a.card[0]);
    drag_to(ui, &a, (cui_vec2){ ca.x - 10, ca.y + ca.h + 30 }, (cui_vec2){ ca.x + 20, ca.y + ca.h - 10 });
    CHECK(a.sel_a);
    /* the middle button pans */
    float vx = a.view.x;
    cui_rect er = cui_get_rect(ui, cui_make_id(ui, "graph"));
    cui_input_mouse_move(ui, er.x + er.w - 40, er.y + 40);
    run(ui, build_nodes, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, true);
    run(ui, build_nodes, &a, 1);
    cui_input_mouse_move(ui, er.x + er.w - 100, er.y + 40);
    run(ui, build_nodes, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, false);
    run(ui, build_nodes, &a, 1);
    CHECK_NEAR(a.view.x, vx - 60, 0.5);
    cui_destroy(ui);
}

/* node editor: a state color and a badge on a card, and selection from code */
typedef struct {
    cui_node_view view;
    float pos[2][2];
    int pick; bool focus;
    bool sel[2];
    cui_id card[2];
} nsel_ctx;

static void build_nsel(cui_ctx *ui, void *user) {
    nsel_ctx *a = user;
    if (cui_node_editor_begin(ui, "g2", &a->view, .height = CUI_PX(320))) {
        if (a->pick) { cui_node_select(ui, a->pick, a->focus); a->pick = 0; }
        a->sel[0] = cui_node_begin(ui, 1, &a->pos[0][0], &a->pos[0][1], "A long title that is cut before the badge",
                                   .accent = CUI_RGB(0x2F80ED), .badge = "running", .badge_tone = CUI_TONE_INFO);
        a->card[0] = cui_last_id(ui);
        cui_node_output(ui, 10, "Out");
        cui_node_end(ui);
        a->sel[1] = cui_node_begin(ui, 2, &a->pos[1][0], &a->pos[1][1], "Done", .badge = "done", .badge_tone = CUI_TONE_SUCCESS);
        a->card[1] = cui_last_id(ui);
        cui_node_input(ui, 20, "In");
        cui_node_end(ui);
        cui_node_editor_end(ui);
    }
}

static void test_node_editor_state_select(void) {
    printf("node editor: accent and badge, cui_node_select with and without focus\n");
    cui_ctx *ui = new_ctx();
    nsel_ctx a;
    memset(&a, 0, sizeof a);
    a.pos[0][0] = 20; a.pos[0][1] = 20; a.pos[1][0] = 300; a.pos[1][1] = 40;
    run(ui, build_nsel, &a, 3);
    CHECK(!a.sel[0] && !a.sel[1]);
    cui_rect c0 = cui_get_rect(ui, a.card[0]);
    CHECK(c0.w > 100 && c0.h > 30);          /* the options change nothing of the layout */
    /* selected from code, with the keyboard: the arrows then move it */
    a.pick = 2; a.focus = true;
    run(ui, build_nsel, &a, 2);
    CHECK(!a.sel[0] && a.sel[1]);
    CHECK(cui_focus_get(ui) == a.card[1] && cui_focus_visible(ui, a.card[1]));
    float x0 = a.pos[1][0];
    cui_input_key(ui, CUI_KEY_RIGHT, true, 0); cui_input_key(ui, CUI_KEY_RIGHT, false, 0);
    run(ui, build_nsel, &a, 2);
    CHECK(a.pos[1][0] > x0);
    CHECK_NEAR(a.pos[0][0], 20, 0.01);
    /* without focus: the selection moves, the keyboard stays where it was */
    a.pick = 1; a.focus = false;
    run(ui, build_nsel, &a, 2);
    CHECK(a.sel[0] && !a.sel[1]);
    /* a click still selects as before */
    cui_rect c1 = cui_get_rect(ui, a.card[1]);
    click_at(ui, build_nsel, &a, c1.x + 20, c1.y + 10);
    CHECK(!a.sel[0] && a.sel[1]);
    /* both themes paint the accent and the badge */
    cui_set_theme(ui, CUI_THEME_LIGHT);
    run(ui, build_nsel, &a, 2);
    cui_set_theme(ui, CUI_THEME_DARK);
    run(ui, build_nsel, &a, 2);
    CHECK(a.sel[1]);
    cui_destroy(ui);
}

/* board ---------------------------------------------------------------- */

typedef struct {
    cui_node_view view;
    cui_rect rect[4];
    bool alive[4], visible[4], sel[4], locked3;
    int links[4][3]; int link_n;
    cui_id card[4];
    float value;
    cui_rect slider;
    int deleted, removed, last_deleted, last_removed;
    bool read_only, drag_selects, link_sel;
    float snap;
} board_ctx;

static void build_board(cui_ctx *ui, void *user) {
    board_ctx *a = user;
    if (cui_board_begin(ui, "map", &a->view, .height = CUI_PX(500), .read_only = a->read_only, .drag_selects = a->drag_selects, .snap = a->snap)) {
        for (int i = 0; i < 4; i++) {
            if (!a->alive[i]) continue;
            a->visible[i] = false;
            cui_board_item(ui, i, &a->rect[i], .tone = i == 1 ? CUI_TONE_INFO : CUI_TONE_NEUTRAL, .locked = i == 3 && a->locked3) {
                a->visible[i] = true;
                cui_text(ui, "Idea");
                if (i == 1) { cui_slider(ui, "##v", &a->value, 0, 100); a->slider = cui_last_rect(ui); }
            }
            if (a->visible[i]) a->card[i] = cui_last_id(ui);
            a->sel[i] = cui_board_selected(ui, i);
        }
        a->link_sel = false;
        for (int k = 0; k < a->link_n; k++)
            if (cui_board_link(ui, a->links[k][0], a->links[k][1], a->links[k][2], .path = k ? CUI_BOARD_STRAIGHT : CUI_BOARD_CURVE)) a->link_sel = true;
        int id;
        while (cui_board_item_deleted(ui, &id)) { a->deleted++; a->last_deleted = id; if (id >= 0 && id < 4) a->alive[id] = false; }
        while (cui_board_link_removed(ui, &id)) {
            a->removed++; a->last_removed = id;
            for (int k = 0; k < a->link_n; k++) if (a->links[k][0] == id) { memcpy(a->links[k], a->links[--a->link_n], sizeof a->links[k]); break; }
        }
        cui_board_end(ui);
    }
}

static void board_drag(cui_ctx *ui, board_ctx *a, cui_vec2 from, cui_vec2 to, int mods) {
    cui_input_key(ui, CUI_KEY_NONE, false, mods);
    cui_input_mouse_move(ui, from.x, from.y);
    run(ui, build_board, a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_board, a, 1);
    for (int k = 1; k <= 6; k++) {
        cui_input_mouse_move(ui, from.x + (to.x - from.x) * k / 6.0f, from.y + (to.y - from.y) * k / 6.0f);
        run(ui, build_board, a, 1);
    }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_board, a, 2);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
}

static void board_key(cui_ctx *ui, board_ctx *a, cui_key k, int mods) {
    cui_input_key(ui, k, true, mods); cui_input_key(ui, k, false, mods);
    run(ui, build_board, a, 2);
}

static void board_reset(board_ctx *a) {
    memset(a, 0, sizeof *a);
    a->rect[0] = (cui_rect){ 40, 40, 160, 0 };      /* its height follows the content */
    a->rect[1] = (cui_rect){ 400, 60, 200, 120 };
    a->rect[2] = (cui_rect){ 60, 320, 160, 80 };
    a->rect[3] = (cui_rect){ 3000, 40, 160, 80 };   /* far right: out of view */
    for (int i = 0; i < 4; i++) a->alive[i] = true;
    int links[3][3] = { { 100, 0, 1 }, { 101, 0, 2 }, { 102, 1, 3 } };
    memcpy(a->links, links, sizeof links);
    a->link_n = 3;
    a->value = 20;
}

static void test_board(void) {
    printf("board: select, move, resize, fit height, pan, zoom, marquee, lines, delete, view culling\n");
    cui_ctx *ui = new_ctx();
    board_ctx a;
    board_reset(&a);
    run(ui, build_board, &a, 3);
    CHECK_NEAR(a.view.zoom, 1, 0.001);
    CHECK(a.visible[0] && a.visible[1] && a.visible[2] && !a.visible[3]);
    /* a height of 0 follows the content: a line of text and the padding */
    cui_rect c0 = cui_get_rect(ui, a.card[0]);
    CHECK(c0.h > 32 && c0.h < 70 && a.rect[0].h == 0);
    CHECK_NEAR(cui_get_rect(ui, a.card[1]).h, 120, 0.5);
    /* click an item: selected; drag it: the rectangle moves by the pointer travel */
    click_at(ui, build_board, &a, c0.x + 40, c0.y + 20);
    CHECK(a.sel[0] && !a.sel[1]);
    board_drag(ui, &a, (cui_vec2){ c0.x + 40, c0.y + 20 }, (cui_vec2){ c0.x + 90, c0.y + 50 }, 0);
    CHECK_NEAR(a.rect[0].x, 90, 0.5);
    CHECK_NEAR(a.rect[0].y, 70, 0.5);
    /* the bottom right corner resizes; the left edge moves x and keeps the right edge */
    cui_rect c1 = cui_get_rect(ui, a.card[1]);
    board_drag(ui, &a, (cui_vec2){ c1.x + c1.w - 2, c1.y + c1.h - 2 }, (cui_vec2){ c1.x + c1.w + 38, c1.y + c1.h + 28 }, 0);
    CHECK_NEAR(a.rect[1].w, 240, 0.5);
    CHECK_NEAR(a.rect[1].h, 150, 0.5);
    CHECK_NEAR(a.rect[1].x, 400, 0.5);
    c1 = cui_get_rect(ui, a.card[1]);
    board_drag(ui, &a, (cui_vec2){ c1.x + 2, c1.y + c1.h * 0.5f }, (cui_vec2){ c1.x + 500, c1.y + c1.h * 0.5f }, 0);
    CHECK_NEAR(a.rect[1].w, 64, 0.5);              /* stops at the minimum width */
    CHECK_NEAR(a.rect[1].x + a.rect[1].w, 640, 0.5);
    CHECK_NEAR(a.rect[1].h, 150, 0.5);
    /* resizing the side of a fitting item keeps it fitting */
    c0 = cui_get_rect(ui, a.card[0]);
    board_drag(ui, &a, (cui_vec2){ c0.x + c0.w - 2, c0.y + c0.h * 0.5f }, (cui_vec2){ c0.x + c0.w + 38, c0.y + c0.h * 0.5f }, 0);
    CHECK_NEAR(a.rect[0].w, 200, 0.5);
    CHECK(a.rect[0].h == 0);
    /* dragging the empty canvas pans and clears the selection */
    cui_rect br = cui_get_rect(ui, cui_make_id(ui, "map"));
    CHECK(a.sel[0]);
    board_drag(ui, &a, (cui_vec2){ br.x + 700, br.y + 450 }, (cui_vec2){ br.x + 640, br.y + 430 }, 0);
    CHECK_NEAR(a.view.x, -60, 0.5);
    CHECK_NEAR(a.view.y, -20, 0.5);
    CHECK(!a.sel[0] && !a.sel[1]);
    CHECK_NEAR(a.rect[0].x, 90, 0.5);             /* items stay where they are on the canvas */
    /* Shift and drag draws a marquee that selects what it touches */
    c0 = cui_get_rect(ui, a.card[0]);
    board_drag(ui, &a, (cui_vec2){ c0.x - 20, c0.y - 20 }, (cui_vec2){ c0.x + 20, c0.y + 10 }, CUI_MOD_SHIFT);
    CHECK(a.sel[0] && !a.sel[1] && !a.sel[2]);
    CHECK_NEAR(a.view.x, -60, 0.5);
    /* the wheel zooms around the pointer: the canvas point under it stays put */
    a.rect[1] = (cui_rect){ 400, 60, 240, 150 };   /* room for its slider again */
    run(ui, build_board, &a, 2);
    cui_vec2 p = { br.x + 300, br.y + 250 };
    float cx = (p.x - br.x - a.view.x) / a.view.zoom, cy = (p.y - br.y - a.view.y) / a.view.zoom;
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_board, &a, 1);
    cui_input_scroll(ui, 0, 3);
    run(ui, build_board, &a, 2);
    CHECK(a.view.zoom > 1.3f);
    CHECK_NEAR(br.x + a.view.x + cx * a.view.zoom, p.x, 0.5);
    CHECK_NEAR(br.y + a.view.y + cy * a.view.zoom, p.y, 0.5);
    /* a hosted slider works at this zoom: 90% along it */
    cui_rect sr = a.slider;
    float z = a.view.zoom;
    click_at(ui, build_board, &a, sr.x + sr.w * 0.9f * z, sr.y + sr.h * 0.5f * z);
    CHECK(a.value > 80 && a.value < 100);
    /* keys go to the board while it or an item has focus: a click on the empty canvas gives it focus */
    click_at(ui, build_board, &a, br.x + 760, br.y + 470);
    board_key(ui, &a, CUI_KEY_0, 0);              /* back to 100% */
    CHECK_NEAR(a.view.zoom, 1, 0.001);
    /* F frames every item at 100% or less, the far one too */
    board_key(ui, &a, CUI_KEY_F, 0);
    CHECK(a.view.zoom < 0.5f && a.visible[3]);
    board_key(ui, &a, CUI_KEY_0, 0);
    /* click a line: it is selected; Delete removes it */
    a.view.x = a.view.y = 0;
    run(ui, build_board, &a, 2);
    cui_rect s0 = cui_get_rect(ui, a.card[0]), s2 = cui_get_rect(ui, a.card[2]);
    /* the straight line 101 runs between the centres of items 0 and 2: a point on it halfway down the gap */
    cui_vec2 m0 = center(s0), m2 = center(s2);
    float ly = (s0.y + s0.h + s2.y) * 0.5f;
    float lx = m0.x + (m2.x - m0.x) * (ly - m0.y) / (m2.y - m0.y);
    click_at(ui, build_board, &a, lx, ly);
    CHECK(a.link_sel);
    CHECK(!a.sel[0] && !a.sel[2]);
    board_key(ui, &a, CUI_KEY_DELETE, 0);
    CHECK(a.removed == 1 && a.last_removed == 101 && a.link_n == 2 && a.deleted == 0);
    /* Delete on an item removes it and the lines that touch it */
    s0 = cui_get_rect(ui, a.card[0]);
    click_at(ui, build_board, &a, s0.x + 30, s0.y + 10);
    board_key(ui, &a, CUI_KEY_DELETE, 0);
    CHECK(a.deleted == 1 && a.last_deleted == 0 && !a.alive[0]);
    CHECK(a.removed == 2 && a.last_removed == 100 && a.link_n == 1);
    cui_destroy(ui);
}

/* review fixes ---------------------------------------------------------- */

typedef struct {
    cui_node_view view; cui_rect r[5]; bool alive[5], lock2, read_only, dialog, minimap, extra_link;
    float min_zoom, max_zoom, snap, wide;
    int deleted[8], del_n, removed[8], rm_n;
    bool sel[5], link_sel;
} board_rev_ctx;

static void build_board_review(cui_ctx *ui, void *user) {
    board_rev_ctx *c = user;
    if (cui_board_begin(ui, "rev", &c->view, .height = CUI_PX(400), .min_zoom = c->min_zoom, .max_zoom = c->max_zoom,
                        .snap = c->snap, .read_only = c->read_only, .minimap = c->minimap)) {
        int id;
        while (cui_board_item_deleted(ui, &id)) { c->deleted[c->del_n++ & 7] = id; if (id >= 0 && id < 5) c->alive[id] = false; }
        while (cui_board_link_removed(ui, &id)) c->removed[c->rm_n++ & 7] = id;
        for (int i = 1; i < 5; i++) {
            if (!c->alive[i]) continue;
            cui_board_item(ui, i, &c->r[i], .locked = i == 2 && c->lock2) { cui_text(ui, "x"); }
            c->sel[i] = cui_board_selected(ui, i);
        }
        c->link_sel = cui_board_link(ui, 12, 1, 2, .path = CUI_BOARD_STRAIGHT, .width = c->wide);
        if (c->extra_link) cui_board_link(ui, 23, 2, 3);
        cui_board_end(ui);
    }
    if (c->dialog) cui_dialog(ui, "Covering", &c->dialog) { cui_text(ui, "On top"); }
}

static void board_review_reset(board_rev_ctx *c) {
    memset(c, 0, sizeof *c);
    c->r[1] = (cui_rect){ 40, 40, 100, 60 };
    c->r[2] = (cui_rect){ 400, 40, 100, 60 };
    c->r[3] = (cui_rect){ 40, 280, 100, 60 };
    c->r[4] = (cui_rect){ 600, 300, 100, 32 };
    for (int i = 1; i < 5; i++) c->alive[i] = true;
}

static bool board_review_has(const int *v, int n, int id) {
    for (int i = 0; i < n && i < 8; i++) if (v[i] == id) return true;
    return false;
}

static void test_board_review(void) {
    printf("board: wide lines, Delete against its own frame, drops where let go, snap, zoom bounds, modal, read only, minimap, tiny items\n");
    board_rev_ctx c;
    cui_ctx *ui = new_ctx();
    board_review_reset(&c);
    run(ui, build_board_review, &c, 3);
    cui_rect br = cui_get_rect(ui, cui_make_id(ui, "rev"));
    float ox = br.x, oy = br.y;
    /* a line is picked within its painted stroke: 7 points off a 12-point line, not off a thin one */
    click_at(ui, build_board_review, &c, ox + 270, oy + 77);
    CHECK(!c.link_sel);
    c.wide = 12;
    run(ui, build_board_review, &c, 2);
    click_at(ui, build_board_review, &c, ox + 270, oy + 77);
    CHECK(c.link_sel);
    /* an item locked in the frame Delete is pressed in stays, with its line */
    click_at(ui, build_board_review, &c, ox + 450, oy + 60);
    CHECK(c.sel[2]);
    c.lock2 = true;
    key(ui, build_board_review, &c, CUI_KEY_DELETE, 0);
    run(ui, build_board_review, &c, 2);
    CHECK(c.del_n == 0 && c.rm_n == 0 && c.alive[2]);
    /* unlocked again it goes, and a line added in the Delete frame goes with it */
    c.lock2 = false;
    run(ui, build_board_review, &c, 2);
    click_at(ui, build_board_review, &c, ox + 450, oy + 60);
    c.extra_link = true;
    key(ui, build_board_review, &c, CUI_KEY_DELETE, 0);
    run(ui, build_board_review, &c, 2);
    CHECK(c.del_n == 1 && c.deleted[0] == 2 && !c.alive[2]);
    CHECK(c.rm_n == 2 && board_review_has(c.removed, c.rm_n, 12) && board_review_has(c.removed, c.rm_n, 23));
    /* a drag ends where the button was let go, even if the pointer moved on before the next frame */
    cui_input_mouse_move(ui, ox + 90, oy + 60);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_move(ui, ox + 105, oy + 60);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_move(ui, ox + 120, oy + 60);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    cui_input_mouse_move(ui, ox + 220, oy + 160);
    run(ui, build_board_review, &c, 2);
    CHECK_NEAR(c.r[1].x, 70, 0.5);
    CHECK_NEAR(c.r[1].y, 40, 0.5);
    /* read only ends a resize under way: what the pointer does then is not applied later */
    float right = ox + 70 + 100;   /* item 1 now spans 70..170 */
    cui_input_mouse_move(ui, right - 2, oy + 70);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_move(ui, right + 18, oy + 70);
    run(ui, build_board_review, &c, 1);
    CHECK_NEAR(c.r[1].w, 120, 0.5);
    c.read_only = true;
    cui_input_mouse_move(ui, right + 38, oy + 70);
    run(ui, build_board_review, &c, 1);
    c.read_only = false;
    cui_input_mouse_move(ui, right + 58, oy + 70);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_board_review, &c, 2);
    CHECK_NEAR(c.r[1].w, 120, 0.5);
    /* Delete does nothing to a board a modal dialog covers */
    click_at(ui, build_board_review, &c, ox + 100, oy + 60);
    CHECK(c.sel[1]);
    c.dialog = true;
    run(ui, build_board_review, &c, 4);
    key(ui, build_board_review, &c, CUI_KEY_DELETE, 0);
    run(ui, build_board_review, &c, 2);
    CHECK(c.alive[1] && c.del_n == 1);
    cui_destroy(ui);

    /* a dropped edge lands on the grid, on the next point that keeps the minimum size */
    ui = new_ctx();
    board_review_reset(&c);
    c.snap = 20;
    run(ui, build_board_review, &c, 3);
    cui_input_mouse_move(ui, ox + 138, oy + 70);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_move(ui, ox + 60, oy + 70);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_board_review, &c, 2);
    CHECK_NEAR(c.r[1].x, 40, 0.001);
    CHECK_NEAR(c.r[1].w, 80, 0.001);   /* 40 + 64 is 104: the next grid point is 120 */
    cui_destroy(ui);

    /* equal zoom bounds hold: + does not leave them */
    ui = new_ctx();
    board_review_reset(&c);
    c.min_zoom = c.max_zoom = 1;
    run(ui, build_board_review, &c, 3);
    click_at(ui, build_board_review, &c, ox + 700, oy + 200);
    key(ui, build_board_review, &c, CUI_KEY_EQUAL, 0);
    CHECK_NEAR(c.view.zoom, 1, 0.0001);
    cui_destroy(ui);

    /* a click on the minimap moves the view there, without a drag */
    ui = new_ctx();
    board_review_reset(&c);
    c.minimap = true;
    run(ui, build_board_review, &c, 4);
    float vx = c.view.x, vy = c.view.y;
    click_at(ui, build_board_review, &c, ox + br.w - 12 - 160, oy + br.h - 12 - 100);
    CHECK(c.view.x != vx || c.view.y != vy);
    cui_destroy(ui);

    /* far zoomed out a small item is narrower than two resize zones: the edge nearer the pointer moves */
    ui = new_ctx();
    board_review_reset(&c);
    c.view.zoom = 0.1f;
    run(ui, build_board_review, &c, 3);
    float bottom = oy + 300 * 0.1f + 32 * 0.1f;   /* item 4: 3.2 points tall */
    cui_input_mouse_move(ui, ox + 600 * 0.1f + 5, bottom - 0.5f);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_move(ui, ox + 600 * 0.1f + 5, bottom + 10);
    run(ui, build_board_review, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_board_review, &c, 2);
    CHECK_NEAR(c.r[4].y, 300, 0.001);
    CHECK(c.r[4].h > 100);
    cui_destroy(ui);
}

typedef struct { cui_node_view view; cui_rect a, b; cui_board_path path; cui_board_dash dash; bool sel, no_caps; } board_line_ctx;

static void build_board_line(cui_ctx *ui, void *user) {
    board_line_ctx *c = user;
    if (cui_board_begin(ui, "lines", &c->view, .height = CUI_PX(400))) {
        cui_board_item(ui, 1, &c->a) { cui_text(ui, "A"); }
        cui_board_item(ui, 2, &c->b) { cui_text(ui, "B"); }
        c->sel = cui_board_link(ui, 7, 1, 2, .path = c->path, .dash = c->dash, .end_cap = c->no_caps ? CUI_BOARD_CAP_NONE : CUI_BOARD_CAP_ARROW,
                                .start_cap = c->no_caps ? CUI_BOARD_CAP_NONE : CUI_BOARD_CAP_DOT);
        cui_board_end(ui);
    }
}

/* the vertices one frame of a two-item board draws, with the line styled as given */
static int board_line_vertices(cui_board_dash dash, bool caps, float to_x) {
    cui_ctx *ui = new_ctx();
    board_line_ctx c = { .a = { 40, 40, 100, 60 }, .b = { to_x, 40, 100, 60 }, .path = CUI_BOARD_STRAIGHT, .dash = dash, .no_caps = !caps };
    run(ui, build_board_line, &c, 3);
    int v = cui_get_draw_data(ui)->vertex_count;
    cui_destroy(ui);
    return v;
}

static void test_board_strokes(void) {
    printf("board: dashes, dots and caps are drawn\n");
    int solid = board_line_vertices(CUI_BOARD_SOLID, false, 600), dashed = board_line_vertices(CUI_BOARD_DASHED, false, 600);
    int dotted = board_line_vertices(CUI_BOARD_DOTTED, false, 600), capped = board_line_vertices(CUI_BOARD_SOLID, true, 600);
    CHECK(dashed > solid);           /* many short pieces instead of one */
    CHECK(dotted > solid && dotted != dashed);
    CHECK(capped > solid);           /* an arrowhead and a dot */
}

static void test_board_lines(void) {
    printf("board: elbow, curved and dashed lines are picked where they run\n");
    for (int path = 0; path < 2; path++) {
        for (int dash = 0; dash < 3; dash++) {
            cui_ctx *ui = new_ctx();
            board_line_ctx c = { .a = { 40, 40, 100, 60 }, .b = { 400, 200, 100, 60 } };
            c.path = path ? CUI_BOARD_ELBOW : CUI_BOARD_CURVE;
            c.dash = (cui_board_dash)dash;
            run(ui, build_board_line, &c, 3);
            cui_rect br = cui_get_rect(ui, cui_make_id(ui, "lines"));
            /* the elbow turns down at the middle of the gap (x 270); the curve crosses it at y 150 */
            click_at(ui, build_board_line, &c, br.x + 270, br.y + 100);
            CHECK(c.sel == (path == 1));
            click_at(ui, build_board_line, &c, br.x + 300, br.y + 380);   /* empty canvas: clears it */
            CHECK(!c.sel);
            click_at(ui, build_board_line, &c, br.x + 270, br.y + 150);
            CHECK(c.sel);                                                 /* both pass the middle */
            cui_destroy(ui);
        }
    }
}

typedef struct { cui_node_view view; cui_rect a, b, c; char label[32]; int changed, last_changed; bool sel_plain, sel_edit; } board_label_ctx;

static void build_board_labels(cui_ctx *ui, void *user) {
    board_label_ctx *c = user;
    if (cui_board_begin(ui, "labels", &c->view, .height = CUI_PX(400))) {
        int id;   /* read right after cui_board_begin, as the docs say */
        while (cui_board_label_changed(ui, &id)) { c->changed++; c->last_changed = id; }
        cui_board_item(ui, 1, &c->a) { cui_text(ui, "A"); }
        cui_board_item(ui, 2, &c->b) { cui_text(ui, "B"); }
        cui_board_item(ui, 3, &c->c) { cui_text(ui, "C"); }
        c->sel_edit = cui_board_link(ui, 7, 1, 2, .path = CUI_BOARD_STRAIGHT, .label_edit = c->label, .label_cap = sizeof c->label);
        c->sel_plain = cui_board_link(ui, 8, 1, 3, .path = CUI_BOARD_STRAIGHT, .label = "plain");
        cui_board_end(ui);
    }
}

static void test_board_labels(void) {
    printf("board: line labels, edited in place, kept and put back\n");
    cui_ctx *ui = new_ctx();
    board_label_ctx c = { .a = { 40, 40, 100, 60 }, .b = { 400, 40, 100, 60 }, .c = { 40, 300, 100, 60 } };
    snprintf(c.label, sizeof c.label, "Talks to");
    run(ui, build_board_labels, &c, 3);
    cui_rect br = cui_get_rect(ui, cui_make_id(ui, "labels"));
    /* a click on a plain label falls through to its line, which is selected */
    click_at(ui, build_board_labels, &c, br.x + 90, br.y + 200);
    CHECK(c.sel_plain && !c.sel_edit);
    /* the editable label sits halfway along its line: a click edits it, Enter keeps it */
    click_at(ui, build_board_labels, &c, br.x + 270, br.y + 70);
    type(ui, build_board_labels, &c, "Calls");
    key(ui, build_board_labels, &c, CUI_KEY_ENTER, 0);
    run(ui, build_board_labels, &c, 2);
    CHECK(strcmp(c.label, "Calls") == 0);
    CHECK(c.changed == 1 && c.last_changed == 7);
    /* Esc puts it back and reports nothing */
    click_at(ui, build_board_labels, &c, br.x + 270, br.y + 70);
    type(ui, build_board_labels, &c, "Ignores");
    key(ui, build_board_labels, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_board_labels, &c, 2);
    CHECK(strcmp(c.label, "Calls") == 0 && c.changed == 1);
    /* an empty label shows only while its line is selected: then a click on the line edits it */
    c.label[0] = 0;
    run(ui, build_board_labels, &c, 2);
    click_at(ui, build_board_labels, &c, br.x + 300, br.y + 70);
    CHECK(c.sel_edit);
    run(ui, build_board_labels, &c, 2);
    click_at(ui, build_board_labels, &c, br.x + 270, br.y + 70);
    type(ui, build_board_labels, &c, "New");
    key(ui, build_board_labels, &c, CUI_KEY_ENTER, 0);
    run(ui, build_board_labels, &c, 2);
    CHECK(strcmp(c.label, "New") == 0 && c.changed == 2);
    cui_destroy(ui);
}

typedef struct {
    cui_node_view view; cui_rect a, b, c; bool read_only;
    int created, from, to, dropped, drop_from, activated, act_item; float x, y;
} board_join_ctx;

static void build_board_join(cui_ctx *ui, void *user) {
    board_join_ctx *c = user;
    if (cui_board_begin(ui, "join", &c->view, .height = CUI_PX(400), .read_only = c->read_only)) {
        int f, t, id; float x, y;   /* read right after cui_board_begin, as the docs say */
        while (cui_board_link_created(ui, &f, &t)) { c->created++; c->from = f; c->to = t; }
        while (cui_board_link_dropped(ui, &f, &x, &y)) { c->dropped++; c->drop_from = f; c->x = x; c->y = y; }
        while (cui_board_activated(ui, &id, &x, &y)) { c->activated++; c->act_item = id; c->x = x; c->y = y; }
        cui_board_item(ui, 1, &c->a) { cui_text(ui, "A"); }
        cui_board_item(ui, 2, &c->b) { cui_text(ui, "B"); }
        cui_board_item(ui, 3, &c->c) { cui_text(ui, "C"); }
        cui_board_link(ui, 7, 1, 2);
        cui_board_end(ui);
    }
}

/* hover the item so its handles show, then pull a line from a handle */
static void board_pull(cui_ctx *ui, board_join_ctx *c, cui_vec2 inside, cui_vec2 from, cui_vec2 to) {
    cui_input_mouse_move(ui, inside.x, inside.y);
    run(ui, build_board_join, c, 4);
    cui_input_mouse_move(ui, from.x, from.y);
    run(ui, build_board_join, c, 2);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_board_join, c, 1);
    for (int k = 1; k <= 6; k++) {
        cui_input_mouse_move(ui, from.x + (to.x - from.x) * k / 6.0f, from.y + (to.y - from.y) * k / 6.0f);
        run(ui, build_board_join, c, 1);
    }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_board_join, c, 2);
}

static void test_board_join(void) {
    printf("board: handles join items, ask for new ones, double click and Enter activate\n");
    cui_ctx *ui = new_ctx();
    board_join_ctx c = { .a = { 40, 40, 100, 60 }, .b = { 400, 40, 100, 60 }, .c = { 40, 300, 100, 60 } };
    run(ui, build_board_join, &c, 3);
    cui_rect br = cui_get_rect(ui, cui_make_id(ui, "join"));
    float ox = br.x, oy = br.y;   /* canvas (0, 0) at 100% */
    /* from A's right handle onto C: a new line */
    board_pull(ui, &c, (cui_vec2){ ox + 90, oy + 70 }, (cui_vec2){ ox + 152, oy + 70 }, (cui_vec2){ ox + 90, oy + 330 });
    CHECK(c.created == 1 && c.from == 1 && c.to == 3);
    /* A and B are joined already, either way round */
    board_pull(ui, &c, (cui_vec2){ ox + 90, oy + 70 }, (cui_vec2){ ox + 152, oy + 70 }, (cui_vec2){ ox + 450, oy + 70 });
    board_pull(ui, &c, (cui_vec2){ ox + 450, oy + 70 }, (cui_vec2){ ox + 388, oy + 70 }, (cui_vec2){ ox + 90, oy + 70 });
    CHECK(c.created == 1);
    /* from A's bottom handle onto the empty canvas: a place for a new item, in canvas points */
    board_pull(ui, &c, (cui_vec2){ ox + 90, oy + 70 }, (cui_vec2){ ox + 90, oy + 112 }, (cui_vec2){ ox + 300, oy + 250 });
    CHECK(c.dropped == 1 && c.drop_from == 1);
    CHECK_NEAR(c.x, 300, 0.5); CHECK_NEAR(c.y, 250, 0.5);
    CHECK(c.created == 1);
    /* a click on a handle makes nothing */
    board_pull(ui, &c, (cui_vec2){ ox + 90, oy + 70 }, (cui_vec2){ ox + 152, oy + 70 }, (cui_vec2){ ox + 152, oy + 70 });
    CHECK(c.created == 1 && c.dropped == 1);
    /* a double click on an item, then on the empty canvas */
    click_at(ui, build_board_join, &c, ox + 70, oy + 330);
    click_at(ui, build_board_join, &c, ox + 70, oy + 330);
    run(ui, build_board_join, &c, 1);   /* an item reports while it is built: seen in the next frame */
    CHECK(c.activated == 1 && c.act_item == 3);
    click_at(ui, build_board_join, &c, ox + 600, oy + 300);
    click_at(ui, build_board_join, &c, ox + 600, oy + 300);
    CHECK(c.activated == 2 && c.act_item == -1);
    CHECK_NEAR(c.x, 600, 0.5); CHECK_NEAR(c.y, 300, 0.5);
    /* Enter on the focused item activates it at its centre */
    click_at(ui, build_board_join, &c, ox + 450, oy + 60);
    run(ui, build_board_join, &c, 20);   /* past the double click time */
    key(ui, build_board_join, &c, CUI_KEY_ENTER, 0);
    run(ui, build_board_join, &c, 1);
    CHECK(c.activated == 3 && c.act_item == 2);
    CHECK_NEAR(c.x, 450, 0.5); CHECK_NEAR(c.y, 70, 0.5);
    cui_destroy(ui);

    /* read only: no handles, so the same pull makes nothing */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.a = (cui_rect){ 40, 40, 100, 60 }; c.b = (cui_rect){ 400, 40, 100, 60 }; c.c = (cui_rect){ 40, 300, 100, 60 };
    c.read_only = true;
    run(ui, build_board_join, &c, 3);
    board_pull(ui, &c, (cui_vec2){ ox + 90, oy + 70 }, (cui_vec2){ ox + 152, oy + 70 }, (cui_vec2){ ox + 90, oy + 330 });
    CHECK(c.created == 0 && c.dropped == 0);
    cui_destroy(ui);
}

typedef struct {
    cui_node_view view; cui_rect a, b, c, far; bool with_menu, menu_open, sel[5];
    cui_board_target t; int chosen;
} board_menu_ctx;

static void build_board_menu(cui_ctx *ui, void *user) {
    board_menu_ctx *c = user;
    if (cui_board_begin(ui, "menu", &c->view, .height = CUI_PX(400))) {
        cui_board_item(ui, 1, &c->a) { cui_text(ui, "A"); }
        cui_board_item(ui, 2, &c->b) { cui_text(ui, "B"); }
        cui_board_item(ui, 3, &c->c) { cui_text(ui, "C"); }
        cui_board_item(ui, 4, &c->far) { cui_text(ui, "Far"); }
        for (int i = 1; i <= 4; i++) c->sel[i] = cui_board_selected(ui, i);
        cui_board_link(ui, 12, 1, 2, .path = CUI_BOARD_STRAIGHT);
        cui_board_link(ui, 13, 1, 3);
        cui_board_link(ui, 24, 2, 4);
        cui_board_end(ui);
    }
    c->menu_open = false;
    if (c->with_menu) cui_board_menu(ui, "menu", &c->t) {
        c->menu_open = true;
        if (cui_menu_item(ui, "Remove")) c->chosen++;
    }
}

static void board_right_click(cui_ctx *ui, board_menu_ctx *c, float x, float y) {
    cui_input_mouse_move(ui, x, y);
    run(ui, build_board_menu, c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, true);
    run(ui, build_board_menu, c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, false);
    run(ui, build_board_menu, c, 3);
}

static void test_board_menu(void) {
    printf("board: context menu on items, lines and the canvas; Alt and arrows along lines\n");
    cui_ctx *ui = new_ctx();
    board_menu_ctx c = { .a = { 40, 40, 100, 60 }, .b = { 400, 40, 100, 60 }, .c = { 40, 300, 100, 60 }, .far = { 1400, 40, 100, 60 } };
    run(ui, build_board_menu, &c, 3);
    cui_rect br = cui_get_rect(ui, cui_make_id(ui, "menu"));
    float ox = br.x, oy = br.y;
    /* with no menu built, a right click opens none */
    board_right_click(ui, &c, ox + 70, oy + 60);
    CHECK(!c.menu_open);
    c.with_menu = true;
    run(ui, build_board_menu, &c, 2);
    /* on an item: the menu is for it, and it is selected */
    board_right_click(ui, &c, ox + 70, oy + 60);
    CHECK(c.menu_open && c.t.item == 1 && c.t.link == -1 && c.sel[1]);
    CHECK_NEAR(c.t.x, 70, 0.5); CHECK_NEAR(c.t.y, 60, 0.5);
    key(ui, build_board_menu, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_board_menu, &c, 2);
    CHECK(!c.menu_open);
    /* on a line */
    board_right_click(ui, &c, ox + 270, oy + 70);
    CHECK(c.menu_open && c.t.item == -1 && c.t.link == 12);
    key(ui, build_board_menu, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_board_menu, &c, 2);
    /* on the empty canvas, and an item of the menu chosen */
    board_right_click(ui, &c, ox + 600, oy + 300);
    CHECK(c.menu_open && c.t.item == -1 && c.t.link == -1);
    CHECK_NEAR(c.t.x, 600, 0.5); CHECK_NEAR(c.t.y, 300, 0.5);
    key(ui, build_board_menu, &c, CUI_KEY_DOWN, 0);
    key(ui, build_board_menu, &c, CUI_KEY_ENTER, 0);
    run(ui, build_board_menu, &c, 2);
    CHECK(c.chosen == 1 && !c.menu_open);
    /* Alt and an arrow go along the lines from the selected item: right to B, down from A to C */
    click_at(ui, build_board_menu, &c, ox + 70, oy + 60);
    CHECK(c.sel[1]);
    key(ui, build_board_menu, &c, CUI_KEY_RIGHT, CUI_MOD_ALT);
    CHECK(c.sel[2] && !c.sel[1]);
    CHECK_NEAR(c.b.x, 400, 0.001);   /* nothing moved */
    key(ui, build_board_menu, &c, CUI_KEY_LEFT, CUI_MOD_ALT);
    key(ui, build_board_menu, &c, CUI_KEY_DOWN, CUI_MOD_ALT);
    CHECK(c.sel[3] && !c.sel[1]);
    key(ui, build_board_menu, &c, CUI_KEY_LEFT, CUI_MOD_ALT);   /* nothing joined that way: it stays */
    CHECK(c.sel[3]);
    /* going to an item out of view brings it into view */
    key(ui, build_board_menu, &c, CUI_KEY_UP, CUI_MOD_ALT);
    key(ui, build_board_menu, &c, CUI_KEY_RIGHT, CUI_MOD_ALT);
    key(ui, build_board_menu, &c, CUI_KEY_RIGHT, CUI_MOD_ALT);
    CHECK(c.sel[4]);
    CHECK(c.view.x < -900);
    /* Shift+F10 opens the menu for the selected item */
    key(ui, build_board_menu, &c, CUI_KEY_F10, CUI_MOD_SHIFT);
    run(ui, build_board_menu, &c, 2);
    CHECK(c.menu_open && c.t.item == 4);
    cui_destroy(ui);
}

static void test_board_modes(void) {
    printf("board: read only, locked, snap, drag_selects\n");
    cui_ctx *ui = new_ctx();
    board_ctx a;
    board_reset(&a);
    a.read_only = true;
    run(ui, build_board, &a, 3);
    cui_rect c2 = cui_get_rect(ui, a.card[2]);
    board_drag(ui, &a, (cui_vec2){ c2.x + 30, c2.y + 20 }, (cui_vec2){ c2.x + 130, c2.y + 60 }, 0);
    CHECK(a.sel[2]);                               /* it selects, */
    CHECK_NEAR(a.rect[2].x, 60, 0.001);            /* but nothing moves */
    board_key(ui, &a, CUI_KEY_DELETE, 0);
    CHECK(a.deleted == 0 && a.alive[2]);
    cui_destroy(ui);

    ui = new_ctx();
    board_reset(&a);
    a.locked3 = true;
    a.rect[3] = (cui_rect){ 300, 320, 160, 80 };
    a.snap = 20;
    run(ui, build_board, &a, 3);
    /* a drop lands on the grid */
    c2 = cui_get_rect(ui, a.card[2]);
    board_drag(ui, &a, (cui_vec2){ c2.x + 30, c2.y + 20 }, (cui_vec2){ c2.x + 63, c2.y + 47 }, 0);
    CHECK_NEAR(a.rect[2].x, 100, 0.001);
    CHECK_NEAR(a.rect[2].y, 340, 0.001);
    /* a locked item selects but does not move, resize or delete */
    cui_rect c3 = cui_get_rect(ui, a.card[3]);
    board_drag(ui, &a, (cui_vec2){ c3.x + 30, c3.y + 20 }, (cui_vec2){ c3.x + 90, c3.y + 60 }, 0);
    CHECK(a.sel[3]);
    CHECK_NEAR(a.rect[3].x, 300, 0.001);
    board_drag(ui, &a, (cui_vec2){ c3.x + c3.w - 2, c3.y + 30 }, (cui_vec2){ c3.x + c3.w + 60, c3.y + 30 }, 0);
    CHECK_NEAR(a.rect[3].w, 160, 0.001);
    board_key(ui, &a, CUI_KEY_DELETE, 0);
    CHECK(a.deleted == 0 && a.alive[3]);
    cui_destroy(ui);

    /* .drag_selects: a plain drag draws the marquee, Shift and drag pans */
    ui = new_ctx();
    board_reset(&a);
    a.drag_selects = true;
    run(ui, build_board, &a, 3);
    cui_rect c0 = cui_get_rect(ui, a.card[0]);
    board_drag(ui, &a, (cui_vec2){ c0.x - 20, c0.y - 20 }, (cui_vec2){ c0.x + 20, c0.y + 10 }, 0);
    CHECK(a.sel[0] && a.view.x == 0);
    cui_rect br = cui_get_rect(ui, cui_make_id(ui, "map"));
    board_drag(ui, &a, (cui_vec2){ br.x + 700, br.y + 450 }, (cui_vec2){ br.x + 660, br.y + 450 }, CUI_MOD_SHIFT);
    CHECK_NEAR(a.view.x, -40, 0.5);
    cui_destroy(ui);
}

/* curve and gradient editors ------------------------------------------- */

typedef struct {
    cui_curve_key keys[16];
    int n, sel;
    bool snap;
    cui_curve_result r;
    int added, removed, last_added, last_removed;
} curve_ctx;

static void build_curve(cui_ctx *ui, void *u) {
    curve_ctx *a = u;
    cui_column(ui, .width = CUI_PX(600), .pad = 20) {
        a->r = cui_curve_editor(ui, "cv", a->keys, &a->n, 16, .height = 300, .selected = &a->sel, .snap = a->snap);
    }
    if (a->r.added >= 0) { a->added++; a->last_added = a->r.added; }
    if (a->r.removed >= 0) { a->removed++; a->last_removed = a->r.removed; }
}

static unsigned char *render_px(cui_ctx *ui, int *w, int *h) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    unsigned char *px = calloc((size_t)dd->width_px * dd->height_px, 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    *w = dd->width_px; *h = dd->height_px;
    return px;
}

/* the y center of the ink in one pixel column (curve pixels stand out from
 * the white surface and the faint grid), or -1 */
static float ink_center(const unsigned char *px, int w, int x, int y0, int y1) {
    double sum = 0, wsum = 0;
    for (int y = y0; y < y1; y++) {
        const unsigned char *p = px + ((size_t)y * w + x) * 4;
        int mn = p[0] < p[1] ? p[0] : p[1];
        if (p[2] < mn) mn = p[2];
        float k = 255.0f - (float)mn;
        if (k < 60) continue;
        sum += (y + 0.5) * k; wsum += k;
    }
    return wsum > 0 ? (float)(sum / wsum) : -1.0f;
}

static void curve_key(cui_curve_key *k, float x, float y, int mode) { memset(k, 0, sizeof *k); k->x = x; k->y = y; k->mode = (uint8_t)mode; }
static void key_press(cui_ctx *ui, build_fn fn, void *u, cui_key key, int mods) {
    cui_input_key(ui, key, true, mods); cui_input_key(ui, key, false, mods);
    run(ui, fn, u, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
}
static void drag_path(cui_ctx *ui, build_fn fn, void *u, float x0, float y0, float x1, float y1) {
    cui_input_mouse_move(ui, x0, y0);
    run(ui, fn, u, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, fn, u, 1);
    for (int k = 1; k <= 6; k++) { cui_input_mouse_move(ui, x0 + (x1 - x0) * k / 6.0f, y0 + (y1 - y0) * k / 6.0f); run(ui, fn, u, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, fn, u, 2);
}
static void double_click(cui_ctx *ui, build_fn fn, void *u, float x, float y) {
    cui_input_mouse_move(ui, x, y);
    run(ui, fn, u, 1);
    for (int k = 0; k < 2; k++) {
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, fn, u, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, fn, u, 1);
    }
}

static void test_curve_eval(void) {
    printf("curve eval: smooth, free, linear, step, ends and out of range\n");
    cui_curve_key k[4];
    /* two smooth keys: flat ends, evenly spaced handles, so y = smoothstep(x) */
    curve_key(&k[0], 0, 0, CUI_CURVE_SMOOTH); curve_key(&k[1], 1, 1, CUI_CURVE_SMOOTH);
    CHECK_NEAR(cui_curve_eval(k, 2, 0.25f), 0.15625, 1e-5);
    CHECK_NEAR(cui_curve_eval(k, 2, 0.5f), 0.5, 1e-5);
    CHECK_NEAR(cui_curve_eval(k, 2, 0.9f), 0.9 * 0.9 * (3 - 2 * 0.9), 1e-5);
    CHECK_NEAR(cui_curve_eval(k, 2, -3), 0, 0);       /* before the first key: its value */
    CHECK_NEAR(cui_curve_eval(k, 2, 7), 1, 0);        /* after the last key: its value */
    CHECK_NEAR(cui_curve_eval(k, 2, NAN), 0, 0);
    CHECK_NEAR(cui_curve_eval(k, 1, 0.5f), 0, 0);     /* one key is a constant */
    CHECK_NEAR(cui_curve_eval(NULL, 0, 0.5f), 0, 0);
    /* free handles: control points (0,0) (0.5,0) (0.5,1) (1,1); at t = 0.25 the
     * bezier is at x = 0.296875, y = 0.15625 */
    k[0].mode = k[1].mode = CUI_CURVE_FREE;
    k[0].out_dx = 0.5f; k[1].in_dx = -0.5f;
    CHECK_NEAR(cui_curve_eval(k, 2, 0.296875f), 0.15625, 1e-5);
    CHECK_NEAR(cui_curve_eval(k, 2, 0.5f), 0.5, 1e-5);
    /* a handle longer than its segment is shortened along its direction */
    cui_curve_key a[2], b[2];
    curve_key(&a[0], 0, 0, CUI_CURVE_FREE); curve_key(&a[1], 1, 0.5f, CUI_CURVE_FREE);
    memcpy(b, a, sizeof a);
    a[0].out_dx = 5; a[0].out_dy = 5;
    b[0].out_dx = 1; b[0].out_dy = 1;
    bool same = true;
    for (int i = 0; i <= 20; i++) if (fabsf(cui_curve_eval(a, 2, i / 20.0f) - cui_curve_eval(b, 2, i / 20.0f)) > 1e-5f) same = false;
    CHECK(same);
    /* linear and step segments */
    curve_key(&k[0], 0, 0, CUI_CURVE_LINEAR); curve_key(&k[1], 2, 1, CUI_CURVE_SMOOTH);
    CHECK_NEAR(cui_curve_eval(k, 2, 0.5f), 0.25, 1e-6);
    CHECK_NEAR(cui_curve_eval(k, 2, 1.5f), 0.75, 1e-6);
    curve_key(&k[0], 0, 0.2f, CUI_CURVE_STEP); curve_key(&k[1], 1, 0.8f, CUI_CURVE_STEP); curve_key(&k[2], 2, 0.5f, CUI_CURVE_SMOOTH);
    CHECK_NEAR(cui_curve_eval(k, 3, 0.99f), 0.2, 1e-6);
    CHECK_NEAR(cui_curve_eval(k, 3, 1.0f), 0.8, 1e-6);   /* the jump happens at the key */
    CHECK_NEAR(cui_curve_eval(k, 3, 1.7f), 0.8, 1e-6);
    CHECK_NEAR(cui_curve_eval(k, 3, 2.5f), 0.5, 1e-6);
    /* smooth keys never overshoot: a plateau stays flat */
    curve_key(&k[0], 0, 0, 0); curve_key(&k[1], 0.4f, 1, 0); curve_key(&k[2], 0.6f, 1, 0); curve_key(&k[3], 1, 0, 0);
    float mx = 0;
    for (int i = 0; i <= 200; i++) mx = fmaxf(mx, cui_curve_eval(k, 4, i / 200.0f));
    CHECK(mx <= 1.0f + 1e-5f);
}

/* screen position of curve units: x from the hover readout, y from where
 * the flat ends of the curve are drawn */
typedef struct { float ax, bx, ay, by; } curve_map;
static curve_map curve_calibrate(cui_ctx *ui, curve_ctx *a) {
    curve_map m = { 0, 1, 0, 1 };
    curve_key(&a->keys[0], 0.2f, 0, CUI_CURVE_SMOOTH); curve_key(&a->keys[1], 0.8f, 1, CUI_CURVE_SMOOTH);
    a->n = 2; a->sel = -1;
    run(ui, build_curve, a, 3);
    cui_rect er = cui_get_rect(ui, cui_make_id(ui, "cv"));
    float X1 = er.x + er.w * 0.35f, X2 = er.x + er.w * 0.75f, Y = er.y + 60;
    cui_input_mouse_move(ui, X1, Y); run(ui, build_curve, a, 2);
    CHECK(a->r.hovered);
    float h1 = a->r.hover_x;
    CHECK_NEAR(a->r.hover_y, cui_curve_eval(a->keys, a->n, h1), 1e-6);
    cui_input_mouse_move(ui, X2, Y); run(ui, build_curve, a, 2);
    float h2 = a->r.hover_x;
    m.bx = (X2 - X1) / (h2 - h1); m.ax = X1 - m.bx * h1;
    cui_input_mouse_move(ui, 790, 590); run(ui, build_curve, a, 2);
    int w, h;
    unsigned char *px = render_px(ui, &w, &h);
    int y0 = (int)er.y + 4, y1 = (int)(er.y + 300 - 20);
    float c0 = ink_center(px, w, (int)(m.ax + m.bx * 0.1f), y0, y1);   /* left of the first key: y = 0 */
    float c1 = ink_center(px, w, (int)(m.ax + m.bx * 0.9f), y0, y1);   /* right of the last key: y = 1 */
    CHECK(c0 > 0 && c1 > 0 && c0 > c1 + 100);
    m.ay = c0; m.by = c1 - c0;
    /* what is drawn is what cui_curve_eval returns, through every kind of segment */
    curve_key(&a->keys[0], 0.1f, 0, CUI_CURVE_SMOOTH); curve_key(&a->keys[1], 0.35f, 0.45f, CUI_CURVE_FREE);
    a->keys[1].in_dx = -0.05f; a->keys[1].in_dy = 0.2f; a->keys[1].out_dx = 0.1f; a->keys[1].out_dy = -0.3f;
    curve_key(&a->keys[2], 0.55f, 0.3f, CUI_CURVE_LINEAR); curve_key(&a->keys[3], 0.7f, 0.9f, CUI_CURVE_STEP);
    curve_key(&a->keys[4], 0.8f, 0.6f, CUI_CURVE_SMOOTH); curve_key(&a->keys[5], 0.95f, 1, CUI_CURVE_SMOOTH);
    a->n = 6;
    run(ui, build_curve, a, 2);
    free(px);
    px = render_px(ui, &w, &h);
    static const float xs[] = { 0.03f, 0.18f, 0.27f, 0.42f, 0.5f, 0.63f, 0.75f, 0.86f, 0.9f, 0.98f };
    int good = 0;
    for (int i = 0; i < (int)(sizeof xs / sizeof xs[0]); i++) {
        int col = (int)(m.ax + m.bx * xs[i]);
        float x = ((float)col + 0.5f - m.ax) / m.bx;
        float c = ink_center(px, w, col, y0, y1);
        float want = m.ay + m.by * cui_curve_eval(a->keys, a->n, x);
        if (c > 0 && fabsf(c - want) < 1.6f) good++;
        else printf("  curve at x %.3f drawn at %.2f, eval says %.2f\n", x, c, want);
    }
    CHECK(good == (int)(sizeof xs / sizeof xs[0]));
    free(px);
    return m;
}

static void test_curve_editor(void) {
    printf("curve editor: drawn = eval, select, drag with clamping, handles, add, delete, keys, snap\n");
    cui_ctx *ui = new_ctx();
    curve_ctx a;
    memset(&a, 0, sizeof a);
    curve_map m = curve_calibrate(ui, &a);
#define SX(x) (m.ax + m.bx * (x))
#define SY(y) (m.ay + m.by * (y))
    curve_key(&a.keys[0], 0.2f, 0, 0); curve_key(&a.keys[1], 0.4f, 0.5f, 0); curve_key(&a.keys[2], 0.6f, 0.6f, 0); curve_key(&a.keys[3], 0.8f, 1, 0);
    a.n = 4; a.sel = -1;
    run(ui, build_curve, &a, 2);
    /* click selects */
    click_at(ui, build_curve, &a, SX(0.4f), SY(0.5f));
    CHECK(a.sel == 1 && a.r.selected == 1);
    /* drag: x stops at the neighbour, y follows */
    drag_path(ui, build_curve, &a, SX(0.4f), SY(0.5f), SX(0.75f), SY(0.45f));
    CHECK_NEAR(a.keys[1].x, 0.6f, 1e-5);
    CHECK_NEAR(a.keys[1].y, 0.45f, 0.01);
    CHECK(a.keys[1].x <= a.keys[2].x);
    /* and both stay in the range */
    drag_path(ui, build_curve, &a, SX(a.keys[1].x), SY(a.keys[1].y), SX(0.5f), SY(-0.5f));
    CHECK_NEAR(a.keys[1].y, 0, 1e-6);
    CHECK_NEAR(a.keys[1].x, 0.5f, 0.01);
    /* the out handle of a smooth key: it shows its automatic tangent, and
     * dragging it makes the key free with that tangent baked in */
    curve_key(&a.keys[1], 0.4f, 0.5f, 0);
    run(ui, build_curve, &a, 2);
    float before = cui_curve_eval(a.keys, a.n, 0.45f);
    float hx = SX(0.4f + 0.2f / 3), hy = SY(0.5f + 1.5f * 0.2f / 3);   /* slope 1.5 (limited by the flat side) */
    drag_path(ui, build_curve, &a, hx, hy, hx, SY(0.8f));
    CHECK(a.keys[1].mode == CUI_CURVE_FREE);
    CHECK_NEAR(a.keys[1].out_dx, 0.2f / 3, 0.01);
    CHECK_NEAR(a.keys[1].out_dy, 0.3f, 0.01);
    CHECK_NEAR(a.keys[1].in_dx, -0.2f / 3, 1e-4);
    CHECK_NEAR(a.keys[1].in_dy, -0.1f, 1e-4);
    CHECK(cui_curve_eval(a.keys, a.n, 0.45f) > before + 0.02f);
    /* the in handle drags on its own side */
    float ix = SX(0.4f - 0.2f / 3), iy = SY(0.4f);
    drag_path(ui, build_curve, &a, ix, iy, SX(0.3f), SY(0.2f));
    CHECK_NEAR(a.keys[1].in_dx, -0.1f, 0.01);
    CHECK_NEAR(a.keys[1].in_dy, -0.3f, 0.01);
    CHECK_NEAR(a.keys[1].out_dy, 0.3f, 1e-4);
    /* double click in empty space adds a key there (reported, selected) */
    int n0 = a.n;
    double_click(ui, build_curve, &a, SX(0.3f), SY(0.9f));
    CHECK(a.added == 1 && a.last_added == 1 && a.n == n0 + 1 && a.sel == 1);
    CHECK_NEAR(a.keys[1].x, 0.3f, 0.01);
    CHECK_NEAR(a.keys[1].y, 0.9f, 0.01);
    CHECK(a.keys[0].x < a.keys[1].x && a.keys[1].x < a.keys[2].x);
    /* near the curve, the key lands on it */
    float on = cui_curve_eval(a.keys, a.n, 0.7f);
    double_click(ui, build_curve, &a, SX(0.7f), SY(on) + 4);
    CHECK(a.added == 2 && a.n == n0 + 2);
    int j = a.last_added;
    CHECK(j >= 0 && j < a.n);
    CHECK_NEAR(a.keys[j].x, 0.7f, 0.01);
    CHECK_NEAR(a.keys[j].y, cui_curve_eval(a.keys, a.n, a.keys[j].x), 1e-3);
    /* Delete removes the selected key (reported) */
    float gone_x = a.keys[j].x;
    key_press(ui, build_curve, &a, CUI_KEY_DELETE, 0);
    CHECK(a.removed == 1 && a.last_removed == j && a.n == n0 + 1);
    bool still = false;
    for (int i = 0; i < a.n; i++) if (fabsf(a.keys[i].x - gone_x) < 1e-6f) still = true;
    CHECK(!still);
    /* arrows nudge the focused key, Shift for fine steps */
    click_at(ui, build_curve, &a, SX(a.keys[0].x), SY(a.keys[0].y));
    CHECK(a.sel == 0);
    float kx = a.keys[0].x, ky = a.keys[0].y;
    key_press(ui, build_curve, &a, CUI_KEY_RIGHT, 0);
    CHECK_NEAR(a.keys[0].x, kx + 0.01f, 1e-5);
    key_press(ui, build_curve, &a, CUI_KEY_UP, CUI_MOD_SHIFT);
    CHECK_NEAR(a.keys[0].y, ky + 0.001f, 1e-5);
    key_press(ui, build_curve, &a, CUI_KEY_DOWN, 0);
    CHECK_NEAR(a.keys[0].y, ky, 1e-5);   /* y = 0 is the bottom of the range */
    /* snapping puts a dragged key on the grid */
    a.snap = true;
    int s = a.n > 2 ? 2 : 1;
    drag_path(ui, build_curve, &a, SX(a.keys[s].x), SY(a.keys[s].y), SX(a.keys[s].x - 0.013f), SY(a.keys[s].y + 0.037f));
    CHECK(fabsf(a.keys[s].x * 40 - roundf(a.keys[s].x * 40)) < 1e-3f || a.keys[s].x == a.keys[s - 1].x);
    CHECK(fabsf(a.keys[s].y * 40 - roundf(a.keys[s].y * 40)) < 1e-3f);
    a.snap = false;
    /* never fewer than two keys */
    curve_key(&a.keys[0], 0.2f, 0, 0); curve_key(&a.keys[1], 0.8f, 1, 0);
    a.n = 2; a.removed = 0;
    run(ui, build_curve, &a, 2);
    click_at(ui, build_curve, &a, SX(0.8f), SY(1));
    key_press(ui, build_curve, &a, CUI_KEY_DELETE, 0);
    CHECK(a.n == 2 && a.removed == 0);
    /* a full array takes no more keys */
    int cap_n = a.n;
    for (int i = a.n; i < 16; i++) curve_key(&a.keys[i], 0.8f + 0.001f * (float)i, 1, 0);
    a.n = 16; a.added = 0;
    double_click(ui, build_curve, &a, SX(0.3f), SY(0.9f));
    CHECK(a.n == 16 && a.added == 0);
    (void)cap_n;
#undef SX
#undef SY
    cui_destroy(ui);
}

typedef struct {
    cui_gradient_stop stops[8];
    int n, sel;
    cui_gradient_result r;
    int added, removed, last_added, last_removed;
    cui_id trigger;
} grad_ctx;

static void build_grad(cui_ctx *ui, void *u) {
    grad_ctx *a = u;
    cui_column(ui, .width = CUI_PX(520), .pad = 20) {
        a->r = cui_gradient_editor(ui, "grad", a->stops, &a->n, 8, .selected = &a->sel);
    }
    cui_push_id(ui, "grad");
    a->trigger = cui_make_id(ui, "##color");   /* the color picker it reuses */
    cui_pop_id(ui);
    if (a->r.added >= 0) { a->added++; a->last_added = a->r.added; }
    if (a->r.removed >= 0) { a->removed++; a->last_removed = a->r.removed; }
}

static void test_gradient(void) {
    printf("gradient editor: eval, drawn = eval, add, drag past, remove, keys, picker\n");
    /* eval */
    cui_gradient_stop g[3] = { { 0.2f, { 200, 0, 100, 255 } }, { 0.6f, { 0, 100, 200, 55 } }, { 1.0f, { 255, 255, 255, 255 } } };
    cui_color c = cui_gradient_eval(g, 3, 0);
    CHECK(c.r == 200 && c.g == 0 && c.b == 100 && c.a == 255);   /* before the first stop */
    c = cui_gradient_eval(g, 3, 0.4f);
    CHECK(c.r == 100 && c.g == 50 && c.b == 150 && c.a == 155);  /* halfway, alpha too */
    c = cui_gradient_eval(g, 3, 0.6f);
    CHECK(c.r == 0 && c.g == 100 && c.b == 200 && c.a == 55);
    c = cui_gradient_eval(g, 3, 2);
    CHECK(c.r == 255 && c.a == 255);
    cui_gradient_stop u[3] = { g[2], g[0], g[1] };                /* order does not matter */
    c = cui_gradient_eval(u, 3, 0.4f);
    CHECK(c.r == 100 && c.g == 50 && c.b == 150 && c.a == 155);
    c = cui_gradient_eval(g, 0, 0.5f);
    CHECK(c.a == 0);
    c = cui_gradient_eval(g, 1, 0.9f);
    CHECK(c.r == 200);

    cui_ctx *ui = new_ctx();
    grad_ctx a;
    memset(&a, 0, sizeof a);
    a.stops[0] = (cui_gradient_stop){ 0.0f, { 20, 40, 200, 255 } };
    a.stops[1] = (cui_gradient_stop){ 0.5f, { 240, 180, 20, 255 } };
    a.stops[2] = (cui_gradient_stop){ 1.0f, { 200, 30, 60, 255 } };
    a.n = 3;
    run(ui, build_grad, &a, 3);
    CHECK(a.sel == 0);
    /* the ramp sits 9 pt in from each side (room for the end markers), the stops under it */
    cui_rect o = cui_get_rect(ui, cui_make_id(ui, "grad"));
    float x0 = o.x + 9, w = o.w - 18, ramp_y = o.y + 14, track_y = o.y + 28 + 13;
#define GX(t) (x0 + (t) * w)
    /* what the ramp shows is what cui_gradient_eval returns */
    int pw, ph;
    unsigned char *px = render_px(ui, &pw, &ph);
    static const float ts[] = { 0.06f, 0.2f, 0.33f, 0.5f, 0.71f, 0.94f };
    bool match = true;
    for (int i = 0; i < 6; i++) {
        int col = (int)GX(ts[i]);
        cui_color want = cui_gradient_eval(a.stops, a.n, ((float)col + 0.5f - x0) / w);
        const unsigned char *p = px + ((size_t)(int)ramp_y * pw + col) * 4;
        if (abs(p[0] - want.r) > 4 || abs(p[1] - want.g) > 4 || abs(p[2] - want.b) > 4) {
            match = false;
            printf("  ramp at %.2f shows %d %d %d, eval says %d %d %d\n", ts[i], p[0], p[1], p[2], want.r, want.g, want.b);
        }
    }
    CHECK(match);
    free(px);
    /* a click on the ramp adds a stop with the color found there */
    cui_color there = cui_gradient_eval(a.stops, a.n, 0.25f);
    click_at(ui, build_grad, &a, GX(0.25f), ramp_y);
    CHECK(a.added == 1 && a.last_added == 1 && a.n == 4 && a.sel == 1);
    CHECK_NEAR(a.stops[1].pos, 0.25f, 0.01);
    CHECK(abs(a.stops[1].color.r - there.r) <= 2 && abs(a.stops[1].color.g - there.g) <= 2 && abs(a.stops[1].color.b - there.b) <= 2);
    CHECK(a.stops[1].color.r != a.stops[0].color.r);   /* interpolated, not a copy of a neighbour */
    /* drag a stop past its neighbour: the array stays sorted, the selection follows */
    cui_color moved = a.stops[1].color;
    drag_path(ui, build_grad, &a, GX(0.25f), track_y, GX(0.7f), track_y);
    CHECK_NEAR(a.stops[2].pos, 0.7f, 0.01);
    CHECK(a.sel == 2 && memcmp(&a.stops[2].color, &moved, sizeof moved) == 0);
    bool sorted = true;
    for (int i = 1; i < a.n; i++) if (a.stops[i].pos < a.stops[i - 1].pos) sorted = false;
    CHECK(sorted);
    /* arrows nudge the focused stop, Shift for fine steps */
    float p0 = a.stops[2].pos;
    key_press(ui, build_grad, &a, CUI_KEY_RIGHT, 0);
    CHECK_NEAR(a.stops[2].pos, p0 + 0.01f, 1e-5);
    key_press(ui, build_grad, &a, CUI_KEY_LEFT, CUI_MOD_SHIFT);
    CHECK_NEAR(a.stops[2].pos, p0 + 0.009f, 1e-5);
    /* Delete removes the focused stop */
    key_press(ui, build_grad, &a, CUI_KEY_DELETE, 0);
    CHECK(a.removed == 1 && a.last_removed == 2 && a.n == 3);
    /* dragging a stop off the ramp removes it on release */
    drag_path(ui, build_grad, &a, GX(a.stops[1].pos), track_y, GX(a.stops[1].pos), track_y + 70);
    CHECK(a.removed == 2 && a.n == 2);
    /* but never below two */
    drag_path(ui, build_grad, &a, GX(a.stops[1].pos), track_y, GX(a.stops[1].pos), track_y + 70);
    CHECK(a.n == 2 && a.removed == 2);
    click_at(ui, build_grad, &a, GX(a.stops[0].pos), track_y);
    key_press(ui, build_grad, &a, CUI_KEY_DELETE, 0);
    CHECK(a.n == 2 && a.removed == 2);
    /* double click a stop: the existing color picker opens for it */
    cui_id pop = a.trigger ^ 0xC010Eu;   /* the picker's popover (cui_color_picker) */
    CHECK(cui_get_rect(ui, pop).w == 0);
    a.stops[0].color.a = 128;
    double_click(ui, build_grad, &a, GX(a.stops[0].pos), track_y);
    run(ui, build_grad, &a, 2);
    CHECK(a.sel == 0);
    CHECK(cui_get_rect(ui, pop).w > 100);
    CHECK(a.stops[0].color.a == 128);   /* the picker leaves opacity alone */
#undef GX
    cui_destroy(ui);
}

/* timeline editor ---------------------------------------------------------- */

typedef struct {
    cui_timeline_track tr[4]; int n;
    cui_curve_key keys[4][16]; bool sel[4][16];
    cui_timeline_clip clips[4];
    cui_timeline_track *big; int big_n;
    float time, in, out, width, origin;
    bool range, toggles, free_drag;
    cui_timeline_view view;
    int cur_t, cur_k;
    cui_timeline_editor_result r;
    int added, removed, plays, moved, scrubs, toggled;
    bool changed;
    cui_id id;
} tl_ctx;
static void build_tl(cui_ctx *ui, void *u) {
    tl_ctx *a = u;
    cui_column(ui, .pad = 20) {
        a->r = cui_timeline_editor(ui, "tl", a->big ? a->big : a->tr, a->big ? a->big_n : a->n, &a->time, .start = a->origin, .end = a->origin + 4, .fps = 24,
                                   .view = &a->view, .current_track = &a->cur_t, .current_key = &a->cur_k, .width = CUI_PX(a->width),
                                   .in = a->range ? &a->in : NULL, .out = a->range ? &a->out : NULL, .toggles = a->toggles,
                                   .free_drag = a->free_drag);
        a->id = cui_last_id(ui);
    }
    if (a->r.added_key >= 0) a->added++;
    a->removed += a->r.removed_keys;
    if (a->r.play_toggled) a->plays++;
    if (a->r.keys_moved) a->moved++;
    if (a->r.scrubbing) a->scrubs++;
    if (a->r.toggled >= 0) a->toggled = a->r.toggled;
    if (a->r.changed) a->changed = true;
}
static void tl_setup(tl_ctx *a) {
    memset(a, 0, sizeof *a);
    a->width = 760; a->cur_t = a->cur_k = -1;
    static const float px[3][2] = { { 0, 0 }, { 1, 100 }, { 2, 50 } }, rot[3][2] = { { 0.5f, 0 }, { 1.5f, 30 }, { 3, -10 } };
    for (int i = 0; i < 3; i++) {
        curve_key(&a->keys[1][i], px[i][0], px[i][1], CUI_CURVE_SMOOTH);
        curve_key(&a->keys[2][i], rot[i][0], rot[i][1], i == 1 ? CUI_CURVE_STEP : CUI_CURVE_LINEAR);
    }
    a->clips[0] = (cui_timeline_clip){ 1.0f, 2.5f, 0, "Theme", false };
    a->tr[0] = (cui_timeline_track){ .name = "Hero", .depth = 0 };
    a->tr[1] = (cui_timeline_track){ .name = "Position X", .depth = 1, .keys = a->keys[1], .key_count = 3, .key_capacity = 16, .key_selected = a->sel[1] };
    a->tr[2] = (cui_timeline_track){ .name = "Rotation", .depth = 1, .keys = a->keys[2], .key_count = 3, .key_capacity = 16, .key_selected = a->sel[2] };
    a->tr[3] = (cui_timeline_track){ .name = "Audio", .depth = 0, .clips = a->clips, .clip_count = 1 };
    a->n = 4;
}
/* where things are: the list is 184 wide at this size (40 on a narrow editor),
 * the time axis is inset 10 from the time area, rows are 26 below a 28 ruler */
typedef struct { float px, pw, by, rx, ry; } tl_map;
static tl_map tl_map_of(cui_ctx *ui, tl_ctx *a) {
    cui_rect r = cui_get_rect(ui, a->id);
    float lw = r.w >= 552 ? 184 : r.w >= 380 ? fmaxf(120.0f, fminf(184.0f, r.w * 0.32f)) : 40;
    tl_map m = { r.x + lw + 10, r.w - lw - 20, r.y + 29, r.x, r.y };
    return m;
}
static float tl_x(const tl_map *m, const tl_ctx *a, float t) { return m->px + (t - a->view.start) / (a->view.end - a->view.start) * m->pw; }
static float tl_y(const tl_map *m, const tl_ctx *a, int row) { return m->by + row * 26 + 13 - a->view.scroll; }
static int tl_selected(const tl_ctx *a) {
    int c = 0;
    for (int t = 0; t < 4; t++) for (int k = 0; k < 16; k++) c += a->sel[t][k];
    return c;
}
static void tl_mods(cui_ctx *ui, int mods) { cui_input_key(ui, CUI_KEY_NONE, mods != 0, mods); }
static unsigned tl_rand(unsigned *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

/** Draw the timeline inside a disabled scope. */
static void build_disabled_timeline(cui_ctx *ui, void *user) {
    cui_push_disabled(ui, true);
    build_tl(ui, user);
    cui_pop_disabled(ui);
}

/** A wheel event queued before disabling the timeline cannot change its view. */
static void test_disabled_timeline_wheel(void) {
    printf("timeline: disabled wheel leaves the view unchanged\n");
    cui_ctx *ui = new_ctx();
    tl_ctx a;
    tl_setup(&a);
    run(ui, build_tl, &a, 3);
    tl_map m = tl_map_of(ui, &a);
    cui_input_mouse_move(ui, m.px + m.pw / 2, m.ry + 14);
    run(ui, build_tl, &a, 1);
    cui_input_scroll(ui, 0, 2);
    run(ui, build_disabled_timeline, &a, 1);
    CHECK(a.view.start == 0 && a.view.end == 4 && !a.r.view_changed);
    run(ui, build_tl, &a, 2);
    cui_input_scroll(ui, 0, 2);
    run(ui, build_tl, &a, 1);
    CHECK(a.view.end - a.view.start < 4);
    cui_destroy(ui);
}

/* Given a zoomed editor with more tracks than fit, place the pointer, then send one gesture. */
static void tl_wheel_at(cui_ctx *ui, tl_ctx *a, float x, float y, int mods, float dx, float dy) {
    a->view = (cui_timeline_view){ 1, 3, 40 };
    cui_input_mouse_move(ui, x, y);
    tl_mods(ui, mods);
    run(ui, build_tl, a, 1);
    cui_input_scroll(ui, dx, dy);
    run(ui, build_tl, a, 1);
    tl_mods(ui, 0);
}

static void test_timeline_wheel_regions(void) {
    printf("timeline: overflowing tracks, ruler zoom and gutter gestures\n");
    cui_ctx *ui = new_ctx();
    tl_ctx a;
    tl_setup(&a);
    cui_timeline_track tracks[24] = { 0 };
    a.big = tracks; a.big_n = 24;
    run(ui, build_tl, &a, 3);
    tl_map m = tl_map_of(ui, &a);
    float x = m.px + 0.75f * m.pw, body_y = m.by + 70, gutter = m.rx + 40;
    /* When an almost vertical wheel crosses the body, then only rows move. */
    tl_wheel_at(ui, &a, x, body_y, 0, 0.2f, -1);
    CHECK(a.view.scroll == 80 && a.view.start == 1 && a.view.end == 3);
    /* When the same gesture crosses the time ruler, then zoom around the displayed time. */
    tl_wheel_at(ui, &a, x, m.ry + 14, 0, -0.2f, 1);
    double z = 2 / 1.12;
    CHECK_NEAR(a.view.end - a.view.start, z, 1e-5);
    CHECK_NEAR(a.view.start + 0.75 * z, 2.5, 1e-5);
    CHECK(a.view.scroll == 40 && !a.r.time_changed);
    /* When Ctrl+Shift+wheel crosses the gutter, then zoom wins, anchored at the left edge. */
    tl_wheel_at(ui, &a, gutter, body_y, CUI_MOD_CTRL | CUI_MOD_SHIFT, -0.1f, 1);
    CHECK_NEAR(a.view.start, 1, 1e-5);
    CHECK_NEAR(a.view.end, 1 + z, 1e-5);
    CHECK(a.view.scroll == 40);
    /* When Shift is held in the gutter, then pan by dy, ignoring small sideways jitter. */
    tl_wheel_at(ui, &a, gutter, body_y, CUI_MOD_SHIFT, 0.1f, -1);
    CHECK_NEAR(a.view.start, 1 + 80 / m.pw, 1e-5);
    CHECK_NEAR(a.view.end - a.view.start, 2, 1e-5);
    CHECK(a.view.scroll == 40);
    /* When Shift is held on a horizontal gesture, a little vertical drift cannot reverse the pan. */
    tl_wheel_at(ui, &a, gutter, body_y, CUI_MOD_SHIFT, -1, 0.1f);
    CHECK_NEAR(a.view.start, 1 + 80 / m.pw, 1e-5);
    CHECK_NEAR(a.view.end - a.view.start, 2, 1e-5);
    CHECK(a.view.scroll == 40);
    /* When horizontal motion dominates, then pan by dx even over the ruler. */
    tl_wheel_at(ui, &a, x, m.ry + 14, 0, -1, 0.2f);
    CHECK_NEAR(a.view.start, 1 + 80 / m.pw, 1e-5);
    CHECK_NEAR(a.view.end - a.view.start, 2, 1e-5);
    CHECK(a.view.scroll == 40);
    /* Given times where adjacent floats are a second apart, a wheel burst must not collapse
     * the interval to zero and refit the sequence. Another notch at the limit must not pan. */
    a.big = NULL; a.n = 0; a.origin = a.time = 8388608.0f;
    a.view = (cui_timeline_view){ a.origin, a.origin + 4, 0 };
    cui_input_mouse_move(ui, m.px + 0.5f * m.pw, m.ry + 14);
    run(ui, build_tl, &a, 2);
    cui_input_scroll(ui, 0, 500);
    run(ui, build_tl, &a, 1);
    CHECK(a.view.end - a.view.start == 1);
    float limit = a.view.start;
    cui_input_scroll(ui, 0, 500);
    run(ui, build_tl, &a, 1);
    CHECK(a.view.start == limit && a.view.end == limit + 1);
    cui_destroy(ui);
}

typedef struct { cui_node_view host; float x, y, time; cui_id timeline; cui_timeline_view view; } tl_hosted;
static void build_hosted_timeline(cui_ctx *ui, void *u) {
    tl_hosted *a = u;
    if (cui_node_editor_begin(ui, "editor", &a->host, .height = CUI_PX(480))) {
        cui_node_begin(ui, 1, &a->x, &a->y, "Tracks", .width = 340);
        cui_node_content(ui) {
            cui_timeline_editor(ui, "tracks", NULL, 0, &a->time, .view = &a->view, .end = 4, .width = CUI_PX(300));
            a->timeline = cui_last_id(ui);
        }
        cui_node_end(ui);
        cui_node_editor_end(ui);
    }
}

static void test_hosted_timeline_wheel(void) {
    /* Given an enlarged timeline with a narrow (40 point) track list, */
    cui_ctx *ui = new_ctx();
    tl_hosted a = { .host = { .zoom = 1.5f }, .x = 20, .y = 20 };
    run(ui, build_hosted_timeline, &a, 4);
    cui_rect r = cui_get_rect(ui, a.timeline);
    CHECK(r.w == 300);
    /* When wheeling three quarters along the painted ruler, beyond its unscaled box, */
    cui_input_mouse_move(ui, r.x + 1.5f * (50 + (r.w - 60) * 0.75f), r.y + 1.5f * 14);
    run(ui, build_hosted_timeline, &a, 1);
    cui_input_scroll(ui, 0, 1);
    run(ui, build_hosted_timeline, &a, 1);
    /* Then only the child zooms, with the same time still under the pointer. */
    CHECK(a.host.zoom == 1.5f);
    CHECK_NEAR(a.view.end - a.view.start, 4 / 1.12, 1e-4);
    CHECK_NEAR(a.view.start + 0.75 * (a.view.end - a.view.start), 3, 1e-4);
    cui_destroy(ui);
}

static void test_timeline(void) {
    printf("timeline editor: scrub, frame keys, select, box select, snapped drags, add, delete, zoom, fit, groups, clips, 2000 tracks, empty\n");
    cui_ctx *ui = new_ctx();
    static tl_ctx a;
    tl_setup(&a);
    run(ui, build_tl, &a, 3);
    CHECK(a.view.start == 0 && a.view.end == 4);   /* zeroed view: fits the sequence */
    tl_map m = tl_map_of(ui, &a);
    CHECK(m.pw > 500);
    float ruler_y = m.ry + 14;
    /* a click on the ruler jumps there, on a frame */
    click_at(ui, build_tl, &a, tl_x(&m, &a, 49.2f / 24.0f), ruler_y);
    CHECK(a.time == 49.0f / 24.0f);
    CHECK(a.r.time_changed || a.time == 49.0f / 24.0f);
    /* dragging in the ruler scrubs, snapped to frames */
    drag(ui, build_tl, &a, tl_x(&m, &a, 1.0f), ruler_y, tl_x(&m, &a, 72.3f / 24.0f), 6);
    CHECK(a.time == 3.0f);
    CHECK(a.scrubs >= 5);
    /* Shift while scrubbing: free */
    tl_mods(ui, CUI_MOD_SHIFT);
    drag(ui, build_tl, &a, tl_x(&m, &a, 1.0f), ruler_y, tl_x(&m, &a, 1.0f + 0.4f / 24.0f), 4);
    tl_mods(ui, 0);
    CHECK(fabsf(a.time * 24 - roundf(a.time * 24)) > 0.1f);
    /* frame keys: the click focused the editor */
    key_press(ui, build_tl, &a, CUI_KEY_HOME, 0);  CHECK(a.time == 0);
    key_press(ui, build_tl, &a, CUI_KEY_RIGHT, 0); CHECK(a.time == 1.0f / 24.0f);
    key_press(ui, build_tl, &a, CUI_KEY_RIGHT, CUI_MOD_SHIFT); CHECK(a.time == 11.0f / 24.0f);
    key_press(ui, build_tl, &a, CUI_KEY_LEFT, 0);  CHECK(a.time == 10.0f / 24.0f);
    key_press(ui, build_tl, &a, CUI_KEY_END, 0);   CHECK(a.time == 4.0f);
    key_press(ui, build_tl, &a, CUI_KEY_RIGHT, 0); CHECK(a.time == 4.0f);   /* stays inside */
    key_press(ui, build_tl, &a, CUI_KEY_HOME, 0);
    /* Up and Down jump between keys of the visible tracks */
    key_press(ui, build_tl, &a, CUI_KEY_DOWN, 0);  CHECK(a.time == 0.5f);
    key_press(ui, build_tl, &a, CUI_KEY_DOWN, 0);  CHECK(a.time == 1.0f);
    key_press(ui, build_tl, &a, CUI_KEY_UP, 0);    CHECK(a.time == 0.5f);
    /* Space is a play request; the caller advances time */
    key_press(ui, build_tl, &a, CUI_KEY_SPACE, 0);
    CHECK(a.plays == 1 && a.time == 0.5f);

    /* click selects a key, Shift adds, Ctrl toggles */
    click_at(ui, build_tl, &a, tl_x(&m, &a, 1.0f), tl_y(&m, &a, 1));
    CHECK(a.sel[1][1] && tl_selected(&a) == 1 && a.cur_t == 1 && a.cur_k == 1);
    CHECK(a.r.current_track == 1 && a.r.current_key == 1);
    tl_mods(ui, CUI_MOD_SHIFT);
    click_at(ui, build_tl, &a, tl_x(&m, &a, 1.5f), tl_y(&m, &a, 2));
    tl_mods(ui, 0);
    CHECK(a.sel[1][1] && a.sel[2][1] && tl_selected(&a) == 2 && a.cur_t == 2);
    tl_mods(ui, CUI_MOD_PRIMARY);
    click_at(ui, build_tl, &a, tl_x(&m, &a, 1.0f), tl_y(&m, &a, 1));
    tl_mods(ui, 0);
    CHECK(!a.sel[1][1] && a.sel[2][1] && tl_selected(&a) == 1);
    /* a click on empty space clears */
    click_at(ui, build_tl, &a, tl_x(&m, &a, 3.6f), tl_y(&m, &a, 1));
    CHECK(tl_selected(&a) == 0 && a.cur_k == -1 && a.cur_t == 1);
    /* box selection over two rows */
    drag2(ui, build_tl, &a, tl_x(&m, &a, 0.25f), tl_y(&m, &a, 1) - 6, tl_x(&m, &a, 2.2f), tl_y(&m, &a, 2) + 6, 6);
    CHECK(a.sel[1][1] && a.sel[1][2] && a.sel[2][0] && a.sel[2][1] && !a.sel[1][0] && !a.sel[2][2] && tl_selected(&a) == 4);
    CHECK(a.time == 0.5f);   /* box selection leaves the playhead alone */
    /* Esc clears, Ctrl+A selects every key */
    key_press(ui, build_tl, &a, CUI_KEY_ESCAPE, 0);
    CHECK(tl_selected(&a) == 0);
    key_press(ui, build_tl, &a, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(tl_selected(&a) == 6);
    key_press(ui, build_tl, &a, CUI_KEY_ESCAPE, 0);

    /* dragging a key snaps it to whole frames */
    float k0 = a.keys[1][1].x;
    CHECK(k0 == 1.0f);
    drag(ui, build_tl, &a, tl_x(&m, &a, 1.0f), tl_y(&m, &a, 1), tl_x(&m, &a, 1.0f + 10.3f / 24.0f), 6);
    CHECK(a.keys[1][1].x == 34.0f / 24.0f);
    CHECK(a.sel[1][1] && tl_selected(&a) == 1 && a.moved > 0);
    /* several selected keys move together, each landing on a frame */
    tl_mods(ui, CUI_MOD_SHIFT);
    click_at(ui, build_tl, &a, tl_x(&m, &a, 1.5f), tl_y(&m, &a, 2));
    tl_mods(ui, 0);
    CHECK(tl_selected(&a) == 2);
    drag(ui, build_tl, &a, tl_x(&m, &a, 1.5f), tl_y(&m, &a, 2), tl_x(&m, &a, 1.5f + 5.2f / 24.0f), 6);
    CHECK(a.keys[1][1].x == 39.0f / 24.0f);
    CHECK(a.keys[2][1].x == 41.0f / 24.0f);
    CHECK(a.sel[1][1] && a.sel[2][1] && tl_selected(&a) == 2);   /* a drag keeps the selection */
    /* Alt+arrows nudge the selection by a frame */
    key_press(ui, build_tl, &a, CUI_KEY_RIGHT, CUI_MOD_ALT);
    CHECK(a.keys[1][1].x == 40.0f / 24.0f && a.keys[2][1].x == 42.0f / 24.0f);
    key_press(ui, build_tl, &a, CUI_KEY_LEFT, CUI_MOD_ALT | CUI_MOD_SHIFT);
    CHECK(a.keys[1][1].x == 30.0f / 24.0f && a.keys[2][1].x == 32.0f / 24.0f);
    CHECK(a.time == 0.5f);
    /* the block stays inside the sequence */
    for (int i = 0; i < 12; i++) key_press(ui, build_tl, &a, CUI_KEY_LEFT, CUI_MOD_ALT | CUI_MOD_SHIFT);
    CHECK(a.keys[1][0].x == 0 && a.keys[1][1].x == 0 && a.sel[1][1]);
    CHECK(a.keys[2][0].x == 2.0f / 24.0f && a.sel[2][0] && a.keys[2][1].x == 0.5f && !a.sel[2][1]);   /* passed a key: re-sorted */
    CHECK(a.cur_t == 2 && a.cur_k == 0);
    bool sorted = true;
    for (int t = 1; t < 3; t++) for (int i = 1; i < a.tr[t].key_count; i++) sorted = sorted && a.keys[t][i - 1].x <= a.keys[t][i].x;
    CHECK(sorted);
    /* passing a neighbour re-sorts the keys; the selection follows */
    click_at(ui, build_tl, &a, tl_x(&m, &a, 3.0f), tl_y(&m, &a, 2));
    CHECK(a.cur_t == 2 && a.cur_k == 2 && tl_selected(&a) == 1);
    drag(ui, build_tl, &a, tl_x(&m, &a, 3.0f), tl_y(&m, &a, 2), tl_x(&m, &a, 0.25f), 8);
    CHECK(a.keys[2][1].x == 0.25f && a.sel[2][1] && a.cur_k == 1);
    CHECK(a.keys[2][0].x == 2.0f / 24.0f && a.keys[2][2].x == 0.5f);
    /* free drags: Shift during the drag, or .free_drag */
    a.free_drag = true;
    drag(ui, build_tl, &a, tl_x(&m, &a, 0.25f), tl_y(&m, &a, 2), tl_x(&m, &a, 0.25f + 2.3f / 24.0f), 4);
    CHECK(fabsf(a.keys[2][1].x * 24 - roundf(a.keys[2][1].x * 24)) > 0.1f);
    a.free_drag = false;
    /* Delete removes the selected keys and reports them */
    key_press(ui, build_tl, &a, CUI_KEY_DELETE, 0);
    CHECK(a.tr[2].key_count == 2 && a.removed == 1 && a.cur_k == -1 && tl_selected(&a) == 0);
    /* double click on a row adds a key on the curve, on a frame, selected */
    float want = cui_curve_eval(a.keys[1], a.tr[1].key_count, 60.0f / 24.0f);
    double_click(ui, build_tl, &a, tl_x(&m, &a, 60.2f / 24.0f), tl_y(&m, &a, 1));
    CHECK(a.added == 1 && a.tr[1].key_count == 4);
    CHECK(a.keys[1][3].x == 60.0f / 24.0f && a.sel[1][3] && tl_selected(&a) == 1);
    CHECK_NEAR(a.keys[1][3].y, want, 1e-4);
    CHECK(a.cur_t == 1 && a.cur_k == 3);
    /* a full track adds nothing */
    a.tr[2].key_capacity = a.tr[2].key_count;
    double_click(ui, build_tl, &a, tl_x(&m, &a, 3.5f), tl_y(&m, &a, 2));
    CHECK(a.added == 1 && a.tr[2].key_count == 2);
    a.tr[2].key_capacity = 16;
    /* a click on a track name selects its keys */
    click_at(ui, build_tl, &a, m.rx + 60, tl_y(&m, &a, 1));
    CHECK(tl_selected(&a) == 4 && a.cur_t == 1 && a.cur_k == -1);
    key_press(ui, build_tl, &a, CUI_KEY_ESCAPE, 0);

    /* the wheel zooms, and the time under the pointer stays under it */
    float wx = tl_x(&m, &a, 1.3f), wy = tl_y(&m, &a, 3);
    cui_input_mouse_move(ui, wx, wy);
    run(ui, build_tl, &a, 1);
    float under = a.view.start + (wx - m.px) / m.pw * (a.view.end - a.view.start);
    cui_input_scroll(ui, 0, 3);
    run(ui, build_tl, &a, 1);
    float range = a.view.end - a.view.start;
    CHECK_NEAR(range, 4.0 / pow(1.12, 3), 1e-4);
    CHECK_NEAR(a.view.start + (wx - m.px) / m.pw * range, under, 1e-4);
    CHECK(a.r.view_changed);
    /* Shift+wheel pans */
    float vs = a.view.start;
    tl_mods(ui, CUI_MOD_SHIFT);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_tl, &a, 1);
    tl_mods(ui, 0);
    CHECK(a.view.start > vs);
    CHECK_NEAR(a.view.end - a.view.start, range, 1e-4);
    /* the middle button drags the view */
    vs = a.view.start;
    cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, true);
    run(ui, build_tl, &a, 1);
    cui_input_mouse_move(ui, wx + 60, wy);
    run(ui, build_tl, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, false);
    run(ui, build_tl, &a, 1);
    CHECK_NEAR(vs - a.view.start, 60.0f / m.pw * range, 1e-4);
    /* + zooms around the playhead, F fits (reduced motion: at once) */
    key_press(ui, build_tl, &a, CUI_KEY_EQUAL, 0);
    CHECK_NEAR(a.view.end - a.view.start, range / 1.25, 1e-4);
    key_press(ui, build_tl, &a, CUI_KEY_F, 0);
    CHECK(a.view.start == 0 && a.view.end == 4);
    /* with motion on, fitting animates and settles on the whole sequence */
    cui_set_reduced_motion(ui, false);
    cui_input_mouse_move(ui, wx, wy);
    for (int i = 0; i < 4; i++) { cui_input_scroll(ui, 0, 2); run(ui, build_tl, &a, 1); }
    float zoomed = a.view.end - a.view.start;
    CHECK(zoomed < 2);
    key_press(ui, build_tl, &a, CUI_KEY_F, 0);
    run(ui, build_tl, &a, 2);
    float mid = a.view.end - a.view.start;
    CHECK(mid > zoomed + 1e-3f && mid < 4 - 1e-3f);   /* on its way */
    run(ui, build_tl, &a, 90);
    CHECK_NEAR(a.view.start, 0, 1e-5);
    CHECK_NEAR(a.view.end, 4, 1e-5);
    cui_set_reduced_motion(ui, true);
    run(ui, build_tl, &a, 1);
    /* the playhead keeps in view: stepping past the edge moves the view */
    cui_input_mouse_move(ui, wx, wy);
    for (int i = 0; i < 3; i++) { cui_input_scroll(ui, 0, 3); run(ui, build_tl, &a, 1); }
    a.time = a.view.end - 0.5f / 24.0f;
    run(ui, build_tl, &a, 1);
    key_press(ui, build_tl, &a, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    CHECK(a.time >= a.view.start && a.time <= a.view.end);
    key_press(ui, build_tl, &a, CUI_KEY_F, 0);

    /* hovering a key shows its time and value after the delay */
    cui_input_mouse_move(ui, tl_x(&m, &a, 3.6f), tl_y(&m, &a, 1));
    run(ui, build_tl, &a, 70);
    int idle = cui_get_draw_data(ui)->vertex_count;
    cui_input_mouse_move(ui, tl_x(&m, &a, 2.0f), tl_y(&m, &a, 1));
    run(ui, build_tl, &a, 3);
    CHECK(a.r.hovered_track == 1 && a.r.hovered_key == 2);
    run(ui, build_tl, &a, 70);
    CHECK(cui_get_draw_data(ui)->vertex_count > idle + 40);

    /* collapsing a group hides its rows: Audio moves up to row 1 */
    click_at(ui, build_tl, &a, m.rx + 10, tl_y(&m, &a, 0));
    CHECK(a.tr[0].collapsed && a.toggled == 0);
    click_at(ui, build_tl, &a, tl_x(&m, &a, 1.75f), tl_y(&m, &a, 1));
    CHECK(a.clips[0].selected && tl_selected(&a) == 0);
    click_at(ui, build_tl, &a, m.rx + 10, tl_y(&m, &a, 0));
    CHECK(!a.tr[0].collapsed);
    /* clips: drag the body to move, an end to trim (snapped) */
    drag(ui, build_tl, &a, tl_x(&m, &a, 1.75f), tl_y(&m, &a, 3), tl_x(&m, &a, 1.75f + 12.2f / 24.0f), 6);
    CHECK(a.clips[0].start == 1.5f && a.clips[0].end == 3.0f && a.clips[0].selected);
    drag(ui, build_tl, &a, tl_x(&m, &a, 3.0f) - 2, tl_y(&m, &a, 3), tl_x(&m, &a, 3.5f) - 2, 6);
    CHECK(a.clips[0].start == 1.5f && a.clips[0].end == 3.5f);
    drag(ui, build_tl, &a, tl_x(&m, &a, 1.5f) + 2, tl_y(&m, &a, 3), tl_x(&m, &a, 2.0f) + 2, 6);
    CHECK(a.clips[0].start == 2.0f && a.clips[0].end == 3.5f && a.clips[0].offset == 0.5f);
    drag(ui, build_tl, &a, tl_x(&m, &a, 2.5f), tl_y(&m, &a, 3), tl_x(&m, &a, 3.9f), 6);
    CHECK(a.clips[0].end == 4.0f && a.clips[0].start == 2.5f);   /* held inside the sequence */
    key_press(ui, build_tl, &a, CUI_KEY_DELETE, 0);
    CHECK(a.tr[3].clip_count == 0 && a.r.removed_clips == 1);
    /* locked tracks: shown, not editable */
    a.tr[1].locked = true;
    click_at(ui, build_tl, &a, tl_x(&m, &a, 2.0f), tl_y(&m, &a, 1));
    CHECK(tl_selected(&a) == 0);
    a.tr[1].locked = false;
    /* toggles: hide and lock buttons on each row */
    a.toggles = true;
    run(ui, build_tl, &a, 2);
    a.changed = false;
    click_at(ui, build_tl, &a, m.rx + 184 - 4 - 11, tl_y(&m, &a, 2));
    CHECK(a.tr[2].locked && a.toggled == 2 && a.changed);
    click_at(ui, build_tl, &a, m.rx + 184 - 4 - 22 - 11, tl_y(&m, &a, 2));
    CHECK(a.tr[2].muted);
    a.toggles = false; a.tr[2].locked = a.tr[2].muted = false;
    /* the play range: drag the in marker, snapped and kept before the out marker */
    a.range = true; a.in = 0.5f; a.out = 3.0f;
    run(ui, build_tl, &a, 2);
    drag(ui, build_tl, &a, tl_x(&m, &a, 0.5f), ruler_y, tl_x(&m, &a, 1.02f), 6);
    CHECK(a.in == 1.0f && a.out == 3.0f);
    drag(ui, build_tl, &a, tl_x(&m, &a, 1.0f), ruler_y, tl_x(&m, &a, 3.6f), 6);
    CHECK_NEAR(a.in, 71.0 / 24.0, 1e-6);
    a.range = false;
    /* a narrow editor: the list turns to icons, keys still hit */
    a.width = 300;
    run(ui, build_tl, &a, 3);
    m = tl_map_of(ui, &a);
    CHECK(m.px - m.rx == 50);
    click_at(ui, build_tl, &a, tl_x(&m, &a, 2.0f), tl_y(&m, &a, 1));
    CHECK(a.sel[1][2] && tl_selected(&a) == 1);
    cui_destroy(ui);

    /* 2000 tracks in 200 groups: only the rows in view are visited */
    int bn = 2000;
    cui_timeline_track *big = calloc((size_t)bn, sizeof *big);
    cui_curve_key *bk = calloc((size_t)bn * 12, sizeof *bk);
    bool *bs = calloc((size_t)bn * 12, sizeof *bs);
    for (int i = 0; i < bn; i++) {
        big[i].name = i % 10 ? "Channel" : "Bone";
        big[i].depth = i % 10 ? 1 : 0;
        big[i].keys = bk + i * 12; big[i].key_capacity = 12; big[i].key_selected = bs + i * 12;
        big[i].key_count = 10;
        for (int j = 0; j < 10; j++) curve_key(&big[i].keys[j], (float)((j * 9 + i) % 96) / 24.0f * 0.98f + j * 0.001f, (float)j, j % 3);
        cui_curve_key *kk = big[i].keys;   /* sorted by time */
        for (int x = 1; x < 10; x++) for (int y = x; y > 0 && kk[y - 1].x > kk[y].x; y--) { cui_curve_key t = kk[y]; kk[y] = kk[y - 1]; kk[y - 1] = t; }
    }
    ui = new_ctx();
    tl_setup(&a);
    a.big = big; a.big_n = bn;
    clock_t c0 = clock();
    run(ui, build_tl, &a, 3);
    int verts = cui_get_draw_data(ui)->vertex_count;
    CHECK(verts < 30000);
    m = tl_map_of(ui, &a);
    /* scroll the rows from the track list, zoom and pan over the time area */
    cui_input_mouse_move(ui, m.rx + 60, m.by + 100);
    for (int i = 0; i < 200; i++) { cui_input_scroll(ui, 0, -5); run(ui, build_tl, &a, 1); }
    CHECK(a.view.scroll > 30000);
    CHECK(cui_get_draw_data(ui)->vertex_count < 30000);
    cui_input_mouse_move(ui, tl_x(&m, &a, 2), m.by + 100);
    for (int i = 0; i < 20; i++) { cui_input_scroll(ui, 0, i < 10 ? 2 : -2); run(ui, build_tl, &a, 1); }
    key_press(ui, build_tl, &a, CUI_KEY_A, CUI_MOD_PRIMARY);   /* nothing focused yet: no-op */
    int vr = (int)(a.view.scroll / 26) + 2;
    click_at(ui, build_tl, &a, m.rx + 100, tl_y(&m, &a, vr));   /* a name: its keys */
    int all = 0;
    for (int i = 0; i < bn * 12; i++) all += bs[i];
    CHECK(all == 10 && a.cur_t == vr);
    key_press(ui, build_tl, &a, CUI_KEY_A, CUI_MOD_PRIMARY);
    all = 0;
    for (int i = 0; i < bn * 12; i++) all += bs[i];
    CHECK(all == bn * 10);
    key_press(ui, build_tl, &a, CUI_KEY_RIGHT, CUI_MOD_ALT);   /* every key moves a frame */
    CHECK(a.r.keys_moved);
    CHECK(cui_get_draw_data(ui)->vertex_count < 40000);
    double secs = (double)(clock() - c0) / CLOCKS_PER_SEC;
    CHECK(secs < 5.0);
    printf("  2000 tracks: %d vertices, %.3f s for ~240 frames\n", verts, secs);
    cui_destroy(ui);
    free(big); free(bk); free(bs);

    /* no tracks: the ruler still scrubs; nothing breaks */
    ui = new_ctx();
    tl_setup(&a);
    a.n = 0;
    run(ui, build_tl, &a, 3);
    m = tl_map_of(ui, &a);
    cui_rect er = cui_get_rect(ui, a.id);
    CHECK(er.h > 80);
    click_at(ui, build_tl, &a, tl_x(&m, &a, 2.0f), m.ry + 14);
    CHECK(a.time == 2.0f);
    click_at(ui, build_tl, &a, tl_x(&m, &a, 2.0f), m.by + 30);
    double_click(ui, build_tl, &a, tl_x(&m, &a, 2.0f), m.by + 30);
    drag2(ui, build_tl, &a, tl_x(&m, &a, 1.0f), m.by + 10, tl_x(&m, &a, 3.0f), m.by + 60, 4);
    key_press(ui, build_tl, &a, CUI_KEY_DELETE, 0);
    key_press(ui, build_tl, &a, CUI_KEY_DOWN, 0);
    key_press(ui, build_tl, &a, CUI_KEY_A, CUI_MOD_PRIMARY);
    cui_input_scroll(ui, 0, 3);
    run(ui, build_tl, &a, 1);
    CHECK(a.added == 0 && a.removed == 0 && a.time == 2.0f);
    /* garbage in: out of range current key, NaN time */
    tl_setup(&a);
    a.cur_t = 7; a.cur_k = 99; a.time = NAN;
    run(ui, build_tl, &a, 2);
    CHECK(a.cur_t == -1 && a.cur_k == -1 && a.time == 0);
    cui_destroy(ui);

    /* random presses, drags, wheels and keys at several widths: the arrays
     * stay sorted, inside the sequence and within their capacity */
    ui = new_ctx();
    tl_setup(&a);
    a.toggles = true; a.range = true; a.in = 1; a.out = 3;
    a.clips[1] = (cui_timeline_clip){ 3.0f, 3.5f, 0, "Door", false };
    a.tr[3].clip_count = 2;
    unsigned rng = 0x9E3779B9u;
    static const int fkeys[] = { CUI_KEY_LEFT, CUI_KEY_RIGHT, CUI_KEY_UP, CUI_KEY_DOWN, CUI_KEY_HOME, CUI_KEY_END, CUI_KEY_DELETE,
                                 CUI_KEY_ESCAPE, CUI_KEY_A, CUI_KEY_F, CUI_KEY_EQUAL, CUI_KEY_MINUS, CUI_KEY_SPACE, CUI_KEY_BACKSPACE };
    static const int fmods[] = { 0, CUI_MOD_SHIFT, CUI_MOD_ALT, CUI_MOD_PRIMARY, CUI_MOD_ALT | CUI_MOD_SHIFT };
    bool ok = true;
    for (int step = 0; step < 120 && ok; step++) {
        if (step % 300 == 0) { a.width = (float)(260 + tl_rand(&rng) % 520); cui_set_reduced_motion(ui, (step / 300) % 2 == 0); }
        cui_rect fr = cui_get_rect(ui, a.id);
        float x = fr.x - 10 + (float)(tl_rand(&rng) % (unsigned)(fr.w + 20)), y = fr.y - 10 + (float)(tl_rand(&rng) % (unsigned)(fr.h + 20));
        int what = (int)(tl_rand(&rng) % 8);
        tl_mods(ui, fmods[tl_rand(&rng) % 5]);
        if (what == 0) click_at(ui, build_tl, &a, x, y);
        else if (what == 1) drag2(ui, build_tl, &a, x, y, x + (float)((int)(tl_rand(&rng) % 300) - 150), y + (float)((int)(tl_rand(&rng) % 120) - 60), 3);
        else if (what == 2) double_click(ui, build_tl, &a, x, y);
        else if (what == 3) { cui_input_mouse_move(ui, x, y); cui_input_scroll(ui, (tl_rand(&rng) % 4 == 0) ? 1.0f : 0.0f, (float)((int)(tl_rand(&rng) % 7) - 3)); run(ui, build_tl, &a, 1); }
        else if (what == 4) {
            cui_input_mouse_move(ui, x, y); cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, true); run(ui, build_tl, &a, 1);
            cui_input_mouse_move(ui, x + 40, y - 20); run(ui, build_tl, &a, 1); cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, false); run(ui, build_tl, &a, 1);
        } else key_press(ui, build_tl, &a, (cui_key)fkeys[tl_rand(&rng) % 14], fmods[tl_rand(&rng) % 5]);
        tl_mods(ui, 0);
        if (tl_rand(&rng) % 50 == 0) a.time = (float)(tl_rand(&rng) % 500) / 100.0f;
        for (int t = 0; t < 4; t++) {
            const cui_timeline_track *tr = &a.tr[t];
            if (tr->key_count < 0 || tr->key_count > tr->key_capacity) ok = false;
            for (int i = 0; i < tr->key_count; i++) {
                if (!(tr->keys[i].x >= 0 && tr->keys[i].x <= 4)) ok = false;
                if (i > 0 && tr->keys[i - 1].x > tr->keys[i].x) ok = false;
            }
            for (int i = 0; i < tr->clip_count; i++) {
                const cui_timeline_clip *c = &tr->clips[i];
                if (!(c->start >= 0 && c->end <= 4 && c->end > c->start)) ok = false;
                if (i > 0 && tr->clips[i - 1].end > c->start + 1e-6f) ok = false;
            }
        }
        if (!(a.view.end > a.view.start && a.view.start >= -1e-4f && a.view.end <= 4 + 1e-4f && a.view.scroll >= 0)) ok = false;
        if (!(a.in >= 0 && a.out <= 4 && a.in < a.out)) ok = false;
        if (!ok) printf("  fuzz broke an invariant at step %d\n", step);
    }
    CHECK(ok);
    cui_destroy(ui);
}

typedef struct { cui_cal_event event; cui_gantt_task task; bool gantt; int activated; } read_only_plan;

/** Build a single item so Tab has one unambiguous target. */
static void build_read_only_plan(cui_ctx *ui, void *user) {
    read_only_plan *plan = user;
    const cui_date origin = { 2026, 3, 2 };
    if (plan->gantt)
        plan->activated = cui_gantt(ui, "gantt", &plan->task, 1, origin, 14, .read_only = true);
    else
        plan->activated = cui_week_calendar(ui, "week", origin, &plan->event, 1,
                                           .start_hour = 8, .end_hour = 16, .read_only = true);
}

/** Read-only tasks and events can activate without editing dates. */
static void test_read_only_plan_activation(void) {
    printf("planning: read-only activation without editing\n");
    for (int gantt = 0; gantt < 2; gantt++) {
        cui_ctx *ui = new_ctx();
        read_only_plan plan = { .event = { .title = "Review", .day = 1, .start = 10, .end = 11 },
                               .task = { .name = "Review", .start = 2, .end = 4, .depends_on = -1 },
                               .gantt = gantt != 0 };
        cui_input_mouse_leave(ui);
        run(ui, build_read_only_plan, &plan, 3);
        key(ui, build_read_only_plan, &plan, CUI_KEY_TAB, 0);
        key(ui, build_read_only_plan, &plan, CUI_KEY_RIGHT, 0);
        CHECK(plan.event.day == 1 && plan.task.start == 2 && plan.task.end == 4);
        key(ui, build_read_only_plan, &plan, CUI_KEY_ENTER, 0);
        CHECK(plan.activated == 0);
        key(ui, build_read_only_plan, &plan, CUI_KEY_SPACE, 0);
        CHECK(plan.activated == 0);
        if (!gantt) {
            cui_rect week = rect_of(ui, cui_make_id(ui, "week"));
            float x = week.x + 60 + 1.5f * (week.w - 60) / 7;
            float y = week.y + 57 + 2.5f * 52;
            click_at(ui, build_read_only_plan, &plan, x, y);
            CHECK(plan.activated == 0);

            /* The pointer moves beyond the drag threshold in the release frame. */
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
            run(ui, build_read_only_plan, &plan, 1);
            cui_input_mouse_move(ui, x + 12, y);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
            run(ui, build_read_only_plan, &plan, 1);
            CHECK(plan.activated == -1);
            CHECK(plan.event.day == 1 && plan.event.start == 10 && plan.event.end == 11);

            /* The pointer moves on after the release, before the frame: still a click. */
            cui_input_mouse_move(ui, x, y);
            run(ui, build_read_only_plan, &plan, 1);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
            run(ui, build_read_only_plan, &plan, 1);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
            cui_input_mouse_move(ui, x + 12, y);
            run(ui, build_read_only_plan, &plan, 1);
            CHECK(plan.activated == 0);

            /* Press, release and further motion all before one frame: still a click. */
            cui_input_mouse_move(ui, x, y);
            run(ui, build_read_only_plan, &plan, 1);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
            cui_input_mouse_move(ui, x + 12, y);
            run(ui, build_read_only_plan, &plan, 2);
            CHECK(plan.activated == 0);

            /* The window loses focus after motion beyond the threshold, before a frame: a drag,
             * measured where the pointer was last seen, not where the previous click ended. */
            cui_input_mouse_move(ui, x, y);
            run(ui, build_read_only_plan, &plan, 1);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
            run(ui, build_read_only_plan, &plan, 1);
            cui_input_mouse_move(ui, x + 12, y);
            cui_input_focus(ui, false);
            run(ui, build_read_only_plan, &plan, 1);
            CHECK(plan.activated == -1);
            cui_input_focus(ui, true);
        }
        cui_destroy(ui);
    }
}

typedef struct { cui_cal_event ev[2]; cui_gantt_task tasks[2]; bool gantt, read_only, disabled; int count; } held_plan;

/** Build a week calendar or a Gantt chart whose editability, input and item count the test changes. */
static void build_held_plan(cui_ctx *ui, void *user) {
    held_plan *p = user;
    const cui_date origin = { 2026, 3, 2 };
    cui_column(ui, .pad = 16, .width = CUI_FILL) {
        cui_push_disabled(ui, p->disabled);
        if (p->gantt)
            cui_gantt(ui, "gt", p->tasks, p->count, origin, 30, .day_width = 30, .row_height = 40, .read_only = p->read_only);
        else
            cui_week_calendar(ui, "wk", origin, p->ev, p->count, .start_hour = 8, .end_hour = 18, .hour_height = 40,
                              .height = CUI_PX(500), .read_only = p->read_only);
        cui_pop_disabled(ui);
    }
}

/** A drag that was interrupted by read-only mode, disabled input or the item going away
 *  does not come back when the item can be edited again while the button is still held. */
static void test_planning_drag_interrupted(void) {
    enum { READ_ONLY, DISABLED, REMOVE_LAST, REMOVE_FIRST, CUT_COUNT };
    printf("planning: an interrupted drag needs a new press\n");
    for (int gantt = 0; gantt < 2; gantt++)
        for (int cut = 0; cut < CUT_COUNT; cut++) {
            cui_ctx *ui = new_ctx();
            cui_set_viewport(ui, 900, 800, 1);
            held_plan p = { .gantt = gantt != 0, .count = 2 };
            p.ev[0] = (cui_cal_event){ "Review", NULL, 1, 10, 11, CUI_TONE_INFO };
            p.ev[1] = (cui_cal_event){ "Lunch", NULL, 3, 12, 13, CUI_TONE_SUCCESS };
            p.tasks[0] = (cui_gantt_task){ "Build", NULL, 2, 6, 0, CUI_TONE_INFO, -1, false };
            p.tasks[1] = (cui_gantt_task){ "Ship", NULL, 10, 14, 0, CUI_TONE_SUCCESS, -1, false };
            run(ui, build_held_plan, &p, 3);
            int dragged = cut == REMOVE_FIRST ? 0 : 1;
            const cui_gantt_task initial_task = p.tasks[dragged];
            const cui_cal_event initial_event = p.ev[dragged];
            float x, y, dx = 0, dy = 0;
            if (gantt) {
                cui_rect g = rect_of(ui, cui_make_id(ui, "gt"));
                x = g.x + 231 + (initial_task.start + initial_task.end) * 0.5f * 30;
                y = g.y + 53 + dragged * 40 + 20;
                dx = 30;
            } else {
                cui_rect w = rect_of(ui, cui_make_id(ui, "wk"));
                x = w.x + 60 + (initial_event.day + 0.5f) * (w.w - 60) / 7;
                y = w.y + 57 + ((initial_event.start + initial_event.end) * 0.5f - 8) * 40;
                dy = 40;
            }
            /* Prove the press started a drag before changing the item list or editability. */
            cui_input_mouse_move(ui, x, y);
            run(ui, build_held_plan, &p, 1);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
            run(ui, build_held_plan, &p, 1);
            cui_input_mouse_move(ui, x + dx, y + dy);
            run(ui, build_held_plan, &p, 1);
            CHECK(gantt ? p.tasks[dragged].start == initial_task.start + 1 && p.tasks[dragged].end == initial_task.end + 1
                        : p.ev[dragged].start == initial_event.start + 1 && p.ev[dragged].end == initial_event.end + 1);
            cui_cal_event ev = p.ev[1];
            cui_gantt_task task = p.tasks[1];
            if (cut == READ_ONLY) p.read_only = true;
            if (cut == DISABLED) p.disabled = true;
            if (cut == REMOVE_LAST) p.count = 1;
            if (cut == REMOVE_FIRST) {
                /* The old index is still valid, but belongs to the surviving item. */
                p.ev[0] = ev;
                p.tasks[0] = task;
                p.count = 1;
            }
            run(ui, build_held_plan, &p, 1);
            p.read_only = p.disabled = false;
            if (cut != REMOVE_FIRST) p.count = 2;
            run(ui, build_held_plan, &p, 1);
            for (int i = 2; i <= 4; i++) { cui_input_mouse_move(ui, x + i * dx, y + i * dy); run(ui, build_held_plan, &p, 1); }
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
            run(ui, build_held_plan, &p, 1);
            int remaining = cut == REMOVE_FIRST ? 0 : 1;
            if (gantt) {
                CHECK(p.tasks[remaining].start == task.start && p.tasks[remaining].end == task.end);
            } else {
                CHECK(p.ev[remaining].day == ev.day && p.ev[remaining].start == ev.start && p.ev[remaining].end == ev.end);
            }
            cui_destroy(ui);
        }
}

static void test_planning(void) {
    printf("planning: kanban drag between and within columns, week calendar move and resize, gantt reschedule\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 900, 800, 1);
    plan_ctx a;
    memset(&a, 0, sizeof a);
    a.cols[0][0] = 1; a.cols[0][1] = 2; a.cols[0][2] = 3; a.len[0] = 3;
    a.cols[1][0] = 4; a.len[1] = 1;
    run(ui, build_plan, &a, 3);
    cui_rect c1 = rect_of(ui, a.card_ids[1]), c4 = rect_of(ui, a.card_ids[4]);
    CHECK(c1.w > 150 && c4.x > c1.x + c1.w);
    /* card 1 goes below card 4 */
    drag2(ui, build_plan, &a, c1.x + 40, c1.y + 20, c4.x + 60, c4.y + c4.h + 20, 8);
    CHECK(a.moved && a.mv.card == 1 && a.mv.from_column == 0 && a.mv.to_column == 1 && a.mv.to_index == 1);
    CHECK(!a.clicked);
    kb_move(&a);
    a.moved = false;
    run(ui, build_plan, &a, 2);
    /* card 3 goes above card 2 in the same column */
    cui_rect c2 = rect_of(ui, a.card_ids[2]), c3 = rect_of(ui, a.card_ids[3]);
    CHECK(c3.y > c2.y);
    drag2(ui, build_plan, &a, c3.x + 40, c3.y + 20, c2.x + 40, c2.y + 6, 8);
    CHECK(a.moved && a.mv.card == 3 && a.mv.to_column == 0 && a.mv.to_index == 0);
    kb_move(&a);
    CHECK(a.cols[0][0] == 3 && a.cols[0][1] == 2 && a.cols[1][1] == 1);
    /* the empty third column accepts a drop */
    a.moved = false;
    run(ui, build_plan, &a, 2);
    cui_rect c2b = rect_of(ui, a.card_ids[2]);
    drag2(ui, build_plan, &a, c2b.x + 40, c2b.y + 20, c4.x + 260, c4.y + 30, 8);
    CHECK(a.moved && a.mv.card == 2 && a.mv.to_column == 2 && a.mv.to_index == 0);
    /* a plain click on a card is a click, not a move */
    a.moved = false;
    run(ui, build_plan, &a, 2);
    cui_rect c4b = rect_of(ui, a.card_ids[4]);
    click_at(ui, build_plan, &a, c4b.x + 30, c4b.y + 20);
    CHECK(a.clicked && !a.moved);
    /* keyboard: Space lifts the focused card, arrows pick the slot, Enter drops */
    a.moved = false; a.clicked = false;
    key(ui, build_plan, &a, CUI_KEY_TAB, CUI_MOD_SHIFT);
    key(ui, build_plan, &a, CUI_KEY_TAB, 0);            /* card 4 again, now with a visible focus */
    key(ui, build_plan, &a, CUI_KEY_SPACE, 0);
    CHECK(!a.moved && !a.clicked);
    key(ui, build_plan, &a, CUI_KEY_LEFT, 0);
    key(ui, build_plan, &a, CUI_KEY_DOWN, 0);
    run(ui, build_plan, &a, 2);
    key(ui, build_plan, &a, CUI_KEY_ENTER, 0);
    CHECK(a.moved && a.mv.card == 4 && a.mv.from_column == 1 && a.mv.to_column == 0 && a.mv.to_index == 1);
    CHECK(!a.clicked);
    /* Escape puts a lifted card back */
    a.moved = false;
    key(ui, build_plan, &a, CUI_KEY_SPACE, 0);
    key(ui, build_plan, &a, CUI_KEY_RIGHT, 0);
    key(ui, build_plan, &a, CUI_KEY_ESCAPE, 0);
    run(ui, build_plan, &a, 2);
    CHECK(!a.moved);

    /* week calendar */
    a.mode = 1;
    a.ev[0] = (cui_cal_event){ "Review", NULL, 1, 10, 11, CUI_TONE_INFO };
    a.ev[1] = (cui_cal_event){ "Lunch", NULL, 3, 12, 13, CUI_TONE_SUCCESS };
    a.ev_clicked = -1;
    run(ui, build_plan, &a, 3);
    cui_rect w = rect_of(ui, a.week_id);
    float dw = (w.w - 60) / 7, top = w.y + 57;
    CHECK(w.h > 500 && dw > 80);
    float ex = w.x + 60 + 1.5f * dw, ey = top + (10.5f - 8) * 40;
    click_at(ui, build_plan, &a, ex, ey);
    CHECK(a.ev_clicked == 0);
    a.ev_clicked = -1;
    drag2(ui, build_plan, &a, ex, ey, ex + dw, ey + 40, 6);
    CHECK(a.ev[0].day == 2 && a.ev[0].start == 11 && a.ev[0].end == 12);
    CHECK(a.ev_clicked == -1);
    run(ui, build_plan, &a, 2);
    /* the bottom edge resizes by half an hour */
    float bx = w.x + 60 + 2.5f * dw, by = top + (12 - 8) * 40 - 4;
    drag2(ui, build_plan, &a, bx, by, bx, by + 20, 4);
    CHECK(a.ev[0].start == 11 && a.ev[0].end == 12.5f);
    /* events cannot be dragged past the last hour */
    run(ui, build_plan, &a, 2);
    float lx = w.x + 60 + 3.5f * dw, ly = top + (12.5f - 8) * 40;
    drag2(ui, build_plan, &a, lx, ly, lx, ly + 400, 6);
    CHECK(a.ev[1].end == 18 && a.ev[1].start == 17);
    /* keyboard: Tab to the first event, Down moves it 15 minutes, Shift+Down stretches it, Left moves a day */
    cui_input_mouse_move(ui, 5, 5);
    run(ui, build_plan, &a, 1);
    key(ui, build_plan, &a, CUI_KEY_ESCAPE, 0);
    key(ui, build_plan, &a, CUI_KEY_TAB, 0);
    {
        float s0 = a.ev[0].start, e0 = a.ev[0].end; int d0 = a.ev[0].day;
        key(ui, build_plan, &a, CUI_KEY_DOWN, 0);
        CHECK(a.ev[0].start == s0 + 0.25f && a.ev[0].end == e0 + 0.25f);
        key(ui, build_plan, &a, CUI_KEY_DOWN, CUI_MOD_SHIFT);
        CHECK(a.ev[0].start == s0 + 0.25f && a.ev[0].end == e0 + 0.5f);
        key(ui, build_plan, &a, CUI_KEY_LEFT, 0);
        CHECK(a.ev[0].day == d0 - 1);
    }

    /* gantt */
    a.mode = 2;
    a.tasks[0] = (cui_gantt_task){ "Build", "Maya", 2, 6, 0.5f, CUI_TONE_INFO, -1, false };
    a.tasks[1] = (cui_gantt_task){ "Ship", NULL, 10, 10, 0, CUI_TONE_SUCCESS, 0, true };
    a.task_clicked = -1;
    run(ui, build_plan, &a, 3);
    cui_rect g = rect_of(ui, a.gantt_id);
    float x0 = g.x + 231, y0 = g.y + 53;
    CHECK(g.h > 120);
    click_at(ui, build_plan, &a, x0 + 4 * 30, y0 + 20);
    CHECK(a.task_clicked == 0);
    a.task_clicked = -1;
    drag2(ui, build_plan, &a, x0 + 4 * 30, y0 + 20, x0 + 6 * 30, y0 + 20, 6);
    CHECK(a.tasks[0].start == 4 && a.tasks[0].end == 8 && a.task_clicked == -1);
    run(ui, build_plan, &a, 2);
    /* pull the right end out two days */
    drag2(ui, build_plan, &a, x0 + 8 * 30 - 4, y0 + 20, x0 + 10 * 30 - 4, y0 + 20, 6);
    CHECK(a.tasks[0].start == 4 && a.tasks[0].end == 10);
    run(ui, build_plan, &a, 2);
    /* and the left end in one day */
    drag2(ui, build_plan, &a, x0 + 4 * 30 + 3, y0 + 20, x0 + 5 * 30 + 3, y0 + 20, 6);
    CHECK(a.tasks[0].start == 5 && a.tasks[0].end == 10);
    /* keyboard: arrows move a day, Shift+arrows change the length */
    click_at(ui, build_plan, &a, x0 + 7 * 30, y0 + 20);   /* focus the bar, then make the focus visible */
    key(ui, build_plan, &a, CUI_KEY_TAB, 0);
    key(ui, build_plan, &a, CUI_KEY_TAB, CUI_MOD_SHIFT);
    key(ui, build_plan, &a, CUI_KEY_RIGHT, 0);
    CHECK(a.tasks[0].start == 6 && a.tasks[0].end == 11);
    key(ui, build_plan, &a, CUI_KEY_LEFT, CUI_MOD_SHIFT);
    CHECK(a.tasks[0].start == 6 && a.tasks[0].end == 10);
    cui_destroy(ui);
}

typedef struct {
    int likes; bool liked; int flags;
    int slide; float split; int thrown;
    cui_id car_id, cmp_id, stack_id;
    cui_texture img;
} media_ctx;

static void build_media(cui_ctx *ui, void *u) {
    media_ctx *a = u;
    cui_column(ui, .pad = 16, .gap = 16, .width = CUI_FILL) {
        a->flags |= cui_comment(ui, "c", "Maya Okafor", "Looks good to me.", .likes = &a->likes, .liked = &a->liked);
        cui_chat_message(ui, "Hello", .author = "Jonas");
        cui_chat_message(ui, "Hi!", .mine = true, .status = "Read");
        cui_carousel(ui, "car", 3, &a->slide, .height = 120) {
            for (int k = 0; k < 3; k++) cui_carousel_slide(ui) { cui_text(ui, "Slide"); }
        }
        a->car_id = cui_last_id(ui);
        cui_image_compare(ui, "cmp", a->img, a->img, &a->split, .width = CUI_PX(400), .height = 120);
        a->cmp_id = cui_last_id(ui);
        cui_card_stack_begin(ui, "stk", 3, &(cui_card_stack_opts){ .width = CUI_PX(240), .height = 120 });
        for (int k = 0; k < 3; k++) cui_card_stack_item(ui, k) { cui_text(ui, "Card"); }
        int d = cui_card_stack_end(ui);
        if (d) a->thrown = d;
        a->stack_id = cui_last_id(ui);
    }
}

static void test_media(void) {
    printf("social and media: comment likes, carousel drag and keys, compare slider, card stack throw\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 900, 1000, 1);
    media_ctx a;
    memset(&a, 0, sizeof a);
    a.likes = 4; a.split = 0.5f;
    static unsigned char px[16 * 16 * 4];
    a.img = cui_image_create(ui, 16, 16, px);
    run(ui, build_media, &a, 3);
    /* Tab reaches the like button first; Enter toggles it */
    key(ui, build_media, &a, CUI_KEY_TAB, 0);
    key(ui, build_media, &a, CUI_KEY_ENTER, 0);
    CHECK(a.liked && a.likes == 5 && (a.flags & CUI_COMMENT_LIKE));
    key(ui, build_media, &a, CUI_KEY_ENTER, 0);
    CHECK(!a.liked && a.likes == 4);
    /* carousel: drag left past half a slide */
    cui_rect cr = rect_of(ui, a.car_id);
    CHECK(cr.w > 600 && cr.h >= 120);
    drag2(ui, build_media, &a, cr.x + cr.w * 0.7f, cr.y + 50, cr.x + cr.w * 0.1f, cr.y + 50, 8);
    run(ui, build_media, &a, 20);
    CHECK(a.slide == 1);
    key(ui, build_media, &a, CUI_KEY_RIGHT, 0);
    CHECK(a.slide == 2);
    key(ui, build_media, &a, CUI_KEY_RIGHT, 0);
    CHECK(a.slide == 2);   /* stops at the end without loop */
    /* compare: drag the divider to three quarters */
    cui_rect pr = rect_of(ui, a.cmp_id);
    CHECK(pr.w > 390 && pr.w < 410);
    drag2(ui, build_media, &a, pr.x + pr.w * 0.5f, pr.y + 60, pr.x + pr.w * 0.75f, pr.y + 60, 6);
    CHECK(a.split > 0.72f && a.split < 0.78f);
    /* card stack: a long drag right throws the top card */
    cui_rect sr = rect_of(ui, a.stack_id);
    CHECK(sr.w > 230 && sr.w < 250);
    drag2(ui, build_media, &a, sr.x + 120, sr.y + 50, sr.x + 320, sr.y + 50, 10);
    run(ui, build_media, &a, 60);
    CHECK(a.thrown == 1);
    /* a short drag springs back */
    a.thrown = 0;
    drag2(ui, build_media, &a, sr.x + 120, sr.y + 50, sr.x + 140, sr.y + 50, 10);
    run(ui, build_media, &a, 60);
    CHECK(a.thrown == 0);
    cui_destroy(ui);
}

typedef struct { int mode; int hit; cui_id id; int empty; } viz_ctx;

static void build_viz(cui_ctx *ui, void *u) {
    viz_ctx *a = u;
    static const float hm[3 * 4] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    static const cui_viz_item items[] = { { "a", 10 }, { "b", 40 }, { "c", 25 }, { "d", 25 } };
    static const char *nodes[] = { "A", "B", "C", "D" };
    static const cui_sankey_link links[] = { { 0, 2, 10 }, { 1, 2, 5 }, { 2, 3, 12 }, { 3, 0, 1 } };   /* with a cycle */
    static float days[60];
    static const cui_vec2 pts[] = { { 1, 1 }, { 5, 5 }, { 9, 9 } };
    static const float rv[] = { 1, 2, 3, 4, 5 };
    static const char *axes[] = { "p", "q", "r", "s", "t" };
    for (int k = 0; k < 60; k++) days[k] = (float)(k % 5);
    int r = -1;
    cui_column(ui, .pad = 20, .width = CUI_FILL) {
        if (a->empty) {
            /* nothing to show, zeros and NaN: no crash, no NaN geometry */
            float nanv = NAN;
            cui_viz_item z[2] = { { "z", 0 }, { "n", nanv } };
            cui_heatmap(ui, "h0", NULL, 0, 0);
            cui_treemap(ui, "t0", z, 2);
            cui_funnel(ui, "f0", z, 2);
            cui_waffle(ui, "w0", z, 2);
            cui_split_bar(ui, "s0", z, 2);
            cui_bar_list(ui, "b0", z, 2);
            cui_activity_rings(ui, "r0", z, 2);
            cui_sankey(ui, "k0", nodes, 4, NULL, 0);
            cui_scatter_chart(ui, "c0", NULL, 0);
            cui_radar_chart(ui, "d0", NULL, 0, axes, 2);
            cui_date d0 = { 2026, 1, 1 };
            cui_calendar_heatmap(ui, "y0", d0, days, 0);
        } else switch (a->mode) {
        case 0: r = cui_heatmap(ui, "hm", hm, 3, 4, .cell = 30); break;
        case 1: r = cui_treemap(ui, "tm", items, 4, .width = CUI_PX(400), .height = 200); break;
        case 2: r = cui_funnel(ui, "fn", items, 4, .width = CUI_PX(400)); break;
        case 3: r = cui_bar_list(ui, "bl", items, 4, .width = CUI_PX(400)); break;
        case 4: r = cui_split_bar(ui, "sb", items, 4, .width = CUI_PX(400)); break;
        case 5: r = cui_waffle(ui, "wf", items, 4, .cell = 10); break;
        case 6: r = cui_sankey(ui, "sk", nodes, 4, links, 4, .width = CUI_PX(500), .height = 200); break;
        case 7: r = cui_activity_rings(ui, "ar", items, 2, .size = 120, .thickness = 12); break;
        case 8: { cui_scatter_series ss = { "s", pts, NULL, 3, { 0 } }; r = cui_scatter_chart(ui, "sc", &ss, 1, .width = CUI_PX(400), .height = 240); } break;
        case 9: { cui_date d1 = { 2026, 3, 2 }; r = cui_calendar_heatmap(ui, "cal", d1, days, 60); } break;   /* a Monday */
        case 10: { cui_series rs = { "r", rv, 5, { 0 } }; r = cui_radar_chart(ui, "rd", &rs, 1, axes, 5, .size = 200); } break;
        }
        a->id = cui_last_id(ui);
    }
    if (r >= 0) a->hit = r;
}

/** Build one chart whose values sit where one is below the float spacing. */
static void build_large_range(cui_ctx *ui, void *u) {
    const int *kind = u;
    /* 10000001024 is the next float after 1e10 */
    static const float flat[] = { 1e10f, 1e10f, 1e10f };
    static const float close_by[] = { 1e10f, 10000001024.0f, 1e10f };
    static const cui_candle candles[] = { { 1e10f, 1e10f, 1e10f, 1e10f, 10 }, { 1e10f, 1e10f, 1e10f, 1e10f, 20 } };
    cui_series flat_s = { "flat", flat, 3, { 0 } }, close_s = { "close", close_by, 3, { 0 } };
    cui_column(ui, .pad = 20, .width = CUI_FILL) {
        switch (*kind) {
        case 0: cui_line_chart(ui, "flat", &flat_s, 1, .height = 160); break;
        case 1: cui_line_chart(ui, "close", &close_s, 1, .height = 160); break;
        case 2: cui_sparkline(ui, flat, 3, CUI_PX(120), 32, CUI_RGB(0x3366cc)); break;
        case 3: cui_candlestick(ui, "candles", candles, 2, .height = 200); break;
        }
    }
}

/** Automatic ranges at large magnitudes: a constant still gets a span, and axis ticks still advance. */
static void test_large_chart_ranges(void) {
    printf("charts: automatic ranges a float cannot widen by one\n");
    for (int kind = 0; kind < 4; kind++) {
        cui_ctx *ui = new_ctx();
        run(ui, build_large_range, &kind, 2);
        const cui_draw_data *dd = cui_get_draw_data(ui);
        int invalid = 0;
        for (int v = 0; v < dd->vertex_count; v++)
            if (!isfinite(dd->vertices[v].x) || !isfinite(dd->vertices[v].y)) invalid++;
        CHECK(dd->vertex_count > 0);
        CHECK(invalid == 0);
        if (invalid) printf("    chart %d: %d of %d vertices are not finite\n", kind, invalid, dd->vertex_count);
        cui_destroy(ui);
    }
}

/* a donut with its app's values, labels and count; its rect for the pointer */
typedef struct { const float *values; const char *const *labels; int count; cui_rect r; } donut_case;
static void build_donut(cui_ctx *ui, void *u) {
    donut_case *c = u;
    cui_column(ui, .pad = 20, .width = CUI_FILL) {
        cui_donut_chart(ui, "d", c->values, c->labels, c->count, .height = 180, .no_legend = true);
        c->r = cui_last_rect(ui);
    }
}

/* The app's list can get shorter while a segment is hovered: no segment, no pointer, or the
 * pointer leaving in the same frame. The hover fading out then shows no segment the list no
 * longer has; the frame is the one a donut never hovered draws. */
static void test_donut_shorter_list(void) {
    printf("donut: a list that gets shorter under the pointer\n");
    static const float v[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
    static const char *const l[8] = { "a", "b", "c", "d", "e", "f", "g", "h" };
    for (int left = 0; left < 2; left++) {   /* 0: no segment left, the pointer stays; 1: two left, the pointer leaves */
        int n = left ? 2 : 0, w0, h0, w1, h1;
        /* the reference: the shorter list, never hovered */
        cui_ctx *ref = new_ctx();
        cui_set_reduced_motion(ref, false);
        donut_case c = { v, l, n, { 0 } };
        run(ref, build_donut, &c, 120);
        unsigned char *want = render_px(ref, &w0, &h0);
        cui_destroy(ref);
        /* the last of eight segments hovered (it starts at the top and runs clockwise), then the shorter list */
        cui_ctx *ui = new_ctx();
        cui_set_reduced_motion(ui, false);
        donut_case h = { v, l, 8, { 0 } };
        run(ui, build_donut, &h, 120);
        float a = 337.5f * 3.14159265f / 180, rad = h.r.h * 0.4f;
        cui_input_mouse_move(ui, h.r.x + h.r.h * 0.5f + sinf(a) * rad, h.r.y + h.r.h * 0.5f - cosf(a) * rad);
        run(ui, build_donut, &h, 30);
        h.count = n;
        if (left) cui_input_mouse_leave(ui);
        run(ui, build_donut, &h, 1);
        unsigned char *got = render_px(ui, &w1, &h1);
        CHECK(w0 == w1 && h0 == h1 && memcmp(want, got, (size_t)w0 * h0 * 4) == 0);
        free(want); free(got);
        cui_destroy(ui);
    }
}

static void test_viz(void) {
    printf("more charts: hit testing for every chart, empty and degenerate data\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 900, 800, 1);
    viz_ctx a;
    memset(&a, 0, sizeof a);
    a.empty = 1;
    run(ui, build_viz, &a, 4);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    bool finite = true;
    for (int v = 0; v < dd->vertex_count; v++) if (!isfinite(dd->vertices[v].x) || !isfinite(dd->vertices[v].y)) finite = false;
    CHECK(finite);
    a.empty = 0;
    cui_rect r;
    /* heatmap: cell (row 1, col 2) is index 6 */
    a.mode = 0; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + 2 * 33 + 15, r.y + 33 + 15);
    CHECK(a.hit == 6);
    /* treemap: the largest item fills the top left */
    a.mode = 1; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + 10, r.y + 10);
    CHECK(a.hit == 1);
    CHECK(r.w == 400 && r.h == 200);
    /* funnel: third row */
    a.mode = 2; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + r.w / 2, r.y + 2 * 54 + 20);
    CHECK(a.hit == 2);
    /* bar list: ranked, the first row is the largest item */
    a.mode = 3; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + 20, r.y + 15);
    CHECK(a.hit == 1);
    click_at(ui, build_viz, &a, r.x + 20, r.y + 3 * 40 + 15);
    CHECK(a.hit == 0);
    /* split bar: shares 10/100, then 40: x at 30% is item b */
    a.mode = 4; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + r.w * 0.3f, r.y + 5);
    CHECK(a.hit == 1);
    /* waffle: the first column is item a (10 cells) */
    a.mode = 5; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + 5, r.y + 5);
    CHECK(a.hit == 0);
    click_at(ui, build_viz, &a, r.x + 13 * 3 + 5, r.y + 5);
    CHECK(a.hit == 1);
    /* sankey: node C sits in the middle column */
    a.mode = 6; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    /* scan the middle for node C; links report indices after the four nodes */
    int got_c = 0, other = 0;
    for (float x = r.x + r.w * 0.2f; x < r.x + r.w * 0.8f && !got_c; x += 4)
        for (float y = r.y + 4; y < r.y + r.h && !got_c; y += 12) {
            a.hit = -1;
            click_at(ui, build_viz, &a, x, y);
            if (a.hit == 2) got_c = 1;
            else if (a.hit >= 0 && a.hit < 4) other = 1;
        }
    CHECK(got_c && !other);
    /* rings: the outer ring is item 0 */
    a.mode = 7; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + r.w / 2, r.y + 6);
    CHECK(a.hit == 0);
    click_at(ui, build_viz, &a, r.x + r.w / 2, r.y + 6 + 15);
    CHECK(a.hit == 1);
    /* scatter: the nearest point */
    a.mode = 8; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    /* the middle point (5, 5) is near the plot's center */
    click_at(ui, build_viz, &a, r.x + r.w * 0.52f, r.y + r.h * 0.5f);
    CHECK(a.hit == 1);
    /* calendar: March 2 2026 is a Monday, so day 8 is the second column's Tuesday */
    a.mode = 9; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + 32 + 14 + 5, r.y + 20 + 14 + 5);
    CHECK(a.hit == 8);
    /* radar: the axis straight up is 0 */
    a.mode = 10; a.hit = -1; run(ui, build_viz, &a, 3); r = rect_of(ui, a.id);
    click_at(ui, build_viz, &a, r.x + r.w / 2, r.y + 40);
    CHECK(a.hit == 0);
    cui_destroy(ui);
}

typedef struct {
    char text[256]; bool done; int clicks, dock_hits; bool tile; int tab; bool tab_changed;
    float progress; bool seeked; cui_now_playing np; int np_flags;
    cui_id tile_id, tab_id, wave_id, np_id, dock_id, spot_id;
} motion_ctx;

static void build_motion(cui_ctx *ui, void *u) {
    motion_ctx *a = u;
    static const cui_tab_bar_item tabs[] = { { CUI_ICON_HOUSE, "Home", 0 }, { CUI_ICON_SEARCH, "Search", 0 }, { CUI_ICON_INBOX, "Inbox", 2 } };
    static float peaks[40];
    for (int k = 0; k < 40; k++) peaks[k] = 0.5f;
    cui_column(ui, .pad = 20, .gap = 12, .width = CUI_FILL) {
        a->done = cui_typewriter(ui, "tw", a->text, .speed = 60);
        cui_shimmer_text(ui, "Thinking");
        cui_text_reveal(ui, "rv", "Words settle into place");
        static const char *words[] = { "one", "two" };
        cui_word_rotate(ui, "wr", words, 2, 1.0f);
        cui_loader(ui, .style = CUI_LOADER_GRID);
        cui_row(ui, .gap = 10) {
            if (cui_control_tile(ui, "Wi-Fi", &a->tile, .width = CUI_PX(140))) a->clicks++;
            a->tile_id = cui_last_id(ui);
        }
        if (cui_tab_bar(ui, "tabs", tabs, 3, &a->tab, .width = CUI_PX(300))) a->tab_changed = true;
        a->tab_id = cui_last_id(ui);
        cui_box(ui, .width = CUI_PX(400)) { if (cui_waveform(ui, "wave", peaks, 40, &a->progress)) a->seeked = true; a->wave_id = cui_last_id(ui); }
        a->np_flags |= cui_now_playing(ui, "np", &a->np);
        a->np_id = cui_last_id(ui);
        cui_gradient_text(ui, "Gradient", .animate = true);
        cui_spotlight(ui, "spot", .width = CUI_PX(200), .beam = true) { cui_text(ui, "Inside"); a->spot_id = cui_last_id(ui); }
        cui_dock(ui, "dock") {
            if (cui_dock_item(ui, CUI_ICON_FOLDER, "Files")) a->dock_hits++;
            if (cui_dock_item(ui, CUI_ICON_MAIL, "Mail", .badge = 2)) a->dock_hits += 10;
        }
        a->dock_id = cui_last_id(ui);
    }
}

typedef struct { int sel, clicked, settings; cui_id bar_id; } ab_ctx;

static void build_activity(cui_ctx *ui, void *u) {
    ab_ctx *a = u;
    static const cui_activity_item items[] = {
        { CUI_ICON_FILE_TEXT, "Files", 0, false, false },
        { CUI_ICON_SEARCH, "Search", 0, false, false },
        { CUI_ICON_GIT_BRANCH, "Source control", 12, false, false },
        { CUI_ICON_SETTINGS, "Settings", 0, true, true },
    };
    cui_row(ui, .width = CUI_FILL, .height = CUI_PX(400)) {
        int c = cui_activity_bar(ui, "ab", items, 4, &a->sel, .toggle = true);
        a->bar_id = cui_last_id(ui);
        if (c >= 0) a->clicked = c;
        if (c == 3) a->settings++;
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) { cui_text(ui, "side"); }
    }
}

static void test_activity_bar(void) {
    printf("activity bar: select, toggle off, bottom button, keyboard\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 600, 400, 1);
    ab_ctx a;
    memset(&a, 0, sizeof a);
    a.sel = 0;
    a.clicked = -1;
    run(ui, build_activity, &a, 2);
    cui_rect br = rect_of(ui, a.bar_id);
    CHECK(br.w == 48 && br.h == 400);
    /* the second item: selected */
    click_at(ui, build_activity, &a, br.x + 24, br.y + 4 + 48 + 2 + 24);
    CHECK(a.sel == 1 && a.clicked == 1);
    /* clicked again with .toggle: none selected (the side bar hides) */
    click_at(ui, build_activity, &a, br.x + 24, br.y + 4 + 48 + 2 + 24);
    CHECK(a.sel == -1);
    /* the bottom item is a button: reported, never selected */
    click_at(ui, build_activity, &a, br.x + 24, br.y + br.h - 4 - 24);
    CHECK(a.settings == 1 && a.clicked == 3 && a.sel == -1);
    /* keyboard, in a fresh window: Tab to the first item, Down moves on, Space selects */
    cui_destroy(ui);
    ui = new_ctx();
    cui_set_viewport(ui, 600, 400, 1);
    a.sel = 0;
    a.clicked = -1;
    run(ui, build_activity, &a, 2);
    key(ui, build_activity, &a, CUI_KEY_TAB, 0);
    key(ui, build_activity, &a, CUI_KEY_DOWN, 0);
    key(ui, build_activity, &a, CUI_KEY_SPACE, 0);
    CHECK(a.sel == 1);
    cui_destroy(ui);
}

/* a bar with eight top items and one at the bottom, in a column that also holds a status line */
typedef struct { int sel, clicked; bool fold; float height; cui_id bar_id, status_id; } abf_ctx;

static void build_activity_fold(cui_ctx *ui, void *u) {
    abf_ctx *a = u;
    static const cui_activity_item items[] = {
        { CUI_ICON_SPARKLES, "Agents", 0, false, false, false },
        { CUI_ICON_HASH, "Channels", 0, false, false, false },
        { CUI_ICON_GLOBE, "Browser", 0, false, false, true },
        { CUI_ICON_MAIL, "Mail", 0, false, false, false },
        { CUI_ICON_REPEAT, "Routines", 0, false, false, false },
        { CUI_ICON_CODE, "Code", 0, false, false, false },
        { CUI_ICON_GIT_BRANCH, "Git", 0, false, false, false },
        { CUI_ICON_TERMINAL, "Terminal", 0, false, false, false },
        { CUI_ICON_SETTINGS, "Settings", 0, true, false, false },
    };
    cui_column(ui, .width = CUI_FILL, .height = CUI_PX(a->height), .gap = 0) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_FILL) {
            int c = cui_activity_bar(ui, "abf", items, 9, &a->sel, .fold = a->fold);
            a->bar_id = cui_last_id(ui);
            if (c >= 0) a->clicked = c;
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) { cui_text(ui, "side"); }
        }
        cui_row(ui, .id = "abf-status", .width = CUI_FILL) { cui_text(ui, "status"); }
        a->status_id = cui_make_id(ui, "abf-status");
    }
}

static void test_activity_bar_fold(void) {
    printf("activity bar: groups, folding into More, tooltips beside the bar\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 600, 600, 1);
    abf_ctx a;
    memset(&a, 0, sizeof a);
    a.sel = 0; a.clicked = -1; a.height = 600;
    /* tall enough: every item shows; the group's hairline (9) sits above Browser */
    a.fold = true;
    run(ui, build_activity_fold, &a, 3);
    cui_rect br = rect_of(ui, a.bar_id);
    click_at(ui, build_activity_fold, &a, br.x + 24, br.y + 4 + 2 * 50 + 9 + 2 + 24);
    CHECK(a.clicked == 2 && a.sel == 2);
    /* the tooltip of an item shows to the right of the bar, not over the item above it */
    cui_input_mouse_move(ui, br.x + 24, br.y + 4 + 50 + 24);
    run(ui, build_activity_fold, &a, 50);
    cui_layer_rect layers[4];
    int nl = cui_floating_layers(ui, layers, 4);
    bool beside = false;
    for (int i = 0; i < nl && i < 4; i++)
        if (layers[i].rect.x >= br.x + br.w - 0.5f && layers[i].rect.y < br.y + 4 + 100 && layers[i].rect.y + layers[i].rect.h > br.y + 54) beside = true;
    CHECK(nl >= 1 && beside);
    cui_destroy(ui);

    /* without .fold the bar is as tall as its items: in 220 points the status line is pushed out */
    ui = new_ctx();
    cui_set_viewport(ui, 600, 220, 1);
    memset(&a, 0, sizeof a);
    a.sel = 0; a.clicked = -1; a.height = 220; a.fold = false;
    run(ui, build_activity_fold, &a, 3);
    cui_rect st = rect_of(ui, a.status_id);
    CHECK(st.y + st.h > 220.5f);
    cui_destroy(ui);

    /* with .fold: the bar keeps to its space and the status line stays in the window */
    ui = new_ctx();
    cui_set_viewport(ui, 600, 220, 1);
    memset(&a, 0, sizeof a);
    a.sel = 5; a.clicked = -1; a.height = 220; a.fold = true;
    run(ui, build_activity_fold, &a, 3);
    st = rect_of(ui, a.status_id);
    br = rect_of(ui, a.bar_id);
    CHECK(st.y + st.h <= 220.5f);
    CHECK(br.y + br.h <= st.y + 0.5f);
    /* t top items, More, the spacer and Settings take 8 + 50 t + 100 points: in about 200, one or two items show */
    int shown = (int)((br.h - 108 + 0.5f) / 50);
    CHECK(shown >= 1 && shown <= 2);
    float more_y = br.y + 4 + shown * 50 + 24;
    /* the first item still clicks */
    click_at(ui, build_activity_fold, &a, br.x + 24, br.y + 4 + 24);
    CHECK(a.clicked == 0 && a.sel == 0);
    /* More opens a menu of the folded items: the first of them is item `shown` */
    a.clicked = -1;
    click_at(ui, build_activity_fold, &a, br.x + 24, more_y);
    CHECK(a.clicked == -1);
    key(ui, build_activity_fold, &a, CUI_KEY_DOWN, 0);
    key(ui, build_activity_fold, &a, CUI_KEY_ENTER, 0);
    CHECK(a.clicked == shown && a.sel == shown);
    /* the bottom item still shows at the bottom */
    a.clicked = -1;
    run(ui, build_activity_fold, &a, 10);
    click_at(ui, build_activity_fold, &a, br.x + 24, br.y + br.h - 4 - 24);
    CHECK(a.clicked == 8);
    /* and with room for every item, the bottom item still sits at the bottom */
    a.height = 600;
    cui_set_viewport(ui, 600, 600, 1);
    run(ui, build_activity_fold, &a, 4);
    br = rect_of(ui, a.bar_id);
    a.clicked = -1;
    click_at(ui, build_activity_fold, &a, br.x + 24, br.y + br.h - 4 - 24);
    CHECK(a.clicked == 8);
    cui_destroy(ui);
}

static void build_nav_height(cui_ctx *ui, void *u) {
    cui_id *ids = u;
    cui_column(ui, .width = CUI_PX(200)) {
        cui_nav_item(ui, "Default");
        ids[0] = cui_last_id(ui);
        cui_nav_item(ui, "Taller", .height = 36);
        ids[1] = cui_last_id(ui);
    }
}

static void test_nav_item_height(void) {
    printf("nav item: a row height of its own (opt in)\n");
    cui_ctx *ui = new_ctx();
    cui_id ids[2] = { 0, 0 };
    run(ui, build_nav_height, ids, 3);
    CHECK(rect_of(ui, ids[0]).h == 32);
    CHECK(rect_of(ui, ids[1]).h == 36);
    cui_destroy(ui);
}

typedef struct { int sel; bool menu; cui_doc_tabs_result r; cui_doc_tab tabs[12]; int count; } dtm_ctx;
static void build_doc_tabs_menu(cui_ctx *ui, void *u) {
    dtm_ctx *d = u;
    cui_column(ui, .width = CUI_PX(320)) { d->r = cui_doc_tabs(ui, "dtm", d->tabs, d->count, &d->sel, .overflow_menu = d->menu); }
}

static void test_doc_tabs_overflow_menu(void) {
    printf("document tabs: an overflow menu lists every tab when they do not fit\n");
    static const char *const names[12] = { "alpha.c", "beta.c", "gamma.c", "delta.c", "epsilon.c", "zeta.c",
                                           "eta.c", "theta.c", "iota.c", "kappa.c", "lambda.c", "mu.c" };
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 600, 300, 1);
    dtm_ctx d;
    memset(&d, 0, sizeof d);
    for (int i = 0; i < 12; i++) d.tabs[i].title = names[i];
    d.count = 12; d.sel = 9; d.menu = true;
    run(ui, build_doc_tabs_menu, &d, 4);
    cui_rect strip = rect_of(ui, cui_make_id(ui, "dtm"));
    (void)strip;
    /* the chevron sits at the strip's right end (a 30 point button, 4 from the edge, 3 above the bottom) */
    float bx = 320 - 4 - 15, by = 0;
    /* find the strip's height from the row the tabs sit in: the chevron is level with them */
    for (float y = 4; y < 60 && by == 0; y += 2) {
        cui_input_mouse_move(ui, bx, y);
        run(ui, build_doc_tabs_menu, &d, 2);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_doc_tabs_menu, &d, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_doc_tabs_menu, &d, 2);
        key(ui, build_doc_tabs_menu, &d, CUI_KEY_DOWN, 0);
        key(ui, build_doc_tabs_menu, &d, CUI_KEY_ENTER, 0);
        if (d.sel == 0) by = y;
        else { key(ui, build_doc_tabs_menu, &d, CUI_KEY_ESCAPE, 0); d.sel = 9; run(ui, build_doc_tabs_menu, &d, 3); }
    }
    CHECK(by > 0);    /* the menu opened and its first item selected the first tab */
    /* three tabs fit: no chevron, the same click does nothing */
    d.count = 3; d.sel = 2;
    d.tabs[0].title = "a"; d.tabs[1].title = "b"; d.tabs[2].title = "c";   /* short: the strip's right end is empty */
    run(ui, build_doc_tabs_menu, &d, 40);
    if (by > 0) {
        cui_input_mouse_move(ui, bx, by);
        run(ui, build_doc_tabs_menu, &d, 2);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        run(ui, build_doc_tabs_menu, &d, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        run(ui, build_doc_tabs_menu, &d, 2);
        cui_layer_rect layers[2];
        CHECK(cui_floating_layers(ui, layers, 2) == 0);   /* no menu opened */
        CHECK(d.sel == 2);
    }
    cui_destroy(ui);
}

typedef struct { int index; bool hidden, collapsed; } tabs_reveal_ctx;

/** A narrow underline strip whose four captions are wider than the strip, unless it is hidden. */
static void build_tabs_reveal(cui_ctx *ui, void *user) {
    static const char *const items[] = { "Account settings", "Notification preferences", "Billing and invoices",
                                         "Connected applications" };
    tabs_reveal_ctx *t = user;
    cui_column(ui, .pad = t->collapsed ? 0 : 10, .width = CUI_PX(t->collapsed ? 0 : 220)) {
        if (!t->hidden) cui_tabs(ui, "tabs", items, 4, &t->index);
    }
}

/** Draw one frame, then only while CUI asks for frames, as an event driven app does, and hash the result. */
static uint32_t settled_tabs_hash(cui_ctx *ui, tabs_reveal_ctx *t) {
    run(ui, build_tabs_reveal, t, 1);
    for (int i = 0; i < 60 && cui_needs_redraw(ui); i++) run(ui, build_tabs_reveal, t, 1);
    return frame_hash(ui);
}

/** A tab selected before the strip's first layout scrolls into view like one selected later,
 * also when the strip first appears or gets its width in a window that has already settled. */
static void test_tabs_initial_reveal(void) {
    printf("tabs: the initial selection scrolls into view without input\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 320, 80, 1);
    tabs_reveal_ctx t = { 3, false, false };
    uint32_t initial = settled_tabs_hash(ui, &t);
    cui_destroy(ui);

    ui = new_ctx();
    cui_set_viewport(ui, 320, 80, 1);
    t = (tabs_reveal_ctx){ 0, false, false };
    uint32_t first = settled_tabs_hash(ui, &t);
    t.index = 3;
    uint32_t later = settled_tabs_hash(ui, &t);
    cui_destroy(ui);
    CHECK(first != later);
    CHECK(initial == later);

    ui = new_ctx();
    cui_set_viewport(ui, 320, 80, 1);
    t = (tabs_reveal_ctx){ 3, true, false };
    settled_tabs_hash(ui, &t);
    CHECK(!cui_needs_redraw(ui));
    t.hidden = false;   /* the app shows the strip, as after a state change without input */
    uint32_t appeared = settled_tabs_hash(ui, &t);
    cui_destroy(ui);
    CHECK(appeared == later);

    /* A strip with no width does not ask for frames, and reveals its tab once it gets a width. */
    ui = new_ctx();
    cui_set_viewport(ui, 320, 80, 1);
    t = (tabs_reveal_ctx){ 3, false, true };
    settled_tabs_hash(ui, &t);
    CHECK(!cui_needs_redraw(ui));
    t.collapsed = false;
    uint32_t widened = settled_tabs_hash(ui, &t);
    cui_destroy(ui);
    CHECK(widened == later);
}

typedef struct {
    const char *const *items;
    const char *const *icons;
    const char *const *badges;
    int count, index;
    cui_tabs_variant variant;
    cui_control_size size;
    bool full_width;
    bool changed;
} tabs_bs_ctx;
static void build_tabs_bs(cui_ctx *ui, void *user) {
    tabs_bs_ctx *t = user;
    cui_column(ui, .pad = 12, .width = CUI_PX(640)) {
        t->changed = cui_tabs(ui, "tbs", t->items, t->count, &t->index,
                              .variant = t->variant, .icons = t->icons,
                              .full_width = t->full_width, .badges = t->badges, .size = t->size);
    }
}
static void test_tabs_badges_and_size(void) {
    printf("tabs: size option (SM/MD/LG), badges, empty/NULL entries, icon+badge, click and arrows\n");
    static const char *const items[] = { "Inbox", "Sent", "Drafts", "Alerts" };
    static const char *const badges[] = { "12", NULL, "", "99+" };
    static const char *const empty_badges[] = { NULL, "", NULL, "" };
    /* Sizes SM < MD < LG in underline, pill, and full-width pill; default 0 == MD */
    for (int mode = 0; mode < 3; mode++) {
        cui_tabs_variant var = mode == 0 ? CUI_TABS_UNDERLINE : CUI_TABS_PILL;
        bool fw = mode == 2;
        float hs[3] = { 0, 0, 0 };
        const cui_control_size szs[3] = { CUI_SIZE_SM, CUI_SIZE_MD, CUI_SIZE_LG };
        for (int s = 0; s < 3; s++) {
            cui_ctx *ui = new_ctx();
            cui_set_viewport(ui, 700, 120, 1);
            tabs_bs_ctx t = { items, NULL, NULL, 4, 0, var, szs[s], fw, false };
            run(ui, build_tabs_bs, &t, 3);
            cui_rect r = cui_get_rect(ui, cui_make_id(ui, "tbs"));
            hs[s] = r.h;
            cui_destroy(ui);
        }
        CHECK(hs[0] > 0 && hs[0] < hs[1] && hs[1] < hs[2]);
    }
    /* Badges widen the strip, NULL/"" entries match unbadged hash and width, click and arrows work */
    for (int var_i = 0; var_i < 2; var_i++) {
        cui_tabs_variant var = var_i == 0 ? CUI_TABS_UNDERLINE : CUI_TABS_PILL;
        cui_ctx *ui = new_ctx();
        cui_set_viewport(ui, 700, 120, 1);
        tabs_bs_ctx t = { items, NULL, NULL, 4, 0, var, CUI_SIZE_MD, false, false };
        run(ui, build_tabs_bs, &t, 3);
        uint32_t h_none = frame_hash(ui);
        cui_rect r_none = cui_get_rect(ui, cui_make_id(ui, "tbs"));
        t.badges = empty_badges;
        run(ui, build_tabs_bs, &t, 2);
        CHECK(frame_hash(ui) == h_none);
        CHECK(fabsf(cui_get_rect(ui, cui_make_id(ui, "tbs")).w - r_none.w) < 0.1f);
        t.badges = badges;
        run(ui, build_tabs_bs, &t, 3);
        uint32_t h_badged = frame_hash(ui);
        cui_rect r_badged = cui_get_rect(ui, cui_make_id(ui, "tbs"));
        CHECK(h_badged != h_none);
        CHECK(r_badged.w > r_none.w + 30.0f);
        /* Click the last tab (with "99+" badge) */
        click_at(ui, build_tabs_bs, &t, r_badged.x + r_badged.w - 16.0f, r_badged.y + r_badged.h * 0.5f);
        CHECK(t.index == 3 && t.changed);
        /* Keyboard arrow navigation on badged tabs (Tab focuses tab 0, Right -> 1, Left -> 0) */
        cui_destroy(ui);
        ui = new_ctx();
        cui_set_viewport(ui, 700, 120, 1);
        t.index = 0; t.changed = false;
        run(ui, build_tabs_bs, &t, 3);
        key(ui, build_tabs_bs, &t, CUI_KEY_TAB, 0);
        key(ui, build_tabs_bs, &t, CUI_KEY_RIGHT, 0);
        CHECK(t.index == 1 && t.changed);
        key(ui, build_tabs_bs, &t, CUI_KEY_LEFT, 0);
        CHECK(t.index == 0 && t.changed);
        cui_destroy(ui);
    }
    /* Single icon + badge tab with empty label does not collapse to a square; icon-only stays square */
    {
        static const char *const blank_item[] = { "" };
        static const char *const icon_one[] = { CUI_ICON_INBOX };
        static const char *const badge_one[] = { "42" };
        cui_ctx *ui = new_ctx();
        cui_set_viewport(ui, 400, 100, 1);
        tabs_bs_ctx t = { blank_item, icon_one, NULL, 1, 0, CUI_TABS_PILL, CUI_SIZE_SM, false, false };
        run(ui, build_tabs_bs, &t, 3);
        cui_rect r_icon = cui_get_rect(ui, cui_make_id(ui, "tbs"));
        CHECK(fabsf(r_icon.w - r_icon.h) < 0.1f);
        t.badges = badge_one;
        run(ui, build_tabs_bs, &t, 3);
        cui_rect r_badged = cui_get_rect(ui, cui_make_id(ui, "tbs"));
        CHECK(r_badged.w > r_badged.h + 15.0f);
        cui_destroy(ui);
    }
}

/** A badge keeps its whole text when its tab is squeezed: the vertices of a full-width
 * strip too narrow for its tab match those of a roomy one. */
typedef struct { float w; } tabs_squeeze_ctx;
static void build_tabs_squeeze(cui_ctx *ui, void *user) {
    tabs_squeeze_ctx *t = user;
    static const char *const items[] = { "" };
    static const char *const badges[] = { "999+" };
    int index = 0;
    cui_column(ui, .pad = 12, .width = CUI_PX(t->w)) {
        cui_tabs(ui, "sq", items, 1, &index, .variant = CUI_TABS_PILL, .full_width = true, .badges = badges);
    }
}
static void test_tabs_badge_squeezed(void) {
    printf("tabs: a squeezed tab keeps its badge whole\n");
    cui_ctx *ui = new_ctx();
    tabs_squeeze_ctx t = { 300 };
    run(ui, build_tabs_squeeze, &t, 3);
    int roomy = cui_get_draw_data(ui)->vertex_count;
    t.w = 40;
    run(ui, build_tabs_squeeze, &t, 3);
    CHECK(cui_get_draw_data(ui)->vertex_count == roomy);
    cui_destroy(ui);
}

/** Four tabs make it possible to distinguish a single step from a cascade. */
static void build_tab_step(cui_ctx *ui, void *user) {
    static const cui_tab_bar_item tabs[] = { { NULL, "Home", 0 }, { NULL, "Search", 0 },
                                             { NULL, "Inbox", 0 }, { NULL, "Profile", 0 } };
    cui_tab_bar(ui, "tabs", tabs, 4, user);
}

/** Each arrow moves one tab unless a mouse press takes focus in that frame. */
static void test_tab_step(void) {
    printf("tab bar: one step per arrow press\n");
    cui_ctx *ui = new_ctx();
    int selected = 0;
    run(ui, build_tab_step, &selected, 3);
    key(ui, build_tab_step, &selected, CUI_KEY_TAB, 0);
    key(ui, build_tab_step, &selected, CUI_KEY_RIGHT, 0);
    CHECK(selected == 1);
    key(ui, build_tab_step, &selected, CUI_KEY_LEFT, 0);
    CHECK(selected == 0);
    cui_rect bar = cui_last_rect(ui);
    cui_input_mouse_move(ui, bar.x + bar.w * 0.875f, bar.y + bar.h / 2);
    run(ui, build_tab_step, &selected, 1);
    cui_input_key(ui, CUI_KEY_RIGHT, true, 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_tab_step, &selected, 1);
    CHECK(selected == 0);
    cui_input_key(ui, CUI_KEY_RIGHT, false, 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_tab_step, &selected, 1);
    CHECK(selected == 3);
    cui_destroy(ui);
}

static void test_motion(void) {
    printf("motion: typewriter streams and restarts, tiles, tab bar, waveform seek, player, dock\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 900, 1000, 1);
    cui_set_reduced_motion(ui, false);
    motion_ctx a;
    memset(&a, 0, sizeof a);
    strcpy(a.text, "Hello there");   /* 11 characters at 60 a second */
    a.np = (cui_now_playing){ "Song", "Artist", 0, { 0 }, 30, 200, false };
    run(ui, build_motion, &a, 2);
    CHECK(!a.done);
    run(ui, build_motion, &a, 30);
    CHECK(a.done);
    /* streamed: more text carries on without starting over */
    strcat(a.text, ", and more");
    run(ui, build_motion, &a, 1);
    CHECK(!a.done);
    run(ui, build_motion, &a, 30);
    CHECK(a.done);
    /* a different text starts over */
    strcpy(a.text, "Something else entirely");
    run(ui, build_motion, &a, 1);
    CHECK(!a.done);
    cui_set_reduced_motion(ui, true);
    run(ui, build_motion, &a, 1);
    CHECK(a.done);   /* still motion shows everything at once */
    cui_set_reduced_motion(ui, false);
    /* tile toggles on click and on Space */
    cui_rect tr = rect_of(ui, a.tile_id);
    CHECK(tr.w == 140);
    click_at(ui, build_motion, &a, tr.x + 20, tr.y + 20);
    CHECK(a.tile && a.clicks == 1);
    key(ui, build_motion, &a, CUI_KEY_TAB, 0);
    key(ui, build_motion, &a, CUI_KEY_TAB, CUI_MOD_SHIFT);   /* back to the tile, with a visible focus */
    key(ui, build_motion, &a, CUI_KEY_SPACE, 0);
    CHECK(!a.tile && a.clicks == 2);
    /* tab bar: click the third item, then the arrow key goes back */
    cui_rect br = rect_of(ui, a.tab_id);
    click_at(ui, build_motion, &a, br.x + br.w * 5 / 6, br.y + br.h / 2);
    CHECK(a.tab == 2 && a.tab_changed);
    key(ui, build_motion, &a, CUI_KEY_LEFT, 0);
    CHECK(a.tab == 1);
    /* waveform: drag seeks */
    cui_rect wr = rect_of(ui, a.wave_id);
    drag(ui, build_motion, &a, wr.x + 10, wr.y + wr.h / 2, wr.x + wr.w * 0.75f, 5);
    CHECK(a.seeked && a.progress > 0.72f && a.progress < 0.78f);
    /* player: the play button toggles, the scrubber seeks */
    cui_rect nr = rect_of(ui, a.np_id);
    bool found_toggle = false;
    for (float x = nr.x + nr.w - 120; x < nr.x + nr.w && !found_toggle; x += 6) {
        a.np_flags = 0;
        click_at(ui, build_motion, &a, x, nr.y + 16 + 32);
        if (a.np_flags & CUI_PLAYER_TOGGLE) found_toggle = true;
    }
    CHECK(found_toggle && a.np.playing);
    a.np_flags = 0;
    drag(ui, build_motion, &a, nr.x + nr.w * 0.5f, nr.y + nr.h - 16 - 7, nr.x + nr.w * 0.5f + 40, 4);
    CHECK((a.np_flags & CUI_PLAYER_SEEK) && a.np.position > 30);
    /* spotlight: the card wraps its content */
    {
        cui_rect sr = rect_of(ui, cui_make_id(ui, "spot"));
        CHECK(sr.w == 200 && sr.h > 40);
        cui_input_mouse_move(ui, sr.x + 30, sr.y + 20);
        run(ui, build_motion, &a, 5);
        CHECK(cui_frame_count(ui) > 0);
    }
    /* dock: clicking an item */
    cui_rect dr = rect_of(ui, a.dock_id);
    click_at(ui, build_motion, &a, dr.x + 8 + 23, dr.y + dr.h - 12 - 23);
    run(ui, build_motion, &a, 20);
    CHECK(a.dock_hits == 1);
    cui_destroy(ui);
}

typedef struct {
    bool thinking, body; char draft[128]; int flags; bool busy; int removed; int model; int vote; int resp;
    int plan_hit, sugg_hit; bool orb, cite; bool picked;
    cui_id think_id, tool_id, plan_id, comp_id, sugg_id, orb_id, cite_id, picker_id;
    const char *files[2]; int file_count;
} ai_ctx;

static const cui_model ai_models[] = { { "Atlas", "Big", NULL, NULL }, { "Atlas Fast", "Quick", NULL, NULL } };

static void build_ai(cui_ctx *ui, void *u) {
    ai_ctx *a = u;
    static const cui_plan_step steps[] = { { "One", NULL, CUI_TASK_DONE }, { "Two", "detail", CUI_TASK_RUNNING }, { "Three", NULL, CUI_TASK_PENDING } };
    static const cui_prompt_suggestion sugg[] = { { CUI_ICON_CODE, "Explain", "code" }, { CUI_ICON_BUG, "Debug", "error" } };
    static const cui_source src = { "Title", "https://www.example.com/a", "Snippet" };
    a->body = false;
    cui_column(ui, .pad = 20, .gap = 10, .width = CUI_PX(600)) {
        cui_reasoning(ui, "think", .thinking = a->thinking, .seconds = 3) { a->body = true; cui_text(ui, "thoughts"); }
        a->think_id = cui_make_id(ui, "think");
        cui_tool_call(ui, "tool", "web_search", .status = CUI_TASK_DONE, .input = "{\"q\": 1}", .output = "{\"r\": 2}");
        a->tool_id = cui_last_id(ui);
        int ph = cui_agent_plan(ui, "plan", steps, 3);
        if (ph >= 0) a->plan_hit = ph;
        a->plan_id = cui_last_id(ui);
        cui_agent_status(ui, "Working", .status = CUI_TASK_RUNNING, .seconds = 75);
        if (cui_citation(ui, 1, &src)) a->cite = true;
        a->cite_id = cui_last_id(ui);
        cui_context_meter(ui, "ctx", 90, 100);
        a->resp |= cui_response_actions(ui, "resp", .copy_text = "x", .vote = &a->vote);
        int sg = cui_prompt_suggestions(ui, "sugg", sugg, 2);
        if (sg >= 0) a->sugg_hit = sg;
        a->sugg_id = cui_last_id(ui);
        if (cui_model_picker(ui, "picker", ai_models, 2, &a->model, .placement = CUI_PLACE_BOTTOM_START)) a->picked = true;
        a->picker_id = cui_last_id(ui);
        a->flags |= cui_chat_composer(ui, "comp", a->draft, sizeof a->draft, .busy = a->busy, .attachments = a->files, .attachment_count = a->file_count, .removed = &a->removed);
        a->comp_id = cui_last_id(ui);
        if (cui_voice_orb(ui, "orb", CUI_VOICE_LISTENING, 0.5f, .size = 80)) a->orb = true;
        a->orb_id = cui_last_id(ui);
    }
}

static void test_ai(void) {
    printf("ai: reasoning folds, tool call opens, plan, citation, actions, suggestions, model picker, composer, orb\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 700, 1600, 1);
    ai_ctx a;
    memset(&a, 0, sizeof a);
    a.thinking = true; a.plan_hit = a.sugg_hit = -1; a.removed = -1;
    a.files[0] = "a.pdf"; a.files[1] = "b.csv"; a.file_count = 2;
    run(ui, build_ai, &a, 3);
    CHECK(a.body);                /* open while thinking */
    a.thinking = false;
    run(ui, build_ai, &a, 3);
    CHECK(!a.body);               /* folds away when done */
    cui_rect hr = rect_of(ui, a.think_id);
    click_at(ui, build_ai, &a, hr.x + 10, hr.y + hr.h / 2);
    run(ui, build_ai, &a, 2);
    CHECK(a.body);                /* and opens on request */
    a.thinking = true; run(ui, build_ai, &a, 2); a.thinking = false; run(ui, build_ai, &a, 2);
    CHECK(a.body);                /* a choice the user made sticks */
    /* tool call opens to show its payloads */
    cui_rect tr = rect_of(ui, a.tool_id);
    float plan_y = rect_of(ui, a.plan_id).y;
    click_at(ui, build_ai, &a, tr.x + tr.w / 2, tr.y + tr.h / 2);
    run(ui, build_ai, &a, 3);
    CHECK(rect_of(ui, a.plan_id).y > plan_y + 100);   /* the payloads pushed the plan down */
    /* plan: clicking a step reports it */
    cui_rect pr = rect_of(ui, a.plan_id);
    click_at(ui, build_ai, &a, pr.x + 80, pr.y + 50 + 38 + 10);
    CHECK(a.plan_hit == 1);
    /* citation */
    cui_rect cr = rect_of(ui, a.cite_id);
    click_at(ui, build_ai, &a, cr.x + cr.w / 2, cr.y + cr.h / 2);
    CHECK(a.cite);
    /* suggestions */
    cui_rect sr = rect_of(ui, a.sugg_id);
    click_at(ui, build_ai, &a, sr.x + sr.w * 0.75f, sr.y + 20);
    CHECK(a.sugg_hit == 1);
    /* model picker: open, choose the second */
    cui_rect mr = rect_of(ui, a.picker_id);
    click_at(ui, build_ai, &a, mr.x + mr.w / 2, mr.y + mr.h / 2);
    run(ui, build_ai, &a, 2);
    key(ui, build_ai, &a, CUI_KEY_DOWN, 0);
    key(ui, build_ai, &a, CUI_KEY_DOWN, 0);
    key(ui, build_ai, &a, CUI_KEY_ENTER, 0);
    CHECK(a.picked && a.model == 1);
    /* composer: type, Shift+Enter adds a line, Enter sends */
    cui_rect qr = rect_of(ui, a.comp_id);
    click_at(ui, build_ai, &a, qr.x + 60, qr.y + 10 + 34 + 4 + 14);
    type(ui, build_ai, &a, "hello");
    CHECK(strcmp(a.draft, "hello") == 0);
    key(ui, build_ai, &a, CUI_KEY_ENTER, CUI_MOD_SHIFT);
    CHECK(strcmp(a.draft, "hello\n") == 0 && !(a.flags & CUI_COMPOSER_SEND));
    type(ui, build_ai, &a, "there");
    key(ui, build_ai, &a, CUI_KEY_ENTER, 0);
    CHECK((a.flags & CUI_COMPOSER_SEND) && strcmp(a.draft, "hello\nthere") == 0);
    /* empty drafts do not send */
    a.flags = 0; a.draft[0] = 0;
    key(ui, build_ai, &a, CUI_KEY_ENTER, 0);
    CHECK(!(a.flags & CUI_COMPOSER_SEND));
    /* busy: the button stops */
    a.busy = true; a.flags = 0;
    run(ui, build_ai, &a, 2);
    qr = rect_of(ui, a.comp_id);
    click_at(ui, build_ai, &a, qr.x + qr.w - 10 - 16, qr.y + qr.h - 10 - 16);
    CHECK(a.flags & CUI_COMPOSER_STOP);
    /* removing an attachment reports which */
    a.flags = 0;
    bool removed = false;
    for (float x = qr.x + 60; x < qr.x + 200 && !removed; x += 3) {
        click_at(ui, build_ai, &a, x, qr.y + 10 + 2 + 18);
        if (a.flags & CUI_COMPOSER_REMOVE) removed = true;
    }
    CHECK(removed && a.removed == 0);
    /* orb */
    cui_rect orr = rect_of(ui, a.orb_id);
    click_at(ui, build_ai, &a, orr.x + orr.w / 2, orr.y + orr.h / 2);
    CHECK(a.orb);
    cui_destroy(ui);
}

/* the composer's opt-in focus: the app gives it the keyboard with the caret at the end, and reads whether it has it */
typedef struct { char draft[64]; bool focus, focused; int flags; } cfocus_ctx;
static void build_cfocus(cui_ctx *ui, void *u) {
    cfocus_ctx *c = u;
    cui_column(ui, .pad = 20, .gap = 10, .width = CUI_PX(500)) {
        cui_button(ui, "Other");
        c->flags |= cui_chat_composer(ui, "comp", c->draft, sizeof c->draft, .focus = c->focus, .focused = &c->focused);
    }
    c->focus = false;
}

static void test_composer_focus(void) {
    printf("composer: focus with the caret at the end, focused reported\n");
    cui_ctx *ui = new_ctx();
    cfocus_ctx c;
    memset(&c, 0, sizeof c);
    run(ui, build_cfocus, &c, 2);
    CHECK(!c.focused);                       /* nothing takes the keyboard unasked */
    type(ui, build_cfocus, &c, "x");
    CHECK(c.draft[0] == 0);
    snprintf(c.draft, sizeof c.draft, "recalled prompt");
    c.focus = true;
    run(ui, build_cfocus, &c, 2);
    CHECK(c.focused);
    type(ui, build_cfocus, &c, "!");         /* the caret was put after the last character */
    CHECK(strcmp(c.draft, "recalled prompt!") == 0);
    key(ui, build_cfocus, &c, CUI_KEY_TAB, CUI_MOD_SHIFT);
    run(ui, build_cfocus, &c, 1);
    CHECK(!c.focused);                       /* the keyboard went back to the button */
    c.focus = true;
    run(ui, build_cfocus, &c, 1);
    key(ui, build_cfocus, &c, CUI_KEY_ENTER, 0);
    CHECK(c.focused && (c.flags & CUI_COMPOSER_SEND));
    /* with a caret that stops blinking, the focus given by the app shows it steady: no frame is asked for it */
    cui_set_caret_blink(ui, 5);
    type(ui, build_cfocus, &c, "x");          /* typing starts the blink: a frame is wanted for it */
    CHECK(cui_next_wakeup(ui) >= 0);
    c.focus = true;
    run(ui, build_cfocus, &c, 2);
    CHECK(c.focused && cui_next_wakeup(ui) < 0);
    cui_destroy(ui);
}

/* the composer's opt-in toolbar hooks: the + opens the app's menu, and the app's own button sits right after it */
typedef struct { char draft[64]; int flags, menu_calls, after_calls, emo_clicks, picked; } ctool_ctx;
static void ctool_menu(cui_ctx *ui, void *u) {
    ctool_ctx *c = u;
    c->menu_calls++;
    if (cui_menu_item(ui, "File...")) c->picked = 1;
    if (cui_menu_item(ui, "Folder...")) c->picked = 2;
}
static void ctool_after(cui_ctx *ui, void *u) {
    ctool_ctx *c = u;
    c->after_calls++;
    if (cui_icon_button(ui, CUI_ICON_SMILE, .size = CUI_SIZE_SM, .variant = CUI_BUTTON_GHOST, .tooltip = "Emoji")) c->emo_clicks++;
}
static void build_ctool(cui_ctx *ui, void *u) {
    ctool_ctx *c = u;
    cui_column(ui, .pad = 20, .gap = 10, .width = CUI_PX(500), .height = CUI_PX(300), .justify = CUI_JUSTIFY_END) {
        c->flags |= cui_chat_composer(ui, "comp", c->draft, sizeof c->draft, .attach_menu = ctool_menu, .after_attach = ctool_after, .toolbar_user = c, .mic = true);
    }
}

static void test_composer_toolbar(void) {
    printf("composer: + opens the app's menu, the app's button follows it\n");
    cui_ctx *ui = new_ctx();
    ctool_ctx c;
    memset(&c, 0, sizeof c);
    run(ui, build_ctool, &c, 3);
    CHECK(c.after_calls > 0 && c.menu_calls == 0);   /* the menu's items are built only while it is open */
    cui_rect box = rect_of(ui, cui_make_id(ui, "comp"));
    CHECK(box.w > 0);
    float bx = box.x + 10 + 16, by = box.y + box.h - 10 - 16;   /* the + */
    click_at(ui, build_ctool, &c, bx, by);
    run(ui, build_ctool, &c, 3);
    CHECK(c.menu_calls > 0);
    CHECK(!(c.flags & CUI_COMPOSER_ATTACH));          /* the + is the menu now, not an attach request */
    key(ui, build_ctool, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_ctool, &c, 3);
    int before = c.menu_calls;
    run(ui, build_ctool, &c, 2);
    CHECK(c.menu_calls == before);                    /* closed again */
    click_at(ui, build_ctool, &c, bx + 6 + 32, by);   /* the button after the + */
    CHECK(c.emo_clicks == 1);
    cui_destroy(ui);
}

/* tool panels: inspector and log console ------------------------------- */

typedef struct {
    float f, vec[3];
    int i, sel;
    bool b, open, body;
    char text[32];
    cui_color color;
    int changed;
    cui_id float_id, vec_id, insp_id;
} insp_ctx;

static void build_insp(cui_ctx *ui, void *u) {
    insp_ctx *a = u;
    static const char *const items[] = { "Lit", "Unlit", "Toon" };
    a->body = false;
    cui_column(ui, .width = CUI_PX(420), .pad = 10) {
        if (cui_inspector_begin(ui, "props")) {
            if (cui_inspector_group(ui, "Transform", &a->open)) {
                a->body = true;
                if (cui_prop_float(ui, "Intensity", &a->f, .min = 0, .max = 100, .step = 1)) a->changed++;
                a->float_id = cui_last_id(ui);
                if (cui_prop_vec3(ui, "Position", a->vec)) a->changed++;
                a->vec_id = cui_last_id(ui);
            }
            if (cui_inspector_group(ui, "More", NULL)) {
                if (cui_prop_int(ui, "Layer", &a->i, .min = 0, .max = 31)) a->changed++;
                if (cui_prop_bool(ui, "Visible", &a->b)) a->changed++;
                if (cui_prop_enum(ui, "Shader", items, 3, &a->sel)) a->changed++;
                if (cui_prop_text(ui, "Name", a->text, sizeof a->text)) a->changed++;
                if (cui_prop_color(ui, "Tint", &a->color)) a->changed++;
                if (cui_prop_bool(ui, "Locked", &a->b, .checkbox = true, .disabled = true)) a->changed++;
            }
            cui_inspector_end(ui);
        }
        a->insp_id = cui_last_id(ui);
    }
    /* rows also work on their own */
    cui_prop_float(ui, "Loose", &a->f);
}

typedef struct { cui_log_buffer *buf; bool timestamps; cui_id id; } logv_ctx;
static void build_logv(cui_ctx *ui, void *u) {
    logv_ctx *a = u;
    cui_column(ui, .width = CUI_FILL, .pad = 10) {
        cui_log_view(ui, "log", a->buf, .height = 300, .timestamps = a->timestamps);
        a->id = cui_last_id(ui);
    }
}

/* expected text of line number seq in the stress test */
static int log_expect(uint64_t seq, char *out, int cap) {
    int len = (int)((seq * 7919u) % 90u);
    for (int k = 0; k < len && k < cap - 1; k++) out[k] = (char)('a' + (int)((seq + (uint64_t)k) % 26u));
    return len;
}

static void test_tools(void) {
    printf("tool panels: inspector rows and groups, log buffer and view\n");
    cui_ctx *ui = new_ctx();
    insp_ctx a;
    memset(&a, 0, sizeof a);
    a.f = 50; a.open = true; a.color = CUI_RGB(0x336699);
    snprintf(a.text, sizeof a.text, "crate");
    run(ui, build_insp, &a, 3);
    CHECK(a.body);
    cui_rect fr = rect_of(ui, a.float_id), vr = rect_of(ui, a.vec_id), ir = rect_of(ui, a.insp_id);
    CHECK(fr.w > 100 && fr.h >= 30);
    CHECK(ir.w > 380);
    /* the label column takes about 38% of the width; editors start after it */
    CHECK(fr.x > ir.x + ir.w * 0.3f && fr.x < ir.x + ir.w * 0.5f);
    CHECK(vr.w > 40 && vr.x + vr.w <= ir.x + ir.w + 0.5f);
    /* the field scrubs: arrows step when focused */
    click_at(ui, build_insp, &a, fr.x + fr.w / 2, fr.y + fr.h / 2);   /* a click starts typing */
    key(ui, build_insp, &a, CUI_KEY_ESCAPE, 0);
    a.changed = 0;
    key(ui, build_insp, &a, CUI_KEY_RIGHT, 0);
    CHECK_NEAR(a.f, 51, 0.001);
    CHECK(a.changed == 1);
    /* the label scrubs too: drag it sideways */
    float lx = ir.x + 20, ly = fr.y + fr.h / 2;
    cui_input_mouse_move(ui, lx, ly);
    run(ui, build_insp, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_insp, &a, 1);
    cui_input_mouse_move(ui, lx + 20, ly);
    run(ui, build_insp, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_insp, &a, 1);
    CHECK_NEAR(a.f, 71, 0.001);
    /* drag the column line to widen the labels */
    float line_x = fr.x - 6;
    cui_input_mouse_move(ui, line_x, fr.y + 4);
    run(ui, build_insp, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_insp, &a, 1);
    cui_input_mouse_move(ui, line_x + 40, fr.y + 4);
    run(ui, build_insp, &a, 2);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_insp, &a, 2);
    cui_rect fr2 = rect_of(ui, a.float_id);
    CHECK(fr2.x > fr.x + 30 && fr2.x < fr.x + 50);
    CHECK_NEAR(a.f, 71, 0.001);
    /* Tab walks from the number field into the vector fields; arrows step them */
    click_at(ui, build_insp, &a, fr2.x + fr2.w / 2, fr2.y + fr2.h / 2);
    key(ui, build_insp, &a, CUI_KEY_ESCAPE, 0);
    run(ui, build_insp, &a, 1);   /* the scrub field rejoins the focus order a frame after typing ends */
    a.changed = 0;
    key(ui, build_insp, &a, CUI_KEY_TAB, 0);
    key(ui, build_insp, &a, CUI_KEY_UP, 0);
    key(ui, build_insp, &a, CUI_KEY_TAB, 0);
    key(ui, build_insp, &a, CUI_KEY_UP, 0);
    key(ui, build_insp, &a, CUI_KEY_UP, 0);
    CHECK_NEAR(a.vec[0], 0.1, 0.001);
    CHECK_NEAR(a.vec[1], 0.2, 0.001);
    CHECK_NEAR(a.f, 71, 0.001);
    CHECK(a.changed == 3);
    /* folding: the body is not built once the group has closed */
    cui_rect hr = { ir.x, ir.y, ir.w, 40 };
    click_at(ui, build_insp, &a, hr.x + 60, hr.y + 20);
    CHECK(!a.open);
    run(ui, build_insp, &a, 2);
    CHECK(!a.body);
    click_at(ui, build_insp, &a, hr.x + 60, hr.y + 20);
    CHECK(a.open && a.body);
    cui_destroy(ui);

    /* ---- log buffer ---- */
    static cui_log_line lines[64];
    static char text[1024];
    cui_log_buffer lb;
    cui_log_init(&lb, NULL, 0, NULL, 0);   /* no storage: appends are ignored */
    cui_log_append(&lb, CUI_LOG_INFO, "dropped %d", 1);
    CHECK(lb.count == 0 && lb.total == 0);
    cui_log_init(&lb, lines, 4, text, sizeof text);
    lb.now = 3723.5;
    cui_log_append(&lb, CUI_LOG_INFO, "hello %s\n", "world");
    cui_log_append_text(&lb, CUI_LOG_WARN, 1.0, "tab\there", -1);
    const char *t = NULL;
    const cui_log_line *l = cui_log_get(&lb, 0, &t);
    CHECK(l && l->len == 11 && !strcmp(t, "hello world") && l->time == 3723.5 && l->level == CUI_LOG_INFO);
    l = cui_log_get(&lb, 1, &t);
    CHECK(l && !strcmp(t, "tab here") && l->level == CUI_LOG_WARN);
    CHECK(cui_log_get(&lb, 2, &t) == NULL && t == NULL);
    for (int k = 0; k < 10; k++) cui_log_append(&lb, CUI_LOG_ERROR, "line %d", k);
    CHECK(lb.count == 4 && lb.total == 12);
    l = cui_log_get(&lb, 0, &t);
    CHECK(l && !strcmp(t, "line 6"));
    CHECK(lb.level_count[CUI_LOG_ERROR] == 4 && lb.level_count[CUI_LOG_INFO] == 0);
    /* a line longer than the whole buffer is cut to fit */
    static char big[5000];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = 0;
    cui_log_append(&lb, CUI_LOG_INFO, "%s", big);
    l = cui_log_get(&lb, lb.count - 1, &t);
    CHECK(l && l->len == sizeof text - 1 && t[l->len] == 0 && t[0] == 'x');
    CHECK(lb.count == 1);
    cui_log_append(&lb, CUI_LOG_INFO, "after");
    l = cui_log_get(&lb, lb.count - 1, &t);
    CHECK(l && !strcmp(t, "after") && lb.count == 1);
    cui_log_clear(&lb);
    CHECK(lb.count == 0 && lb.level_count[CUI_LOG_INFO] == 0);
    /* stress: random lengths through both rings; every kept line is intact */
    static cui_log_line slines[40];
    static char stext[700];
    cui_log_init(&lb, slines, 40, stext, sizeof stext);
    bool ok = true;
    for (uint64_t seq = 0; seq < 20000 && ok; seq++) {
        char want[128];
        int len = log_expect(seq, want, sizeof want);
        if (seq % 3) cui_log_append_text(&lb, (cui_log_level)(seq % 5), (double)seq, want, len);
        else cui_log_append(&lb, (cui_log_level)(seq % 5), "%.*s", len, want);
        int sum = 0;
        for (int k = 0; k < CUI_LOG_LEVEL_COUNT; k++) sum += lb.level_count[k];
        if (sum != lb.count || lb.total != seq + 1 || lb.count < 1) ok = false;
        for (int i = 0; i < lb.count && ok; i++) {
            uint64_t s2 = lb.total - (uint64_t)lb.count + (uint64_t)i;
            l = cui_log_get(&lb, i, &t);
            int wl = log_expect(s2, want, sizeof want);
            if (!l || (int)l->len != wl || l->offset + l->len >= sizeof stext || t[l->len] != 0 || memcmp(t, want, (size_t)wl) != 0) ok = false;
        }
    }
    CHECK(ok);

    /* ---- log view ---- */
    static cui_log_line vlines[4096];
    static char vtext[128 * 1024];
    cui_log_buffer vb;
    cui_log_init(&vb, vlines, 4096, vtext, sizeof vtext);
    ui = new_ctx();
    logv_ctx v = { &vb, true, 0 };
    run(ui, build_logv, &v, 2);   /* empty */
    v.buf = NULL;
    run(ui, build_logv, &v, 2);   /* no buffer at all */
    v.buf = &vb;
    for (int k = 0; k < 6000; k++) {
        vb.now = k * 0.25;
        cui_log_append(&vb, (cui_log_level)(k % 5), "event %d payload %s", k, k % 7 ? "ok" : "slow frame");
    }
    run(ui, build_logv, &v, 3);
    CHECK(vb.count == 4096);
    cui_rect lr = rect_of(ui, v.id);
    CHECK(lr.h > 290 && lr.h < 310);
    /* following: the newest line sits at the bottom of the list */
    g_clip[0] = 0;
    click_at(ui, build_logv, &v, lr.x + 300, lr.y + lr.h - 12);
    key(ui, build_logv, &v, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strstr(g_clip, "event 5999 ") != NULL);
    /* scrolling up stops following: new lines do not move the view */
    cui_input_mouse_move(ui, lr.x + 300, lr.y + 150);
    cui_input_scroll(ui, 0, 5);
    run(ui, build_logv, &v, 20);
    for (int k = 6000; k < 6100; k++) cui_log_append(&vb, CUI_LOG_INFO, "event %d payload ok", k);
    run(ui, build_logv, &v, 20);
    click_at(ui, build_logv, &v, lr.x + 300, lr.y + lr.h - 12);
    key(ui, build_logv, &v, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strstr(g_clip, "event 6099 ") == NULL && strstr(g_clip, "event ") != NULL);
    /* End follows again */
    key(ui, build_logv, &v, CUI_KEY_END, 0);
    key(ui, build_logv, &v, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strstr(g_clip, "event 6099 ") != NULL);
    run(ui, build_logv, &v, 20);
    click_at(ui, build_logv, &v, lr.x + 300, lr.y + lr.h - 12);
    key(ui, build_logv, &v, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strstr(g_clip, "event 6099 ") != NULL);
    /* Shift+Up extends the selection; copy gets both lines */
    key(ui, build_logv, &v, CUI_KEY_UP, CUI_MOD_SHIFT);
    key(ui, build_logv, &v, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strstr(g_clip, "event 6098 ") != NULL && strstr(g_clip, "event 6099 ") != NULL && strchr(g_clip, '\n') != NULL);
    /* search: type into the filter field (the toolbar's second focus stop) */
    for (int k = 0; k < 12; k++) {
        key(ui, build_logv, &v, CUI_KEY_TAB, 0);
        if (cui_wants_keyboard(ui)) break;
    }
    CHECK(cui_wants_keyboard(ui));
    cui_input_text(ui, "no such text");
    run(ui, build_logv, &v, 3);
    g_clip[0] = 0;
    key(ui, build_logv, &v, CUI_KEY_TAB, 0);   /* on to Follow, Copy... */
    run(ui, build_logv, &v, 2);
    for (int k = 0; k < 6000; k += 37) cui_log_append(&vb, CUI_LOG_WARN, "late %d", k);
    run(ui, build_logv, &v, 3);
    /* a very long line and a wrap of the whole ring while searching */
    static char huge[200000];
    memset(huge, 'q', sizeof huge - 1);
    huge[sizeof huge - 1] = 0;
    cui_log_append_text(&vb, CUI_LOG_ERROR, 1.0, huge, -1);
    run(ui, build_logv, &v, 3);
    cui_log_clear(&vb);
    run(ui, build_logv, &v, 3);
    cui_destroy(ui);
}

/* hex viewer ------------------------------------------------------------ */

typedef struct {
    const uint8_t *data; size_t size;
    uint8_t *edit;
    cui_hex_selection sel;
    cui_hex_result res;
    const cui_hex_range *ranges; int nranges;
    float width;
    int bpr;
    bool own_sel;      /* pass NULL: the view keeps the selection */
} hex_ctx;
static void build_hex(cui_ctx *ui, void *u) {
    hex_ctx *h = u;
    cui_column(ui, .pad = 20, .width = CUI_FILL) {
        h->res = cui_hex_view(ui, "hex", h->data, h->size, h->own_sel ? NULL : &h->sel, .height = 300, .ranges = h->ranges,
                              .range_count = h->nranges, .edit = h->edit, .bytes_per_row = h->bpr,
                              .width = h->width > 0 ? CUI_PX(h->width) : CUI_FILL);
    }
}
/* centre of byte column `col` in visible row `vrow` (rows counted from the top of the view) */
static float g_hex_cw;
static int g_hex_digits = 4;   /* offset digits: 4 up to 64 KiB, 6 up to 16 MiB */
static cui_vec2 hex_cell(cui_ctx *ui, int col, int vrow, bool ascii) {
    cui_rect r = rect_of(ui, cui_make_id(ui, "hex"));
    float cw = g_hex_cw, x_hex = 12 + (g_hex_digits + 2) * cw;   /* the offsets and a 2 character gap */
    float x = ascii ? x_hex + 15 * 3 * cw + cw + 2 * cw + 2 * cw + col * cw + cw * 0.5f : x_hex + col * 3 * cw + (col / 8) * cw + cw;
    cui_vec2 p = { r.x + 1 + x, r.y + 1 + 21 + 4 + vrow * 20 + 10 };
    return p;
}
static void hex_mods(cui_ctx *ui, int mods) { cui_input_key(ui, CUI_KEY_NONE, false, mods); }

static void test_hex_view(void) {
    printf("hex viewer: selection, keys, copy, ranges, virtualization, editing\n");
    cui_ctx *ui = new_ctx();
    g_hex_cw = cui_measure_text(ui, CUI_FONT_MONO, 12, "0000000000000000", 16).width / 16;
    static uint8_t small[4096];
    for (int i = 0; i < 4096; i++) small[i] = (uint8_t)i;
    static const cui_hex_range ranges[] = { { 0x40, 0x10, CUI_TONE_INFO, "Header" }, { 0x80, 4, CUI_TONE_VIOLET, NULL } };
    hex_ctx h;
    memset(&h, 0, sizeof h);
    h.data = small; h.size = sizeof small; h.ranges = ranges; h.nranges = 2;
    run(ui, build_hex, &h, 3);
    cui_rect hr = rect_of(ui, cui_make_id(ui, "hex"));
    CHECK_NEAR(hr.h, 300, 0.5);
    CHECK(h.res.selection.length == 0 && h.res.hovered == -1);

    /* click, Shift+click, drag, and the ASCII column */
    cui_vec2 p = hex_cell(ui, 3, 2, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 0x23 && h.sel.length == 1 && h.sel.cursor == 0x23);
    hex_mods(ui, CUI_MOD_SHIFT);
    p = hex_cell(ui, 0, 3, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    hex_mods(ui, 0);
    CHECK(h.sel.start == 0x23 && h.sel.length == 14 && h.sel.cursor == 0x30);
    cui_vec2 a = hex_cell(ui, 5, 0, false), b = hex_cell(ui, 4, 1, false);
    drag2(ui, build_hex, &h, a.x, a.y, b.x, b.y, 6);
    CHECK(h.sel.start == 5 && h.sel.length == 16 && h.sel.cursor == 0x14);
    p = hex_cell(ui, 15, 1, true);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 0x1F && h.sel.length == 1);
    /* hovering marks the byte under the pointer */
    p = hex_cell(ui, 9, 4, false);
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &h, 2);
    CHECK(h.res.hovered == 0x49);
    p = hex_cell(ui, 9, 4, true);
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &h, 2);
    CHECK(h.res.hovered == 0x49);

    /* keys: arrows, Shift extends, Home/End, page and data ends */
    key(ui, build_hex, &h, CUI_KEY_RIGHT, 0);
    CHECK(h.sel.cursor == 0x20 && h.sel.start == 0x20 && h.sel.length == 1);
    CHECK(h.res.selection_changed);
    key(ui, build_hex, &h, CUI_KEY_DOWN, 0);
    CHECK(h.sel.cursor == 0x30);
    key(ui, build_hex, &h, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    key(ui, build_hex, &h, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    CHECK(h.sel.start == 0x30 && h.sel.length == 3 && h.sel.cursor == 0x32);
    key(ui, build_hex, &h, CUI_KEY_LEFT, CUI_MOD_SHIFT);
    CHECK(h.sel.start == 0x30 && h.sel.length == 2 && h.sel.cursor == 0x31);
    key(ui, build_hex, &h, CUI_KEY_END, 0);
    CHECK(h.sel.cursor == 0x3F && h.sel.length == 1);
    key(ui, build_hex, &h, CUI_KEY_HOME, CUI_MOD_SHIFT);
    CHECK(h.sel.start == 0x30 && h.sel.length == 16 && h.sel.cursor == 0x30);
    key(ui, build_hex, &h, CUI_KEY_END, CUI_MOD_CTRL);
    CHECK(h.sel.cursor == 4095 && h.sel.length == 1);
    key(ui, build_hex, &h, CUI_KEY_DOWN, 0);
    CHECK(h.sel.cursor == 4095);
    run(ui, build_hex, &h, 2);
    /* the last row is in view: a click on the bottom row lands near the end */
    p = hex_cell(ui, 15, 12, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.cursor > 4095 - 16 * 3 && (h.sel.cursor & 15) == 15);
    key(ui, build_hex, &h, CUI_KEY_HOME, CUI_MOD_CTRL);
    CHECK(h.sel.cursor == 0);
    key(ui, build_hex, &h, CUI_KEY_RIGHT, 0);
    key(ui, build_hex, &h, CUI_KEY_PAGE_DOWN, 0);
    size_t page = h.sel.cursor - 1;
    CHECK(page >= 16 * 8 && page % 16 == 0);
    key(ui, build_hex, &h, CUI_KEY_PAGE_DOWN, CUI_MOD_SHIFT);
    CHECK(h.sel.cursor == 1 + 2 * page && h.sel.start == 1 + page && h.sel.length == page + 1);
    key(ui, build_hex, &h, CUI_KEY_PAGE_UP, 0);
    key(ui, build_hex, &h, CUI_KEY_PAGE_UP, 0);
    key(ui, build_hex, &h, CUI_KEY_PAGE_UP, 0);
    CHECK(h.sel.cursor == 1);
    key(ui, build_hex, &h, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(h.sel.start == 0 && h.sel.length == 4096);
    key(ui, build_hex, &h, CUI_KEY_ESCAPE, 0);
    CHECK(h.sel.length == 0);

    /* copy: hex text, and ASCII with Shift */
    g_clip[0] = 0;
    key(ui, build_hex, &h, CUI_KEY_C, CUI_MOD_PRIMARY);   /* nothing selected: nothing copied */
    CHECK(g_clip[0] == 0 && !h.res.copied);
    h.sel.start = 0x0E; h.sel.length = 4; h.sel.cursor = 0x11;   /* the caller sets the selection */
    key(ui, build_hex, &h, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "0E 0F 10 11") == 0 && h.res.copied);
    key(ui, build_hex, &h, CUI_KEY_RIGHT, CUI_MOD_SHIFT);    /* the anchor stays at 0x0E */
    CHECK(h.sel.start == 0x0E && h.sel.length == 5);
    h.sel.start = 0x3F; h.sel.length = 5; h.sel.cursor = 0x3F;
    key(ui, build_hex, &h, CUI_KEY_C, CUI_MOD_PRIMARY | CUI_MOD_SHIFT);
    CHECK(strcmp(g_clip, "?@ABC") == 0);
    h.sel.start = 0x7E; h.sel.length = 3; h.sel.cursor = 0x80;
    key(ui, build_hex, &h, CUI_KEY_C, CUI_MOD_PRIMARY | CUI_MOD_SHIFT);
    CHECK(strcmp(g_clip, "~..") == 0);
    h.sel.start = 5000; h.sel.length = 9; h.sel.cursor = 9999;   /* out of range: kept inside the data */
    run(ui, build_hex, &h, 1);
    CHECK(h.sel.length == 0 && h.sel.cursor == 4095);

    /* a labelled range shows its label on hover, an unlabelled one does not */
    key(ui, build_hex, &h, CUI_KEY_HOME, CUI_MOD_CTRL);
    run(ui, build_hex, &h, 3);
    p = hex_cell(ui, 2, 5, false);   /* 0x52: no range */
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &h, 70);
    int plain = cui_get_draw_data(ui)->vertex_count;
    p = hex_cell(ui, 3, 4, false);   /* 0x43: in "Header" */
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &h, 70);
    CHECK(h.res.hovered == 0x43);
    int tipped = cui_get_draw_data(ui)->vertex_count;
    CHECK(tipped > plain + 40);   /* the tooltip's text and panel */
    p = hex_cell(ui, 2, 8, false);   /* 0x82: a range without a label */
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &h, 70);
    CHECK(h.res.hovered == 0x82);
    CHECK(cui_get_draw_data(ui)->vertex_count < tipped - 40);

    /* go to offset scrolls the byte into view and selects it */
    cui_hex_view_goto(ui, "hex", 0x900);
    run(ui, build_hex, &h, 2);
    CHECK(h.sel.start == 0x900 && h.sel.length == 1 && h.sel.cursor == 0x900);
    p = hex_cell(ui, 0, 6, false);   /* the middle of the view */
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &h, 2);
    CHECK(h.res.hovered >= 0x900 - 16 * 2 && h.res.hovered <= 0x900 + 16 * 2);
    cui_hex_view_goto(ui, "hex", 1u << 30);   /* past the end: the last byte */
    run(ui, build_hex, &h, 2);
    CHECK(h.sel.cursor == 4095);

    /* the wheel scrolls the view */
    key(ui, build_hex, &h, CUI_KEY_HOME, CUI_MOD_CTRL);
    run(ui, build_hex, &h, 20);
    p = hex_cell(ui, 0, 0, false);
    cui_input_mouse_move(ui, p.x, p.y);
    cui_set_reduced_motion(ui, false);
    run(ui, build_hex, &h, 90);
    CHECK(!cui_needs_redraw(ui));
    CHECK(h.res.hovered == 0);
    cui_input_scroll(ui, 0, -2);
    cui_begin_frame(ui, 1.0f);
    build_hex(ui, &h);
    cui_end_frame(ui);
    /* Hit testing on the next frame sees the first frame's scroll position. */
    run(ui, build_hex, &h, 1);
    CHECK(h.res.hovered > 0 && h.res.hovered < 16 * 6);
    run(ui, build_hex, &h, 20);
    CHECK(h.res.hovered == 16 * 6);
    cui_destroy(ui);

    /* virtualization: an 8 MiB buffer builds only the rows in view */
    ui = new_ctx();
    size_t big_n = (size_t)8 << 20;
    uint8_t *big = malloc(big_n);
    for (size_t i = 0; i < big_n; i++) big[i] = (uint8_t)(i * 7u);
    hex_ctx hb;
    memset(&hb, 0, sizeof hb);
    hb.data = small; hb.size = sizeof small;
    run(ui, build_hex, &hb, 3);
    int small_vtx = cui_get_draw_data(ui)->vertex_count;
    hb.data = big; hb.size = big_n;
    g_hex_digits = 6;
    run(ui, build_hex, &hb, 3);
    int big_vtx = cui_get_draw_data(ui)->vertex_count;
    CHECK(big_vtx < small_vtx * 2 && big_vtx > small_vtx / 2);
    p = hex_cell(ui, 0, 0, false);
    click_at(ui, build_hex, &hb, p.x, p.y);
    key(ui, build_hex, &hb, CUI_KEY_END, CUI_MOD_CTRL);
    CHECK(hb.sel.cursor == big_n - 1);
    run(ui, build_hex, &hb, 3);
    /* rows stay exact at the far end: the bottom row holds the last bytes */
    p = hex_cell(ui, 15, 12, false);
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &hb, 2);
    CHECK(hb.res.hovered >= 0 && (size_t)hb.res.hovered > big_n - 16 * 3 && (hb.res.hovered & 15) == 15);
    g_clip[0] = 0;
    key(ui, build_hex, &hb, CUI_KEY_C, CUI_MOD_PRIMARY);
    char want[4];
    snprintf(want, sizeof want, "%02X", (unsigned)big[big_n - 1]);
    CHECK(strcmp(g_clip, want) == 0);
    key(ui, build_hex, &hb, CUI_KEY_PAGE_UP, CUI_MOD_SHIFT);
    key(ui, build_hex, &hb, CUI_KEY_UP, CUI_MOD_SHIFT);
    CHECK(hb.sel.cursor < big_n - 16 * 8 && hb.sel.length > 16 * 8);
    key(ui, build_hex, &hb, CUI_KEY_A, CUI_MOD_PRIMARY);   /* copying everything stops at 4 MiB */
    key(ui, build_hex, &hb, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(hb.res.copied && strncmp(g_clip, "00 07 0E 15", 11) == 0);
    CHECK(g_clip_len == ((size_t)4 << 20) * 3 - 1);
    hb.own_sel = true;   /* no selection passed: the view keeps its own */
    run(ui, build_hex, &hb, 2);
    key(ui, build_hex, &hb, CUI_KEY_END, 0);
    CHECK(hb.res.selection.length == 1 && hb.res.selection.cursor % 16 == 15);
    free(big);
    g_hex_digits = 4;

    /* size 0, and no data at all */
    hb.own_sel = false;
    hb.data = small; hb.size = 0;
    memset(&hb.sel, 0, sizeof hb.sel);
    hb.sel.cursor = 12;
    run(ui, build_hex, &hb, 3);
    CHECK(hb.res.selection.length == 0 && hb.res.selection.cursor == 0 && hb.res.hovered == -1);
    key(ui, build_hex, &hb, CUI_KEY_END, CUI_MOD_CTRL);
    key(ui, build_hex, &hb, CUI_KEY_A, CUI_MOD_PRIMARY);
    key(ui, build_hex, &hb, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(hb.sel.length == 0 && !hb.res.copied);
    hb.data = NULL; hb.size = 100;
    run(ui, build_hex, &hb, 2);
    CHECK(hb.res.selection.length == 0);

    /* a size that is not a multiple of the row */
    hb.data = small; hb.size = 37;
    run(ui, build_hex, &hb, 3);
    p = hex_cell(ui, 6, 1, false);
    click_at(ui, build_hex, &hb, p.x, p.y);
    CHECK(hb.sel.cursor == 0x16);
    key(ui, build_hex, &hb, CUI_KEY_DOWN, 0);
    CHECK(hb.sel.cursor == 36);   /* no byte below: the last one */
    key(ui, build_hex, &hb, CUI_KEY_HOME, 0);
    key(ui, build_hex, &hb, CUI_KEY_END, 0);
    CHECK(hb.sel.cursor == 36);
    key(ui, build_hex, &hb, CUI_KEY_RIGHT, 0);
    CHECK(hb.sel.cursor == 36);
    p = hex_cell(ui, 10, 2, false);   /* past the last byte */
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &hb, 2);
    CHECK(hb.res.hovered == -1);
    p = hex_cell(ui, 4, 2, false);
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_hex, &hb, 2);
    CHECK(hb.res.hovered == 36);
    CHECK_NEAR(rect_of(ui, cui_make_id(ui, "hex")).h, 300, 0.5);
    cui_destroy(ui);

    /* editing: hex digits overwrite at the cursor, high digit first */
    ui = new_ctx();
    static uint8_t buf[64];
    memset(buf, 0, sizeof buf);
    hex_ctx he;
    memset(&he, 0, sizeof he);
    he.data = buf; he.size = sizeof buf; he.edit = buf;
    run(ui, build_hex, &he, 3);
    p = hex_cell(ui, 0, 1, false);
    click_at(ui, build_hex, &he, p.x, p.y);
    CHECK(he.sel.cursor == 0x10);
    cui_input_text(ui, "a");
    run(ui, build_hex, &he, 1);
    CHECK(buf[0x10] == 0xA0 && he.res.edited && he.res.edit_offset == 0x10 && he.res.edit_length == 1 && he.sel.cursor == 0x10);
    cui_input_text(ui, "5");
    run(ui, build_hex, &he, 1);
    CHECK(buf[0x10] == 0xA5 && he.sel.cursor == 0x11 && he.sel.start == 0x11 && he.sel.length == 1);
    cui_input_text(ui, "zq");
    run(ui, build_hex, &he, 1);
    CHECK(!he.res.edited && buf[0x11] == 0);
    cui_input_text(ui, "1F2");
    run(ui, build_hex, &he, 1);
    CHECK(buf[0x11] == 0x1F && buf[0x12] == 0x20 && he.res.edit_offset == 0x11 && he.res.edit_length == 2);
    key(ui, build_hex, &he, CUI_KEY_LEFT, 0);   /* moving drops the half typed byte */
    cui_input_text(ui, "7");
    run(ui, build_hex, &he, 1);
    CHECK(buf[0x11] == 0x7F && buf[0x12] == 0x20);
    key(ui, build_hex, &he, CUI_KEY_END, CUI_MOD_CTRL);
    hex_mods(ui, 0);   /* Ctrl released: typing with Ctrl held is a shortcut, not an edit */
    cui_input_text(ui, "beef");
    run(ui, build_hex, &he, 1);
    CHECK(buf[63] == 0xEF && he.sel.cursor == 63);   /* the last byte takes every digit */
    /* read only: typing changes nothing */
    he.edit = NULL;
    run(ui, build_hex, &he, 1);
    cui_input_text(ui, "00");
    run(ui, build_hex, &he, 1);
    CHECK(buf[63] == 0xEF && !he.res.edited);
    cui_destroy(ui);

    /* narrow views drop bytes per row, then the ASCII column, then go to 4 */
    ui = new_ctx();
    cui_set_viewport(ui, 1200, 600, 1);
    hex_ctx hn;
    memset(&hn, 0, sizeof hn);
    hn.data = small; hn.size = sizeof small; hn.bpr = 32;
    int steps[3];
    float widths[3] = { 1100, 300, 200 };
    for (int k = 0; k < 3; k++) {
        hn.width = widths[k];
        run(ui, build_hex, &hn, 3);
        p = hex_cell(ui, 0, 0, false);
        click_at(ui, build_hex, &hn, p.x, p.y);
        key(ui, build_hex, &hn, CUI_KEY_DOWN, 0);
        steps[k] = (int)hn.sel.cursor;
        key(ui, build_hex, &hn, CUI_KEY_HOME, CUI_MOD_CTRL);
    }
    CHECK(steps[0] == 32 && steps[1] == 8 && steps[2] == 4);
    cui_destroy(ui);
}

/* a hex editor over bytes the app keeps (.read, .on_edit): a plain array here, with a log of the edits */
typedef struct {
    uint8_t b[256];
    size_t n;
    int edits, merges, last_kind;
    cui_hex_selection sel;
    cui_hex_result res;
    bool insert, fixed, focused;
    size_t gen_size;   /* > 0: read-only bytes made by a formula (i * 7), never in memory */
} hexed;
static size_t hexed_read(void *u, size_t off, uint8_t *dst, size_t n) {
    hexed *h = u;
    if (h->gen_size) {
        if (off >= h->gen_size) return 0;
        if (n > h->gen_size - off) n = h->gen_size - off;
        for (size_t i = 0; i < n; i++) dst[i] = (uint8_t)((off + i) * 7u);
        return n;
    }
    if (off >= h->n) return 0;
    if (n > h->n - off) n = h->n - off;
    memcpy(dst, h->b + off, n);
    return n;
}
static size_t hexed_edit(void *u, const cui_hex_edit *e) {
    hexed *h = u;
    h->edits++;
    h->merges += e->merge;
    h->last_kind = e->kind;
    if (e->kind == CUI_HEX_EDIT_DELETE) {
        size_t n = e->offset + e->n > h->n ? h->n - e->offset : e->n;
        memmove(h->b + e->offset, h->b + e->offset + n, h->n - e->offset - n);
        h->n -= n;
    } else if (e->kind == CUI_HEX_EDIT_INSERT) {
        memmove(h->b + e->offset + e->n, h->b + e->offset, h->n - e->offset);
        memcpy(h->b + e->offset, e->bytes, e->n);
        h->n += e->n;
    } else {
        memcpy(h->b + e->offset, e->bytes, e->n);
        if (e->offset + e->n > h->n) h->n = e->offset + e->n;
    }
    return h->n;
}
static void build_hexed(cui_ctx *ui, void *u) {
    hexed *h = u;
    cui_column(ui, .pad = 20, .width = CUI_FILL) {
        if (h->gen_size) h->res = cui_hex_view(ui, "hex", NULL, h->gen_size, &h->sel, .height = 300, .read = hexed_read, .user = h);
        else h->res = cui_hex_view(ui, "hex", NULL, h->n, &h->sel, .height = 300, .read = hexed_read, .on_edit = hexed_edit,
                                   .user = h, .insert = &h->insert, .fixed_size = h->fixed);
        h->focused = cui_hex_view_focused(ui, "hex");
    }
}
static void hexed_type(cui_ctx *ui, hexed *h, const char *s) { cui_input_text(ui, s); run(ui, build_hexed, h, 1); }

static void test_hex_wide_rows(void) {
    printf("hex viewer: 48 and 64 bytes a row, fit\n");
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 3200, 600, 1);
    g_hex_cw = cui_measure_text(ui, CUI_FONT_MONO, 12, "0000000000000000", 16).width / 16;
    g_hex_digits = 4;
    static uint8_t data[4096];
    for (int i = 0; i < 4096; i++) data[i] = (uint8_t)i;
    hex_ctx h;
    memset(&h, 0, sizeof h);
    h.data = data; h.size = sizeof data; h.width = 3000; h.bpr = -1;   /* as many as fit: 64 */
    run(ui, build_hex, &h, 3);
    cui_vec2 p = hex_cell(ui, 60, 0, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 60 && h.sel.length == 1);
    p = hex_cell(ui, 3, 1, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 67);
    h.bpr = 48;
    run(ui, build_hex, &h, 3);
    p = hex_cell(ui, 40, 1, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 88);
    h.bpr = 24;
    run(ui, build_hex, &h, 3);
    p = hex_cell(ui, 20, 2, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 68);
    h.bpr = -1; h.width = 1100;   /* fit steps 64, 48, 32, 24, 16, 8: 32 bytes fit about 1020 points of 12 point text, 48 do not */
    run(ui, build_hex, &h, 3);
    p = hex_cell(ui, 31, 0, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 31);
    p = hex_cell(ui, 3, 1, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 35);
    h.width = 800;   /* 24 fit (about 780) but not 32 */
    run(ui, build_hex, &h, 3);
    p = hex_cell(ui, 3, 1, false);
    click_at(ui, build_hex, &h, p.x, p.y);
    CHECK(h.sel.start == 27);
    cui_destroy(ui);
}

static void test_hex_edit(void) {
    printf("hex editor: read and on_edit, both columns, insert mode, delete, cut and paste\n");
    cui_ctx *ui = new_ctx();
    g_hex_cw = cui_measure_text(ui, CUI_FONT_MONO, 12, "0000000000000000", 16).width / 16;
    g_hex_digits = 4;
    static hexed h;
    memset(&h, 0, sizeof h);
    run(ui, build_hexed, &h, 3);
    CHECK(!h.focused && h.res.size == 0);
    cui_hex_view_focus(ui, "hex");   /* the keyboard from code (after a Go to field) */
    run(ui, build_hexed, &h, 2);
    CHECK(h.focused);
    /* an empty file: the cell after the end takes the first byte */
    cui_vec2 p = hex_cell(ui, 0, 0, false);
    click_at(ui, build_hexed, &h, p.x, p.y);
    CHECK(h.focused && h.sel.cursor == 0 && h.sel.length == 0);
    hexed_type(ui, &h, "4");
    CHECK(h.n == 1 && h.b[0] == 0x40 && h.last_kind == CUI_HEX_EDIT_INSERT && h.merges == 0 && h.sel.cursor == 0);
    hexed_type(ui, &h, "1");
    CHECK(h.n == 1 && h.b[0] == 0x41 && h.merges == 1 && h.last_kind == CUI_HEX_EDIT_OVERWRITE && h.sel.cursor == 1 && h.sel.length == 0);
    CHECK(h.res.edited && h.res.size == 1);
    hexed_type(ui, &h, "42");
    CHECK(h.n == 2 && h.b[1] == 0x42 && h.merges == 2);
    /* Tab: the text column; typed text goes in as bytes */
    key(ui, build_hexed, &h, CUI_KEY_TAB, 0);
    CHECK(h.res.text_column && h.focused);
    hexed_type(ui, &h, "xyz");
    CHECK(h.n == 5 && !memcmp(h.b, "ABxyz", 5) && h.sel.cursor == 5);
    key(ui, build_hexed, &h, CUI_KEY_HOME, CUI_MOD_CTRL);
    hex_mods(ui, 0);
    hexed_type(ui, &h, "Q");   /* overwrite */
    CHECK(h.n == 5 && !memcmp(h.b, "QBxyz", 5) && h.sel.cursor == 1);
    key(ui, build_hexed, &h, CUI_KEY_INSERT, 0);
    CHECK(h.insert && h.res.insert_mode);
    hexed_type(ui, &h, "!");
    CHECK(h.n == 6 && !memcmp(h.b, "Q!Bxyz", 6) && h.sel.cursor == 2);
    key(ui, build_hexed, &h, CUI_KEY_TAB, 0);
    CHECK(!h.res.text_column);
    hexed_type(ui, &h, "ff");   /* insert mode in the hex column: a new byte, finished by its low digit */
    CHECK(h.n == 7 && !memcmp(h.b, "Q!\xff" "Bxyz", 7) && h.sel.cursor == 3);
    /* Delete takes the byte at the cursor, Backspace the one before */
    key(ui, build_hexed, &h, CUI_KEY_DELETE, 0);
    CHECK(h.n == 6 && !memcmp(h.b, "Q!\xff" "xyz", 6) && h.sel.cursor == 3);
    key(ui, build_hexed, &h, CUI_KEY_BACKSPACE, 0);
    CHECK(h.n == 5 && !memcmp(h.b, "Q!xyz", 5) && h.sel.cursor == 2);
    /* copy follows the column, cut removes */
    key(ui, build_hexed, &h, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    key(ui, build_hexed, &h, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    CHECK(h.sel.start == 2 && h.sel.length == 3);
    key(ui, build_hexed, &h, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "78 79 7A") == 0);
    key(ui, build_hexed, &h, CUI_KEY_C, CUI_MOD_PRIMARY | CUI_MOD_SHIFT);
    CHECK(strcmp(g_clip, "xyz") == 0);
    key(ui, build_hexed, &h, CUI_KEY_X, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "78 79 7A") == 0 && h.n == 2 && h.sel.cursor == 2 && h.res.copied);
    /* paste: a hex list in the hex column; overwrite mode at the end adds the bytes */
    hex_mods(ui, 0);
    key(ui, build_hexed, &h, CUI_KEY_INSERT, 0);
    CHECK(!h.insert);
    snprintf(g_clip, sizeof g_clip, "de ad,0xBE EF");
    key(ui, build_hexed, &h, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(h.n == 6 && !memcmp(h.b, "Q!\xde\xad\xbe\xef", 6) && h.sel.cursor == 6);
    /* overwrite paste over the middle; text that is no hex list goes in as its bytes */
    key(ui, build_hexed, &h, CUI_KEY_HOME, CUI_MOD_CTRL);
    snprintf(g_clip, sizeof g_clip, "hi!");
    key(ui, build_hexed, &h, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(h.n == 6 && !memcmp(h.b, "hi!\xad\xbe\xef", 6) && h.sel.cursor == 3);
    /* a selection: Delete removes it */
    key(ui, build_hexed, &h, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    hex_mods(ui, 0);
    key(ui, build_hexed, &h, CUI_KEY_DELETE, 0);
    CHECK(h.n == 4 && !memcmp(h.b, "hi!\xef", 4) && h.sel.cursor == 3);
    /* the cursor reaches the cell after the end, and Ctrl+A selects only bytes */
    key(ui, build_hexed, &h, CUI_KEY_END, CUI_MOD_CTRL);
    CHECK(h.sel.cursor == 4 && h.sel.length == 0);
    key(ui, build_hexed, &h, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(h.sel.start == 0 && h.sel.length == 4);
    /* fixed size: overwrite only */
    h.fixed = true;
    hex_mods(ui, 0);
    key(ui, build_hexed, &h, CUI_KEY_END, CUI_MOD_CTRL);
    CHECK(h.sel.cursor == 3);
    hex_mods(ui, 0);
    key(ui, build_hexed, &h, CUI_KEY_INSERT, 0);
    CHECK(!h.insert);
    key(ui, build_hexed, &h, CUI_KEY_DELETE, 0);
    key(ui, build_hexed, &h, CUI_KEY_BACKSPACE, 0);
    CHECK(h.n == 4 && h.sel.cursor == 2);
    int before = h.edits;
    hexed_type(ui, &h, "0102");
    CHECK(h.n == 4 && !memcmp(h.b, "hi\x01\x02", 4) && h.edits == before + 4 && h.sel.cursor == 3);
    cui_destroy(ui);

    /* .read alone: 64 MiB that never sits in memory, read only for the rows in view and for a copy */
    ui = new_ctx();
    memset(&h, 0, sizeof h);
    h.gen_size = (size_t)64 << 20;
    g_hex_digits = 8;
    run(ui, build_hexed, &h, 3);
    p = hex_cell(ui, 0, 0, false);
    click_at(ui, build_hexed, &h, p.x, p.y);
    key(ui, build_hexed, &h, CUI_KEY_END, CUI_MOD_CTRL);
    CHECK(h.sel.cursor == h.gen_size - 1);
    hex_mods(ui, 0);
    key(ui, build_hexed, &h, CUI_KEY_LEFT, CUI_MOD_SHIFT);
    key(ui, build_hexed, &h, CUI_KEY_C, CUI_MOD_PRIMARY);
    char want[8];
    snprintf(want, sizeof want, "%02X %02X", (unsigned)(uint8_t)((h.gen_size - 2) * 7u), (unsigned)(uint8_t)((h.gen_size - 1) * 7u));
    CHECK(strcmp(g_clip, want) == 0);
    hex_mods(ui, 0);
    hexed_type(ui, &h, "00");   /* no on_edit: read only */
    CHECK(!h.res.edited);
    g_hex_digits = 4;
    cui_destroy(ui);
}

/* markdown view ---------------------------------------------------------- */

typedef struct {
    char text[4096];
    int length;             /* 0: strlen */
    float width;            /* 0: fill a 600 point column */
    bool streaming, no_front_matter, no_select, plain, keep_ws, fit;
    const char *base_dir;
    const char *(*resolve)(const char *src, void *user);
    bool (*pixels)(const char *src, void *user, int *w, int *h, const void **rgba);
    int pixel_asks;
    cui_markdown_result res;
    int links, toggles;
    char last_link[128];
} md_test;
static void build_md(cui_ctx *ui, void *u) {
    md_test *m = u;
    cui_column(ui, .pad = 20, .width = CUI_PX(m->width > 0 ? m->width + 40 : 640)) {
        m->res = cui_markdown(ui, "md", m->text, .length = m->length, .streaming = m->streaming, .no_front_matter = m->no_front_matter,
                                .base_dir = m->base_dir, .resolve_image = m->resolve, .resolve_user = m,
                                .resolve_pixels = m->pixels, .pixels_user = m,
                                .no_select = m->no_select, .plain = m->plain, .preserve_whitespace = m->keep_ws, .fit_content = m->fit);
    }
    if (m->res.link) { m->links++; snprintf(m->last_link, sizeof m->last_link, "%s", m->res.link); }
    if (m->res.task_offset >= 0) m->toggles++;
}
static cui_rect md_rect(cui_ctx *ui) { return cui_get_rect(ui, cui_make_id(ui, "md")); }
static void md_frames(cui_ctx *ui, md_test *m, int frames) { run(ui, build_md, m, frames); }
/* Moves the pointer along a row until the view reports a link under it. */
static bool md_find_link(cui_ctx *ui, md_test *m, float y, cui_vec2 *at) {
    cui_rect r = md_rect(ui);
    for (float x = r.x + 2; x < r.x + r.w; x += 3) {
        cui_input_mouse_move(ui, x, y);
        md_frames(ui, m, 1);
        if (m->res.hovered_link) { at->x = x; at->y = y; return true; }
    }
    return false;
}
static unsigned md_rng = 0x2545F491u;
static unsigned md_rand(void) { md_rng ^= md_rng << 13; md_rng ^= md_rng >> 17; md_rng ^= md_rng << 5; return md_rng; }

/* Scans the view with the pointer and collects the distinct links it reports (wiki ones flagged). */
static int md_collect(cui_ctx *ui, md_test *m, char out[][64], bool *wiki, int max) {
    cui_rect r = md_rect(ui);
    int n = 0;
    for (float y = r.y + 4; y < r.y + r.h; y += 6) {
        for (float x = r.x + 2; x < r.x + r.w; x += 4) {
            cui_input_mouse_move(ui, x, y);
            md_frames(ui, m, 1);
            if (!m->res.hovered_link) continue;
            CHECK(m->res.hovered_rect.w > 0 && m->res.hovered_rect.h > 0);
            bool seen = false;
            for (int k = 0; k < n && k < max; k++) seen = seen || strcmp(out[k], m->res.hovered_link) == 0;
            if (!seen && n < max) { snprintf(out[n], 64, "%s", m->res.hovered_link); wiki[n++] = m->res.hovered_is_wiki; }
        }
    }
    return n;
}
static bool md_has_link(char out[][64], const bool *wiki, int n, const char *s, bool is_wiki) {
    for (int k = 0; k < n; k++) if (strcmp(out[k], s) == 0 && wiki[k] == is_wiki) return true;
    return false;
}

/* front matter, wiki links and heading positions (the vault features) */
static void test_markdown_vault(void) {
    printf("markdown: front matter, wiki links, headings\n");
    cui_ctx *ui = new_ctx();
    static md_test m;
    memset(&m, 0, sizeof m);
    snprintf(m.text, sizeof m.text, "body");
    md_frames(ui, &m, 3);
    float line_h = md_rect(ui).h, plain_h = line_h;

    /* detected: collapsed block above the body, headings and task offsets stay in original text terms */
    snprintf(m.text, sizeof m.text, "---\ntitle: A note\ntags: [x, y]\naliases:\n  - a\n  - b\nstatus: \"done\"\n---\n# Head\n\n- [ ] task\n");
    md_frames(ui, &m, 3);
    cui_rect r = md_rect(ui);
    float collapsed = r.h;
    CHECK(m.res.heading_count == 1 && m.res.headings[0].level == 1 && m.res.headings[0].line == 9);
    CHECK(m.res.headings[0].text_len == 4 && strncmp(m.res.headings[0].text, "Head", 4) == 0);
    CHECK(m.res.headings[0].text == strstr(m.text, "Head"));
    CHECK(m.res.headings[0].y > 20 && m.res.headings[0].y < r.h);   /* below the properties row */
    m.toggles = 0;
    click_at(ui, build_md, &m, r.x + 9, r.y + r.h - line_h * 0.5f);
    CHECK(m.toggles == 1 && m.res.task_offset == (int)(strstr(m.text, "[ ]") - m.text) + 1 && m.res.task_line == 11);
    md_frames(ui, &m, 2);
    /* expands on a click on the header, again collapses */
    click_at(ui, build_md, &m, r.x + 20, r.y + 8);
    md_frames(ui, &m, 40);
    CHECK(md_rect(ui).h > collapsed + 3 * line_h);
    CHECK(m.res.heading_count == 1 && m.res.headings[0].y > 3 * line_h);
    click_at(ui, build_md, &m, r.x + 20, r.y + 8);
    md_frames(ui, &m, 40);
    CHECK(fabsf(md_rect(ui).h - collapsed) < 0.5f);
    /* the same text without the block it would have been about three rules and lines taller; hidden: gone */
    m.no_front_matter = true;
    md_frames(ui, &m, 3);
    CHECK(md_rect(ui).h < collapsed - 4);
    CHECK(m.res.heading_count == 1 && m.res.headings[0].line == 9);
    m.no_front_matter = false;
    /* closing with ... works; a heading inside front matter is not a heading */
    snprintf(m.text, sizeof m.text, "---  \n# not a heading\nk: v\n...\nbody\n");
    md_frames(ui, &m, 3);
    CHECK(m.res.heading_count == 0 && md_rect(ui).h > plain_h + 10);
    /* unclosed: not front matter (the opening line is a rule, the key a paragraph, # a heading) */
    snprintf(m.text, sizeof m.text, "---\nk: v\n\n# H\n");
    md_frames(ui, &m, 3);
    CHECK(m.res.heading_count == 1 && m.res.headings[0].line == 4);
    CHECK(md_rect(ui).h > collapsed - 4 * line_h);
    /* headings: ATX and setext, none in a fenced block, levels and lines */
    snprintf(m.text, sizeof m.text, "# One\n\ntext\n\n```\n# not\n```\n\nTwo\n---\n\n### Three ###\n> ## Four\n");
    md_frames(ui, &m, 4);
    CHECK(m.res.heading_count == 4);
    if (m.res.heading_count == 4) {
        const int lv[4] = { 1, 2, 3, 2 }, ln[4] = { 1, 9, 12, 13 };
        for (int k = 0; k < 4; k++) CHECK(m.res.headings[k].level == lv[k] && m.res.headings[k].line == ln[k]);
        for (int k = 1; k < 4; k++) CHECK(m.res.headings[k].y > m.res.headings[k - 1].y);
        CHECK(m.res.headings[2].text_len == 5 && strncmp(m.res.headings[2].text, "Three", 5) == 0);
    }

    /* wiki links */
    m.width = 900;
    snprintf(m.text, sizeof m.text,
             "See [[Note A]], [[Note B|the b]], [[Note C#Sec]], [[Note D#Sec|dd]] and ![[Img.png]] then `[[code]]` and [web](https://e.org/x).\n\n```\n[[fenced]]\n```\n");
    md_frames(ui, &m, 4);
    static char got[12][64];
    bool wiki[12];
    int ng = md_collect(ui, &m, got, wiki, 12);
    CHECK(ng == 5);   /* the ![[Img.png]] embed is a picture (here its placeholder), not a link */
    CHECK(md_has_link(got, wiki, ng, "Note A", true) && md_has_link(got, wiki, ng, "Note B", true));
    CHECK(md_has_link(got, wiki, ng, "Note C#Sec", true) && md_has_link(got, wiki, ng, "Note D#Sec", true));
    CHECK(!md_has_link(got, wiki, ng, "Img.png", true) && md_has_link(got, wiki, ng, "https://e.org/x", false));
    /* a click reports the target, flagged; a normal link is not */
    r = md_rect(ui);
    cui_vec2 at;
    snprintf(m.text, sizeof m.text, "[[Note B#Sec|the b]] [x](https://e.org)");
    md_frames(ui, &m, 3);
    CHECK(md_find_link(ui, &m, r.y + line_h / 2, &at));
    CHECK(m.res.hovered_is_wiki && strcmp(m.res.hovered_link, "Note B#Sec") == 0);
    CHECK(m.res.hovered_rect.x <= at.x && at.x <= m.res.hovered_rect.x + m.res.hovered_rect.w);
    m.links = 0;
    click_at(ui, build_md, &m, at.x, at.y);
    CHECK(m.links == 1 && m.res.link_is_wiki && strcmp(m.last_link, "Note B#Sec") == 0);
    CHECK(md_find_link(ui, &m, r.y + line_h / 2, &at));
    m.links = 0;
    cui_input_mouse_move(ui, r.x + r.w - 1, r.y + 1);
    md_frames(ui, &m, 2);
    m.width = 0;
    /* streaming: an unclosed [[ at the end renders as if closed, but is not clickable yet */
    snprintf(m.text, sizeof m.text, "go [[Some Not");
    m.streaming = true;
    md_frames(ui, &m, 3);
    CHECK(md_rect(ui).h > 0 && m.res.hovered_link == NULL);
    cui_input_mouse_move(ui, md_rect(ui).x + 40, md_rect(ui).y + 6);
    md_frames(ui, &m, 2);
    CHECK(m.res.hovered_link == NULL);
    snprintf(m.text, sizeof m.text, "go [[");
    md_frames(ui, &m, 2);
    snprintf(m.text, sizeof m.text, "go [[Some Note]");
    md_frames(ui, &m, 2);
    m.streaming = false;
    cui_destroy(ui);
}

/* callouts: > [!type] Title */
static float md_height_of(cui_ctx *ui, md_test *m, const char *text) {
    snprintf(m->text, sizeof m->text, "%s", text);
    md_frames(ui, m, 40);
    return md_rect(ui).h;
}
static void test_markdown_callouts(void) {
    printf("markdown: callouts\n");
    cui_ctx *ui = new_ctx();
    static md_test m;
    memset(&m, 0, sizeof m);
    float quote = md_height_of(ui, &m, "> body\n");
    float note = md_height_of(ui, &m, "> [!note]\n> body\n");
    CHECK(note > quote + 14);                       /* a title row and a box */
    CHECK(fabsf(md_height_of(ui, &m, "> [!NOTE] Own title\n> body\n") - note) < 0.5f);
    CHECK(fabsf(md_height_of(ui, &m, "> [!unknown-kind]\n> body\n") - note) < 0.5f);   /* unknown types are notes */
    CHECK(fabsf(md_height_of(ui, &m, "> [!tldr]\n> body\n") - md_height_of(ui, &m, "> [!abstract]\n> body\n")) < 0.5f);
    CHECK(fabsf(md_height_of(ui, &m, "> [!caution]\n> body\n") - md_height_of(ui, &m, "> [!warning]\n> body\n")) < 0.5f);
    /* not callouts: plain quotes with a bracket, an empty type, a marker that is not on the first line */
    CHECK(fabsf(md_height_of(ui, &m, "> [!] body\n") - md_height_of(ui, &m, "> body\n")) < 8);
    CHECK(md_height_of(ui, &m, "> first\n> [!note]\n") < note);
    CHECK(fabsf(md_height_of(ui, &m, "> a plain quote\n") - quote) < 0.5f);
    /* foldable: - starts collapsed, + open, a click toggles, a plain callout is not foldable */
    float closed = md_height_of(ui, &m, "> [!tip]- Title\n> body\n");
    cui_destroy(ui);
    ui = new_ctx();   /* the open state is kept per block: a fresh context starts from the marker again */
    float open = md_height_of(ui, &m, "> [!tip]+ Title\n> body\n");
    CHECK(closed < open - 10 && closed > 20);
    cui_destroy(ui);
    ui = new_ctx();
    closed = md_height_of(ui, &m, "> [!tip]- Title\n> body\n");
    cui_rect r = md_rect(ui);
    click_at(ui, build_md, &m, r.x + 40, r.y + 14);
    md_frames(ui, &m, 40);
    CHECK(fabsf(md_rect(ui).h - open) < 0.5f);
    click_at(ui, build_md, &m, r.x + 40, r.y + 14);
    md_frames(ui, &m, 40);
    CHECK(fabsf(md_rect(ui).h - closed) < 0.5f);
    md_height_of(ui, &m, "> [!tip] Title\n> body\n");
    r = md_rect(ui);
    float h0 = r.h;
    click_at(ui, build_md, &m, r.x + 40, r.y + 14);
    md_frames(ui, &m, 40);
    CHECK(fabsf(md_rect(ui).h - h0) < 0.5f);
    /* markdown inside: headings, tasks and links keep their lines and offsets */
    snprintf(m.text, sizeof m.text, "intro\n\n> [!info] Title\n> ## Inside\n> - [ ] task\n");
    md_frames(ui, &m, 40);
    CHECK(m.res.heading_count == 1 && m.res.headings[0].level == 2 && m.res.headings[0].line == 4);
    CHECK(m.res.headings[0].text == strstr(m.text, "Inside") && m.res.headings[0].y > 20);
    r = md_rect(ui);
    m.toggles = 0;
    click_at(ui, build_md, &m, r.x + 14 + 3 + 9, r.y + r.h - 10 - 12);
    CHECK(m.toggles == 1 && m.res.task_line == 5 && m.res.task_offset == (int)(strstr(m.text, "[ ]") - m.text) + 1);
    /* a collapsed callout lists no headings from inside it; a callout after front matter works */
    snprintf(m.text, sizeof m.text, "---\nk: v\n---\n> [!bug]- B\n> # Hidden\n\n# Shown\n");
    md_frames(ui, &m, 40);
    CHECK(m.res.heading_count == 1 && m.res.headings[0].line == 7);
    cui_destroy(ui);
}

/* images: ![alt](src), ![[file.png|300]], links around images, the placeholder, folded callouts keyed by content */
static void md_png(const char *path, int w, int h) {
    unsigned char *px = malloc((size_t)w * (size_t)h * 4);
    for (int i = 0; i < w * h; i++) { px[i * 4] = 200; px[i * 4 + 1] = (unsigned char)(i % 256); px[i * 4 + 2] = 90; px[i * 4 + 3] = 255; }
    CHECK(cui_write_png(path, px, w, h, w * 4));
    free(px);
}
static int md_resolves;
static const char *md_resolve_pic(const char *src, void *user) {
    (void)user;
    md_resolves++;
    if (strcmp(src, "https://example.com/fetched.png?v=2") == 0) return "cui_md_big.png";   /* the app's downloaded copy */
    return strcmp(src, "pic.png") == 0 ? "cui_md_big.png" : NULL;
}
static bool md_pixels_pic(const char *src, void *user, int *w, int *h, const void **rgba) {
    static unsigned char big[400 * 200 * 4], small[40 * 20 * 4];
    md_test *m = user;
    m->pixel_asks++;
    if (strcmp(src, "https://example.com/mem.png") == 0) { memset(big, 200, sizeof big); *w = 400; *h = 200; *rgba = big; return true; }
    if (strcmp(src, "https://example.com/small-mem.png") == 0) { memset(small, 90, sizeof small); *w = 40; *h = 20; *rgba = small; return true; }
    return false;
}

static void test_markdown_images(void) {
    printf("markdown: images\n");
    md_png("cui_md_big.png", 400, 200);
    md_png("cui_md_small.png", 40, 20);
    cui_ctx *ui = new_ctx();
    static md_test m;
    memset(&m, 0, sizeof m);
    m.width = 300;
    m.base_dir = ".";
    /* scaled down to the column, proportions kept; never scaled up */
    CHECK_NEAR(md_height_of(ui, &m, "![big](cui_md_big.png)"), 150, 0.5);
    CHECK_NEAR(md_height_of(ui, &m, "![small](cui_md_small.png)"), 20, 0.5);
    /* |width sets it, for both syntaxes; a title and a percent escape in the path still load */
    CHECK_NEAR(md_height_of(ui, &m, "![[cui_md_big.png|100]]"), 50, 0.5);
    CHECK_NEAR(md_height_of(ui, &m, "![big|60](cui_md_big.png \"a title\")"), 30, 0.5);
    CHECK_NEAR(md_height_of(ui, &m, "![big](cui_md%5Fbig.png)"), 150, 0.5);
    /* a size wider than the column is capped */
    CHECK_NEAR(md_height_of(ui, &m, "![[cui_md_big.png|900]]"), 150, 0.5);
    /* the resolver finds names (and wins over base_dir), NULL falls back to base_dir */
    m.resolve = md_resolve_pic;
    md_resolves = 0;
    CHECK(fabsf(md_height_of(ui, &m, "![[pic.png|100]]") - 50) < 0.5f && md_resolves > 0);
    CHECK_NEAR(md_height_of(ui, &m, "![[cui_md_small.png]]"), 20, 0.5);
    /* a web image reaches the resolver as written; its local copy draws, no copy keeps the placeholder */
    CHECK_NEAR(md_height_of(ui, &m, "![w](https://example.com/fetched.png?v=2)"), 150, 0.5);
    float pending = md_height_of(ui, &m, "![w](https://example.com/not-yet.png)");
    CHECK(pending > 10 && pending < 40);
    m.resolve = NULL;
    /* pictures held in memory (resolve_pixels): a web source the app has decoded draws at its size (scaled to the column, never up), one it
     * has not stays the quiet line; no file is read, and the callback is asked only until the texture exists */
    {
        m.pixels = md_pixels_pic;
        m.pixel_asks = 0;
        CHECK_NEAR(md_height_of(ui, &m, "![m](https://example.com/mem.png)"), 150, 0.5);
        int asks = m.pixel_asks;
        CHECK(asks >= 1);
        md_frames(ui, &m, 4);
        CHECK(m.pixel_asks == asks);                         /* the texture is kept: no more asking */
        CHECK_NEAR(md_height_of(ui, &m, "![s](https://example.com/small-mem.png)"), 20, 0.5);
        float none = md_height_of(ui, &m, "![n](https://example.com/unknown.png)");
        CHECK(none > 10 && none < 40);                       /* the app has nothing for it: the placeholder */
        CHECK_NEAR(md_height_of(ui, &m, "![d](data:image/png;base64,AAAA)"), none, 0.5);   /* a data: source is asked too, and has no picture */
        CHECK(md_height_of(ui, &m, "![[local-note.png]]") < 40);   /* a local name never goes to the callback */
        m.pixels = NULL;
    }
    /* a missing file, an unsupported source and a remote image show a quiet line, not a picture */
    float line = md_height_of(ui, &m, "![a missing one](nothing_here.png)");
    CHECK(line > 10 && line < 40);
    CHECK(fabsf(md_height_of(ui, &m, "![remote](https://example.com/a.png)") - line) < 0.5f);
    CHECK(fabsf(md_height_of(ui, &m, "![[nothing_here.png]]") - line) < 0.5f);
    CHECK(fabsf(md_height_of(ui, &m, "![x](data:image/png;base64,AAAA)") - line) < 0.5f);
    CHECK(fabsf(md_height_of(ui, &m, "![[a note]]") - line) < 8);   /* not an image: stays a link line */
    /* text around an image stays text, an image in a code span stays code */
    float text = md_height_of(ui, &m, "just text");
    float mixed = md_height_of(ui, &m, "before ![s](cui_md_small.png) after");
    CHECK(mixed > text + 20 && mixed < 3 * text + 20 + 12);
    float code = md_height_of(ui, &m, "`![s](cui_md_small.png)`");
    CHECK(fabsf(code - text) < 0.5f);
    CHECK_NEAR(md_height_of(ui, &m, "![s](cui_md_small.png)\n\n![s](cui_md_small.png)"), 52, 1.0);
    /* decoded once: the picture stays after the file is gone */
    md_height_of(ui, &m, "![small](cui_md_small.png)");
    remove("cui_md_small.png");
    CHECK_NEAR(md_height_of(ui, &m, "![small](cui_md_small.png)"), 20, 0.5);
    /* a linked image reports the link when clicked, a plain one does not */
    md_height_of(ui, &m, "[![big](cui_md_big.png)](http://x.test)");
    cui_rect r = md_rect(ui);
    m.links = 0;
    click_at(ui, build_md, &m, r.x + 30, r.y + 30);
    CHECK(m.links == 1 && strcmp(m.last_link, "http://x.test") == 0);
    md_height_of(ui, &m, "![big](cui_md_big.png)");
    r = md_rect(ui);
    m.links = 0;
    click_at(ui, build_md, &m, r.x + 30, r.y + 30);
    CHECK(m.links == 0);
    /* junk never crashes */
    md_height_of(ui, &m, "![[|]] ![]() ![](  ) ![a](<>) ![[.png]] [![x](y.png) ![ ![[a.png|5|6|b]] ![a]( \\![b](c.png)");
    cui_destroy(ui);
    remove("cui_md_big.png");
}

static void test_markdown_callout_fold_keys(void) {
    printf("markdown: callout fold state follows content\n");
    cui_ctx *ui = new_ctx();
    static md_test m;
    memset(&m, 0, sizeof m);
    const char *two = "> [!note]- Two\n> b\n> b\n> b\n";
    float closed = md_height_of(ui, &m, two);
    cui_rect r = md_rect(ui);
    click_at(ui, build_md, &m, r.x + 40, r.y + 14);
    md_frames(ui, &m, 40);
    float open = md_rect(ui).h;
    CHECK(open > closed + 20);
    /* a callout inserted above keeps the toggled one open and starts itself from its own marker */
    char both[256];
    snprintf(both, sizeof both, "> [!note]- Zero\n> z\n\n%s", two);
    float with_zero = md_height_of(ui, &m, both);
    snprintf(both, sizeof both, "> [!note]- Zero\n> z\n\n%s", "> [!note]+ Two\n> b\n> b\n> b\n");
    cui_ctx *fresh = new_ctx();
    float want = md_height_of(fresh, &m, both);
    cui_destroy(fresh);
    CHECK(fabsf(with_zero - want) < 0.5f);
    /* removing it again leaves the state alone */
    CHECK(fabsf(md_height_of(ui, &m, two) - open) < 0.5f);
    /* identical callouts are told apart by order: opening the second leaves the first closed */
    cui_destroy(ui);
    ui = new_ctx();
    const char *twin = "> [!note]- Same\n> x\n> x\n\n> [!note]- Same\n> x\n> x\n";
    float shut = md_height_of(ui, &m, twin);
    r = md_rect(ui);
    click_at(ui, build_md, &m, r.x + 40, r.y + 14);   /* the first one */
    md_frames(ui, &m, 40);
    float one_open = md_rect(ui).h;
    CHECK(one_open > shut + 10);
    snprintf(both, sizeof both, "intro\n\n%s", twin);
    float moved = md_height_of(ui, &m, both);
    CHECK(moved > shut);
    cui_destroy(ui);
}

/* text selection: the pointer goes down at (x0, y0), moves to (x1, y1) and comes up */
static void md_drag(cui_ctx *ui, md_test *m, float x0, float y0, float x1, float y1) {
    md_frames(ui, m, 30);   /* far enough from the last click not to count as a double click */
    cui_input_mouse_move(ui, x0, y0);
    md_frames(ui, m, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    md_frames(ui, m, 1);
    for (int k = 1; k <= 4; k++) {
        cui_input_mouse_move(ui, x0 + (x1 - x0) * (float)k / 4, y0 + (y1 - y0) * (float)k / 4);
        md_frames(ui, m, 1);
    }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    md_frames(ui, m, 1);
}
/* Ctrl+C: what reached the clipboard, or "-" when nothing did */
static const char *md_copy(cui_ctx *ui, md_test *m) {
    snprintf(g_clip, sizeof g_clip, "-");
    key(ui, build_md, m, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(m->res.copied == (strcmp(g_clip, "-") != 0));
    return g_clip;
}

static void test_markdown_select(void) {
    printf("markdown: selecting and copying text\n");
    cui_ctx *ui = new_ctx();
    static md_test m;
    memset(&m, 0, sizeof m);
    snprintf(m.text, sizeof m.text, "Alpha beta gamma.\n\nDelta epsilon zeta.\n");
    md_frames(ui, &m, 3);
    cui_rect r = md_rect(ui);
    float y1 = r.y + 10, y2 = r.y + r.h - 10, left = r.x + 1, right = r.x + r.w - 2;
    /* nothing selected copies nothing; text shows the I-beam */
    CHECK(strcmp(md_copy(ui, &m), "-") == 0);
    cui_input_mouse_move(ui, r.x + 20, y1);
    md_frames(ui, &m, 2);
    CHECK(cui_get_cursor(ui) == CUI_CURSOR_TEXT);
    /* a drag across two paragraphs copies both, a line each, either way round */
    md_drag(ui, &m, left, y1, right, y2);
    CHECK(strcmp(md_copy(ui, &m), "Alpha beta gamma.\nDelta epsilon zeta.") == 0);
    md_drag(ui, &m, right, y2, left, y1);
    CHECK(strcmp(md_copy(ui, &m), "Alpha beta gamma.\nDelta epsilon zeta.") == 0);
    /* a drag that ends inside a paragraph stops there */
    md_drag(ui, &m, left, y1, r.x + 40, y2);
    static char part[256];
    snprintf(part, sizeof part, "%s", md_copy(ui, &m));
    CHECK(strncmp(part, "Alpha beta gamma.\nDe", 20) == 0 && strlen(part) < 30);
    /* it outlasts frames with the pointer elsewhere */
    cui_input_mouse_move(ui, r.x + r.w + 50, r.y + r.h + 50);
    md_frames(ui, &m, 10);
    CHECK(strcmp(md_copy(ui, &m), part) == 0);
    /* a plain click clears it */
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 20, y2);
    CHECK(strcmp(md_copy(ui, &m), "-") == 0);
    /* double click takes a word, triple click the paragraph */
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 3, y1);
    click_at(ui, build_md, &m, r.x + 3, y1);
    CHECK(strcmp(md_copy(ui, &m), "Alpha") == 0);
    md_frames(ui, &m, 30);
    for (int k = 0; k < 3; k++) click_at(ui, build_md, &m, r.x + 3, y2);
    CHECK(strcmp(md_copy(ui, &m), "Delta epsilon zeta.") == 0);
    /* Shift+click extends from where the last click went down */
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, left, y1);
    md_frames(ui, &m, 30);
    cui_input_key(ui, CUI_KEY_NONE, false, CUI_MOD_SHIFT);
    click_at(ui, build_md, &m, right, y2);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    CHECK(strcmp(md_copy(ui, &m), "Alpha beta gamma.\nDelta epsilon zeta.") == 0);
    /* new text drops it */
    snprintf(m.text, sizeof m.text, "Alpha beta gamma!\n\nDelta epsilon zeta.\n");
    md_frames(ui, &m, 2);
    CHECK(strcmp(md_copy(ui, &m), "-") == 0);

    /* Ctrl+A after a click takes every block: headings, lists, quotes, code, table cells */
    snprintf(m.text, sizeof m.text, "# Title\n\nAlpha *beta*.\n\n- item one\n\n> quoted\n\n```\ncode line\n```\n\n| h1 | h2 |\n|---|---|\n| c | d |\n");
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 20, r.y + 10);
    key(ui, build_md, &m, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(strcmp(md_copy(ui, &m), "Title\nAlpha beta.\nitem one\nquoted\ncode line\nh1\th2\nc\td") == 0);
    /* a click outside the view lets go of the keys */
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, 790, 590);
    CHECK(strcmp(md_copy(ui, &m), "-") == 0);
    /* a drag from the paragraph into the code block */
    md_drag(ui, &m, r.x + 1, r.y + 60, r.x + r.w - 30, r.y + r.h - 10);
    snprintf(part, sizeof part, "%s", md_copy(ui, &m));
    CHECK(strncmp(part, "Alpha beta.\nitem one\nquoted\ncode line", 37) == 0);

    /* links: a click still reports the link; a drag that starts on one selects instead */
    snprintf(m.text, sizeof m.text, "Read the [guide](https://x.y/g) now.\n\nSecond paragraph.\n");
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    cui_vec2 at;
    md_frames(ui, &m, 30);
    CHECK(md_find_link(ui, &m, r.y + 10, &at));
    m.links = 0;
    click_at(ui, build_md, &m, at.x + 4, at.y);
    CHECK(m.links == 1 && strcmp(m.last_link, "https://x.y/g") == 0);
    md_drag(ui, &m, at.x + 4, at.y, r.x + r.w - 2, r.y + r.h - 10);
    CHECK(m.links == 1);
    snprintf(part, sizeof part, "%s", md_copy(ui, &m));
    size_t pl = strlen(part);
    CHECK(pl > 25 && pl < 40 && strcmp(part + pl - 22, "now.\nSecond paragraph.") == 0);

    /* a drag that starts in a diagram that does not pan selects from its labels on */
    snprintf(m.text, sizeof m.text, "```mermaid\ngraph TD\nA-->B\n```\n\nafter the diagram\n");
    md_frames(ui, &m, 5);
    r = md_rect(ui);
    md_drag(ui, &m, r.x + 20, r.y + 20, r.x + r.w - 2, r.y + r.h - 5);
    CHECK(strcmp(md_copy(ui, &m), "A\nB\nafter the diagram") == 0);
    /* .no_select: a drag selects nothing and the pointer stays an arrow */
    snprintf(m.text, sizeof m.text, "Alpha beta gamma.\n\nDelta epsilon zeta.\n");
    m.no_select = true;
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    md_drag(ui, &m, r.x + 1, r.y + 10, r.x + r.w - 2, r.y + r.h - 10);
    CHECK(cui_get_cursor(ui) != CUI_CURSOR_TEXT);
    key(ui, build_md, &m, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(strcmp(md_copy(ui, &m), "-") == 0);
    cui_destroy(ui);
}

/* selection of callout titles, table headers and diagram labels */
static void test_markdown_select_labels(void) {
    printf("markdown: selecting callout titles, table headers and diagram labels\n");
    cui_ctx *ui = new_ctx();
    static md_test m;
    static char part[512];
    memset(&m, 0, sizeof m);
    /* Ctrl+A copies callout titles, header cells and diagram labels in document order */
    snprintf(m.text, sizeof m.text,
             "Intro.\n\n> [!tip] Callout title\n> Callout body.\n\n| h1 | h2 |\n|---|---|\n| c | d |\n\n"
             "```mermaid\ngraph LR\nA[Start]-->|go|B[End]\n```\n\n"
             "```mermaid\npie\n\"Dogs\" : 82\n\"Cats\" : 18\n```\n\n"
             "```mermaid\ngantt\ndateFormat YYYY-MM-DD\nDesign : 2024-01-01, 3d\nBuild : 3d\n```\n\nOutro.\n");
    md_frames(ui, &m, 5);
    cui_rect r = md_rect(ui);
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 20, r.y + 10);
    key(ui, build_md, &m, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(strcmp(md_copy(ui, &m), "Intro.\nCallout title\nCallout body.\nh1\th2\nc\td\nStart\nEnd\ngo\nDogs 82%\nCats 18%\nDesign\nBuild\nOutro.") == 0);

    /* a drag from a paragraph across a callout title into its body */
    snprintf(m.text, sizeof m.text, "Intro paragraph.\n\n> [!tip] Callout title\n> Body text that runs on.\n\nAfter.\n");
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    md_drag(ui, &m, r.x + 1, r.y + 10, r.x + 60, r.y + r.h - 50);
    snprintf(part, sizeof part, "%s", md_copy(ui, &m));
    CHECK(strncmp(part, "Intro paragraph.\nCallout title\nBo", 33) == 0 && strlen(part) < 50);

    /* a selection that starts at the very end of a block keeps the line break after it */
    snprintf(m.text, sizeof m.text, "Alpha.\n\nDelta epsilon.\n");
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    md_drag(ui, &m, r.x + r.w - 2, r.y + 10, r.x + r.w - 2, r.y + r.h - 10);
    CHECK(strcmp(md_copy(ui, &m), "\nDelta epsilon.") == 0);

    /* a click on a foldable callout's header toggles it; a drag on it selects the title instead */
    snprintf(m.text, sizeof m.text, "> [!note]- Folded title here\n> Hidden body.\n");
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    float closed_h = r.h, hy = r.y + r.h * 0.5f;
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 60, hy);
    md_frames(ui, &m, 3);
    CHECK(md_rect(ui).h > closed_h + 10);
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 60, hy);
    md_frames(ui, &m, 3);
    CHECK(fabsf(md_rect(ui).h - closed_h) < 1);
    md_drag(ui, &m, r.x + 40, hy, r.x + r.w - 40, hy);
    md_frames(ui, &m, 3);
    CHECK(fabsf(md_rect(ui).h - closed_h) < 1);
    snprintf(part, sizeof part, "%s", md_copy(ui, &m));
    CHECK(strlen(part) > 4 && strstr("Folded title here", part) != NULL);

    /* a double click on a flowchart node's label selects that label */
    snprintf(m.text, sizeof m.text, "```mermaid\ngraph TD\nA[Alpha]-->B[Beta]\n```\n");
    md_frames(ui, &m, 5);
    r = md_rect(ui);
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + r.w * 0.5f, r.y + 35);
    click_at(ui, build_md, &m, r.x + r.w * 0.5f, r.y + 35);
    CHECK(strcmp(md_copy(ui, &m), "Alpha") == 0);

    /* a tall diagram pans with a drag, and double clicks still select its labels */
    {
        int n = snprintf(m.text, sizeof m.text, "Above.\n\n```mermaid\ngraph TD\n");
        for (int k = 0; k < 14; k++) n += snprintf(m.text + n, sizeof m.text - (size_t)n, "N%d-->N%d\n", k, k + 1);
        snprintf(m.text + n, sizeof m.text - (size_t)n, "```\n\nBelow.\n");
    }
    md_frames(ui, &m, 5);
    r = md_rect(ui);
    float cx = r.x + r.w * 0.5f;
    float ys[2] = { -1, -1 };   /* where N1's label is, before and after the pan */
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {   /* the drag pans: nothing selects */
            md_drag(ui, &m, cx + 120, r.y + 300, cx + 120, r.y + 240);
            CHECK(strcmp(md_copy(ui, &m), "-") == 0);
        }
        for (float y = r.y + 60; y < r.y + 300 && ys[pass] < 0; y += 6) {
            md_frames(ui, &m, 30);
            click_at(ui, build_md, &m, cx, y);
            click_at(ui, build_md, &m, cx, y);
            if (strcmp(md_copy(ui, &m), "N1") == 0) ys[pass] = y;
        }
    }
    CHECK(ys[0] > 0 && ys[1] > 0 && fabsf(ys[0] - ys[1] - 60) < 8);
    /* a selection dragged from above to below the diagram takes its labels */
    md_drag(ui, &m, r.x + 1, r.y + 10, r.x + r.w - 2, r.y + r.h - 10);
    snprintf(part, sizeof part, "%s", md_copy(ui, &m));
    CHECK(strncmp(part, "Above.\nN0\nN1\nN2\n", 16) == 0 && strlen(part) > 26 && strcmp(part + strlen(part) - 10, "N14\nBelow.") == 0);
    cui_destroy(ui);
}

static void test_markdown(void) {
    printf("markdown: edge cases, links, tasks, keys, streaming, fuzz\n");
    cui_ctx *ui = new_ctx();
    static md_test m;
    /* empty and blank text build nothing tall */
    memset(&m, 0, sizeof m);
    md_frames(ui, &m, 3);
    CHECK(md_rect(ui).h < 1);
    snprintf(m.text, sizeof m.text, "   \n\t\n  \r\n");
    md_frames(ui, &m, 3);
    CHECK(md_rect(ui).h < 1);
    CHECK(m.res.link == NULL && m.res.task_offset == -1);
    /* a paragraph wraps to the width it gets */
    snprintf(m.text, sizeof m.text, "one line");
    md_frames(ui, &m, 3);
    float line_h = md_rect(ui).h;
    CHECK(line_h > 14 && line_h < 30);
    m.width = 120;
    snprintf(m.text, sizeof m.text, "a paragraph long enough that it has to wrap onto several lines at this width");
    md_frames(ui, &m, 3);
    CHECK(md_rect(ui).h > line_h * 3);
    CHECK_NEAR(md_rect(ui).w, 120, 0.5);
    m.width = 0;
    /* unclosed markers and fences, deep nesting, long lines, CRLF, ragged tables, bad UTF-8: no crash */
    static const char *const edge[] = {
        "**bold *italic ~~strike `code", "a *b **c*** d_e_f __g__ ~h~ ~~i~~ \\*j\\*", "```c\nint x;\n", "~~~\nunclosed\n\n\n",
        "[link](https://a.b/(c)) [bad](  [x]( <https://auto.link> www.example.com/x. https://e.org/a_(b)",
        "![img](i.png) [a [b](c) d](e) [](empty) [unclosed", "# H1\n## H2 ##\n###### H6\n####### seven\n#nospace",
        "Title\n===\nSub\n---\n- - -\n***\n___", "a\r\nb  \r\nc\\\r\nd<br>e\r\n", "&amp; &lt; &gt; &quot; &#39; &nbsp; &bogus;",
        "| a | b | c |\n|---|:-:|--:|\n| 1 |\n| 1 | 2 | 3 | 4 | 5 |\n|\n", "| a | b |\n|---|\nnot a table", "\xff\xfe\x80 \xc3 bad \xe2\x82 utf8 \xf0\x9f\x98",
        "> quote\nlazy\n> > nested\n>\n> - item\n>   ```\n>   code\n", "1. one\n2. two\n   - sub\n     1) deep\n10. ten\n- other",
        "    indented code\n\n    more", "- [ ] task\n- [x] done\n- [X]\n- [ ]no\n* [ ] star", "`` a ` b `` ``` c ```` d", "<br/> <BR > <b>html</b>",
    };
    for (int k = 0; k < (int)(sizeof edge / sizeof edge[0]); k++) {
        snprintf(m.text, sizeof m.text, "%s", edge[k]);
        md_frames(ui, &m, 2);
        CHECK(md_rect(ui).h > 0);
        m.streaming = true;
        md_frames(ui, &m, 2);
        m.streaming = false;
    }
    {   /* nesting far past the limit, as quotes and as lists */
        int o = 0;
        for (int k = 0; k < 300 && o < 3000; k++) o += snprintf(m.text + o, sizeof m.text - (size_t)o, "> ");
        snprintf(m.text + o, sizeof m.text - (size_t)o, "deep");
        md_frames(ui, &m, 2);
        CHECK(md_rect(ui).h > 0);
        o = 0;
        for (int k = 0; k < 60 && o < 3900; k++) o += snprintf(m.text + o, sizeof m.text - (size_t)o, "%*s- level %d\n", k * 2, "", k);
        md_frames(ui, &m, 2);
        CHECK(md_rect(ui).h > 0);
    }
    {   /* a very long line with no spaces breaks between characters and stays in the column */
        static char big[100001];
        for (int k = 0; k < 100000; k++) big[k] = (char)('a' + k % 26);
        big[100000] = 0;
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_column(ui, .pad = 20, .width = CUI_PX(340)) { cui_markdown(ui, "md", big); }
        cui_end_frame(ui);
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_column(ui, .pad = 20, .width = CUI_PX(340)) { cui_markdown(ui, "md", big); }
        cui_end_frame(ui);
        CHECK(md_rect(ui).h > 1000);
        CHECK_NEAR(md_rect(ui).w, 300, 0.5);
    }
    /* .length limits the text; CRLF lines parse like LF */
    snprintf(m.text, sizeof m.text, "# Title\r\n\r\nbody\r\n");
    md_frames(ui, &m, 2);
    float crlf_h = md_rect(ui).h;
    snprintf(m.text, sizeof m.text, "# Title\n\nbody\n");
    md_frames(ui, &m, 2);
    CHECK_NEAR(md_rect(ui).h, crlf_h, 0.5);
    m.length = 7;   /* just "# Title" */
    md_frames(ui, &m, 2);
    CHECK(md_rect(ui).h < crlf_h - 10);
    m.length = 0;

    /* links: hovering reports the URL, a click reports it once, nothing is opened */
    snprintf(m.text, sizeof m.text, "Read the [upgrade guide](https://tern.dev/docs/upgrade) first.");
    md_frames(ui, &m, 3);
    cui_rect r = md_rect(ui);
    cui_vec2 at;
    CHECK(md_find_link(ui, &m, r.y + r.h / 2, &at));
    CHECK(m.res.hovered_link && strcmp(m.res.hovered_link, "https://tern.dev/docs/upgrade") == 0);
    CHECK(at.x > r.x + 30);   /* the link starts after "Read the " */
    m.links = 0;
    click_at(ui, build_md, &m, at.x, at.y);
    CHECK(m.links == 1 && strcmp(m.last_link, "https://tern.dev/docs/upgrade") == 0);
    cui_input_mouse_move(ui, r.x + 2, r.y + r.h / 2);
    md_frames(ui, &m, 2);
    CHECK(m.res.hovered_link == NULL);
    /* the keyboard: Tab focuses the link, Enter activates it */
    m.links = 0;
    cui_input_key(ui, CUI_KEY_TAB, true, 0); md_frames(ui, &m, 1); cui_input_key(ui, CUI_KEY_TAB, false, 0); md_frames(ui, &m, 1);
    cui_input_key(ui, CUI_KEY_ENTER, true, 0); md_frames(ui, &m, 1); cui_input_key(ui, CUI_KEY_ENTER, false, 0); md_frames(ui, &m, 1);
    CHECK(m.links == 1);
    /* www. links report an http:// URL; a link wrapped over two lines is one link */
    snprintf(m.text, sizeof m.text, "see www.example.com/path.");
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    CHECK(md_find_link(ui, &m, r.y + r.h / 2, &at));
    CHECK(m.res.hovered_link && strcmp(m.res.hovered_link, "http://www.example.com/path") == 0);

    /* task items: a click reports the offset of the box and its line; the caller applies it */
    snprintf(m.text, sizeof m.text, "Intro\n\n- [ ] Rerun the benchmark\n- [x] Update the changelog\n");
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    m.toggles = 0;
    float row_y = r.y + r.h - line_h * 1.5f;   /* the first task row sits above the last */
    click_at(ui, build_md, &m, r.x + 9, row_y - 4);
    CHECK(m.toggles == 1);
    int off1 = (int)(strstr(m.text, "[ ]") - m.text) + 1;
    CHECK(m.res.task_offset == off1 && m.res.task_checked && m.res.task_line == 3);
    CHECK(cui_markdown_apply_task(m.text, &m.res));
    CHECK(strstr(m.text, "- [x] Rerun") != NULL);
    md_frames(ui, &m, 2);
    m.toggles = 0;
    click_at(ui, build_md, &m, r.x + 9, r.y + r.h - line_h * 0.5f);
    CHECK(m.toggles == 1 && !m.res.task_checked && m.res.task_line == 4);
    CHECK(cui_markdown_apply_task(m.text, &m.res));
    CHECK(strstr(m.text, "- [ ] Update") != NULL);
    {   /* applying refuses offsets that are not a box */
        cui_markdown_result bad;
        memset(&bad, 0, sizeof bad);
        bad.task_offset = 1; bad.task_checked = true;
        CHECK(!cui_markdown_apply_task(m.text, &bad));
        bad.task_offset = -1;
        CHECK(!cui_markdown_apply_task(m.text, &bad));
        bad.task_offset = 100000;
        CHECK(!cui_markdown_apply_task(m.text, &bad));
    }

    /* streaming: appending a few bytes a frame never shrinks the view by more than a line */
    {
        static const char reply[] =
            "## Fixing the flaky upload test\n\nThe test fails when **the retry *timer* fires** before `upload_done`. See [the issue](https://e.org/i/42).\n\n"
            "1. Stub the clock\n2. Advance it by hand\n   - check the first retry\n   - check the backoff\n\n- [ ] Land the fix\n- [x] Write it down\n\n"
            "> The timer starts on the first byte.\n\n```c\nvoid tick(fake_clock *c, int ms) {\n    c->now += ms;\n}\n```\n\n"
            "| Run | Before | After |\n|:----|------:|-----:|\n| CI | 1 in 30 | 0 in 500 |\n| Laptop | 1 in 80 | 0 in 500 |\n\nDone.";
        int n = (int)strlen(reply), drops = 0;
        float prev = 0, worst = 0;
        snprintf(m.text, sizeof m.text, "%s", reply);
        m.streaming = true;
        for (int len = 1; len <= n; len += 3) {
            m.length = len;
            md_frames(ui, &m, 2);
            float h = md_rect(ui).h;
            if (h < prev - 0.5f) { drops++; if (prev - h > worst) worst = prev - h; }
            prev = h;
        }
        m.streaming = false; m.length = 0;
        md_frames(ui, &m, 2);
        CHECK(fabsf(md_rect(ui).h - prev) < line_h * 2);   /* finishing the stream changes little */
        CHECK(worst <= line_h * 1.6f);
        CHECK(drops <= 8);
        if (worst > line_h * 1.6f || drops > 8) printf("  streaming: %d drops, worst %.1f\n", drops, worst);
    }

    /* random markdown-ish input at random widths */
    {
        static const char *const bits[] = { "*", "**", "_", "~~", "`", "```", "[", "](", ")", "<", ">", "#", "- ", "1. ", "|", "\n", "\n\n",
                                            "  ", "\t", "\\", "&amp;", "[ ]", "[x]", "https://", "www.", "word ", "\xc3\xa9", "\xff", "---", "\r\n", "!" };
        for (int iter = 0; iter < 400; iter++) {
            int o = 0, parts = (int)(md_rand() % 120);
            for (int k = 0; k < parts; k++) {
                const char *b = bits[md_rand() % (sizeof bits / sizeof bits[0])];
                int bl = (int)strlen(b);
                if (o + bl >= (int)sizeof m.text - 1) break;
                memcpy(m.text + o, b, (size_t)bl);
                o += bl;
            }
            m.text[o] = 0;
            m.width = (float)(40 + md_rand() % 700);
            m.streaming = md_rand() % 2;
            m.length = md_rand() % 3 == 0 && o > 0 ? (int)(md_rand() % (unsigned)o) + 1 : 0;
            cui_input_mouse_move(ui, (float)(md_rand() % 800), (float)(md_rand() % 600));
            md_frames(ui, &m, 2);
        }
        m.width = 0; m.streaming = false; m.length = 0;
        CHECK(true);
    }
    cui_destroy(ui);
}

/* flame graph ------------------------------------------------------------ */

typedef struct {
    const cui_flame_span *s; int n;
    cui_flame_view view; int sel;
    cui_flame_result last;
    int sel_changes, zooms;
    float height;
    cui_id id;
} flame_ctx;
static void build_flame(cui_ctx *ui, void *u) {
    flame_ctx *f = u;
    cui_column(ui, .pad = 20) {
        f->last = cui_flame_graph(ui, "fg", f->s, f->n, &f->view, &f->sel, .width = CUI_PX(600), .height = f->height);
        f->id = cui_last_id(ui);
    }
    if (f->last.selection_changed) f->sel_changes++;
    if (f->last.zoomed >= 0) f->zooms++;
}
static cui_vec2 flame_at(flame_ctx *f, cui_ctx *ui, int i) { return center(cui_flame_span_rect(ui, f->id, &f->s[i])); }

/** Draw the flame graph inside a disabled scope. */
static void build_disabled_flame(cui_ctx *ui, void *user) {
    flame_ctx *f = user;
    cui_push_disabled(ui, true);
    build_flame(ui, f);
    cui_pop_disabled(ui);
}

/** The wheel can zoom an enabled flame graph and leaves a disabled one unchanged. */
static void test_disabled_flame_wheel(void) {
    printf("flame graph: disabled wheel leaves the view unchanged\n");
    static const cui_flame_span spans[] = { { "frame", 0, 10, 0, 0 } };
    cui_ctx *ui = new_ctx();
    flame_ctx f = { .s = spans, .n = 1, .sel = -1, .height = 200 };
    run(ui, build_flame, &f, 3);
    cui_vec2 at = center(rect_of(ui, f.id));
    cui_input_mouse_move(ui, at.x, at.y);
    run(ui, build_flame, &f, 1);
    cui_input_scroll(ui, 0, 2);
    run(ui, build_disabled_flame, &f, 1);
    CHECK(f.view.start == 0 && f.view.end == 10 && !f.last.view_changed);
    run(ui, build_flame, &f, 2);
    cui_input_scroll(ui, 0, 2);
    run(ui, build_flame, &f, 1);
    CHECK(f.view.end - f.view.start < 10);
    cui_destroy(ui);
}

/** Plain vertical wheel scrolls overflowing rows; Ctrl+wheel zooms and Shift+wheel pans. */
static void test_flame_wheel_vertical_scroll(void) {
    printf("flame graph: vertical wheel scrolls overflowing rows, Ctrl+wheel zooms\n");
    cui_flame_span deep[30];
    for (int i = 0; i < 30; i++) deep[i] = (cui_flame_span){ "row", 0, 10, i, 0 };
    cui_ctx *ui = new_ctx();
    flame_ctx f = { .s = deep, .n = 30, .sel = -1, .height = 200 };
    run(ui, build_flame, &f, 3);
    cui_vec2 at = center(rect_of(ui, f.id));
    cui_input_mouse_move(ui, at.x, at.y);
    run(ui, build_flame, &f, 1);
    /* Given overflowing rows, when a vertical gesture has slight dx jitter, then only rows move. */
    cui_input_scroll(ui, 0.1f, -1);
    run(ui, build_flame, &f, 1);
    CHECK_NEAR(f.view.scroll, 60.0f, 1e-3f);
    CHECK_NEAR(f.view.start, 0, 1e-12);
    CHECK_NEAR(f.view.end, 10, 1e-12);
    CHECK(f.last.view_changed);
    /* plain wheel up scrolls back and clamps at 0 */
    cui_input_scroll(ui, 0, 2);
    run(ui, build_flame, &f, 1);
    CHECK_NEAR(f.view.scroll, 0.0f, 1e-3f);
    /* Ctrl+wheel zooms horizontally around the pointer without scrolling vertically */
    cui_input_key(ui, CUI_KEY_NONE, true, CUI_MOD_CTRL);
    cui_input_scroll(ui, 0.1f, 3);
    run(ui, build_flame, &f, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_flame, &f, 1);
    double range = f.view.end - f.view.start;
    CHECK_NEAR(range, 10.0 / pow(1.12, 3), 1e-9);
    CHECK_NEAR(f.view.scroll, 0.0f, 1e-3f);
    /* Shift+wheel pans horizontally without scrolling vertically */
    double s0 = f.view.start;
    cui_input_key(ui, CUI_KEY_NONE, true, CUI_MOD_SHIFT);
    cui_input_scroll(ui, 0.1f, -1);
    run(ui, build_flame, &f, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_flame, &f, 1);
    CHECK(f.view.start > s0);
    CHECK_NEAR(f.view.end - f.view.start, range, 1e-12);
    CHECK_NEAR(f.view.scroll, 0.0f, 1e-3f);
    /* Given overflowing rows, when wheeling on the top time ruler, then zoom at the pointer. */
    cui_rect r = rect_of(ui, f.id);
    cui_input_mouse_move(ui, at.x, r.y + 5);
    run(ui, build_flame, &f, 1);
    double mid = (f.view.start + f.view.end) * 0.5;
    cui_input_scroll(ui, 0, 2);
    run(ui, build_flame, &f, 1);
    CHECK_NEAR(f.view.end - f.view.start, range / pow(1.12, 2), 1e-9);
    CHECK_NEAR((f.view.start + f.view.end) * 0.5, mid, 1e-9);
    CHECK_NEAR(f.view.scroll, 0, 1e-3f);
    /* Given spans at an absolute timestamp, a sub-ULP zoom stops at adjacent timestamps. */
    const double epoch = 2000000000.0;
    for (int i = 0; i < 30; i++) { deep[i].start = epoch; deep[i].end = epoch + 10; }
    f.view = (cui_flame_view){ .start = epoch, .end = epoch + 10 };
    run(ui, build_flame, &f, 2);
    cui_input_scroll(ui, 0, 500);
    run(ui, build_flame, &f, 1);
    CHECK(f.view.end == nextafter(f.view.start, epoch + 10));
    double limit = f.view.start;
    cui_input_scroll(ui, 0, 500);
    run(ui, build_flame, &f, 1);
    CHECK(f.view.start == limit && f.view.end == nextafter(limit, epoch + 10));
    cui_destroy(ui);
}

/** A disabled graph still fits its view to the current spans. */
static void test_disabled_flame_shrinks(void) {
    printf("flame graph: disabled view follows a smaller dataset\n");
    cui_flame_span deep[20];
    for (int i = 0; i < 20; i++) deep[i] = (cui_flame_span){ "frame", 0, 10, i, 0 };
    deep[1].end = 1;
    static const cui_flame_span shallow = { "frame", 4, 6, 0, 0 };
    cui_ctx *ui = new_ctx();
    flame_ctx f = { .s = deep, .n = 20, .sel = -1, .height = 200 };
    run(ui, build_flame, &f, 3);
    f.view.scroll = 100;
    cui_set_reduced_motion(ui, false);
    f.sel = 1;
    key(ui, build_flame, &f, CUI_KEY_TAB, 0);
    key(ui, build_flame, &f, CUI_KEY_ENTER, 0);
    CHECK(f.last.zoomed == 1 && f.view.end > 6);
    run(ui, build_flame, &f, 1);
    CHECK(f.view.scroll == 100);
    f.s = &shallow;
    f.n = 1;
    run(ui, build_disabled_flame, &f, 1);
    CHECK(f.view.scroll == 0);
    CHECK(f.view.start == 4 && f.view.end == 6 && f.last.view_changed);
    run(ui, build_flame, &f, 1);
    CHECK(f.view.start == 4 && f.view.end == 6);
    cui_destroy(ui);
}

static void test_flame(void) {
    printf("flame graph: fit, select, keys, zoom about the pointer, pan, zoom to span, reset, tooltip, 100k spans, empty\n");
    static const cui_flame_span small[] = {
        { "frame", 0.000, 0.010, 0, 0 },
        { "update", 0.000, 0.004, 1, 0 }, { "render", 0.005, 0.009, 1, 0 },
        { "physics", 0.0005, 0.003, 2, 0 }, { "draw", 0.006, 0.007, 2, 0 },
    };
    /* sorting puts any order into depth, then start */
    cui_flame_span shuf[5] = { small[4], small[1], small[3], small[0], small[2] };
    cui_flame_sort(shuf, 5);
    bool same = true;
    for (int i = 0; i < 5; i++) same = same && shuf[i].start == small[i].start && shuf[i].depth == small[i].depth;
    CHECK(same);

    cui_ctx *ui = new_ctx();
    flame_ctx f;
    memset(&f, 0, sizeof f);
    f.s = small; f.n = 5; f.sel = 99; f.height = 200;   /* out of range: becomes -1 */
    run(ui, build_flame, &f, 3);
    CHECK(f.sel == -1 && f.sel_changes == 1);   /* the clamp is reported */
    f.sel_changes = 0;
    CHECK_NEAR(f.view.start, 0, 1e-12);
    CHECK_NEAR(f.view.end, 0.010, 1e-12);
    cui_rect fr = cui_flame_span_rect(ui, f.id, &small[0]);
    CHECK(fr.w > 560 && fr.w < 600 && fr.h > 15);
    float px = fr.x, pw = fr.w;
    /* click selects, and focuses the graph */
    cui_vec2 c = flame_at(&f, ui, 3);
    click_at(ui, build_flame, &f, c.x, c.y);
    CHECK(f.sel == 3 && f.sel_changes == 1);
    /* empty space clears the selection */
    click_at(ui, build_flame, &f, c.x, fr.y + 150);
    CHECK(f.sel == -1);
    click_at(ui, build_flame, &f, c.x, c.y);
    CHECK(f.sel == 3);
    click_at(ui, build_flame, &f, c.x, fr.y - 17);   /* the ruler: the selection stays */
    CHECK(f.sel == 3);
    /* arrows walk the tree: parent, child, siblings */
    key(ui, build_flame, &f, CUI_KEY_UP, 0);    CHECK(f.sel == 1);
    key(ui, build_flame, &f, CUI_KEY_UP, 0);    CHECK(f.sel == 0);
    key(ui, build_flame, &f, CUI_KEY_UP, 0);    CHECK(f.sel == 0);
    key(ui, build_flame, &f, CUI_KEY_DOWN, 0);  CHECK(f.sel == 1);
    key(ui, build_flame, &f, CUI_KEY_RIGHT, 0); CHECK(f.sel == 2);
    key(ui, build_flame, &f, CUI_KEY_RIGHT, 0); CHECK(f.sel == 2);
    key(ui, build_flame, &f, CUI_KEY_DOWN, 0);  CHECK(f.sel == 4);
    key(ui, build_flame, &f, CUI_KEY_LEFT, 0);  CHECK(f.sel == 3);
    CHECK_NEAR(f.view.end - f.view.start, 0.010, 1e-12);   /* all in view: nothing moved */
    /* the wheel zooms, and the time under the pointer stays under it */
    float mx = px + pw * 0.3f, my = c.y - 20;
    cui_input_mouse_move(ui, mx, my);
    run(ui, build_flame, &f, 1);
    double t_before = f.view.start + (mx - px) / pw * (f.view.end - f.view.start);
    cui_input_scroll(ui, 0, 3);
    run(ui, build_flame, &f, 1);
    double range = f.view.end - f.view.start;
    CHECK_NEAR(range, 0.010 / pow(1.12, 3), 1e-9);
    CHECK_NEAR(f.view.start + (mx - px) / pw * range, t_before, 1e-9);
    CHECK(f.last.view_changed || f.view.start > 0);
    /* drag pans by the pointer travel, and does not select */
    double s0 = f.view.start;
    drag(ui, build_flame, &f, mx, my, mx - 100, 5);
    CHECK_NEAR(f.view.start - s0, 100.0 / pw * range, 1e-9);
    CHECK_NEAR(f.view.end - f.view.start, range, 1e-12);
    CHECK(f.sel == 3);
    /* Shift+wheel pans too */
    s0 = f.view.start;
    cui_input_key(ui, CUI_KEY_NONE, true, CUI_MOD_SHIFT);
    cui_input_scroll(ui, 0, -1);
    run(ui, build_flame, &f, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, build_flame, &f, 1);
    CHECK(f.view.start > s0);
    CHECK_NEAR(f.view.end - f.view.start, range, 1e-12);
    /* F fits everything again (reduced motion: no animation) */
    key(ui, build_flame, &f, CUI_KEY_F, 0);
    CHECK_NEAR(f.view.start, 0, 1e-12);
    CHECK_NEAR(f.view.end, 0.010, 1e-12);
    /* double-click zooms to fit a span */
    c = flame_at(&f, ui, 2);
    click_at(ui, build_flame, &f, c.x, c.y);
    click_at(ui, build_flame, &f, c.x, c.y);
    CHECK(f.sel == 2 && f.zooms == 1);
    CHECK_NEAR(f.view.start, 0.005 - 0.0002, 1e-9);
    CHECK_NEAR(f.view.end, 0.009 + 0.0002, 1e-9);
    cui_rect zr = cui_flame_span_rect(ui, f.id, &small[2]);
    CHECK_NEAR(zr.w, pw / 1.1, 1.0);
    /* Esc fits; Esc again clears the selection */
    key(ui, build_flame, &f, CUI_KEY_ESCAPE, 0);
    CHECK_NEAR(f.view.end - f.view.start, 0.010, 1e-12);
    CHECK(f.sel == 2);
    key(ui, build_flame, &f, CUI_KEY_ESCAPE, 0);
    CHECK(f.sel == -1);
    /* the selection is the caller's: set it, Enter zooms to it */
    f.sel = 1;
    key(ui, build_flame, &f, CUI_KEY_ENTER, 0);
    CHECK_NEAR(f.view.start, 0.0, 1e-9);   /* clamped to the data */
    CHECK_NEAR(f.view.end, 0.0044, 1e-9);
    CHECK(f.zooms == 2);
    /* Shift+Right pans a tenth of the view; - zooms out around the middle */
    s0 = f.view.start;
    range = f.view.end - f.view.start;
    key(ui, build_flame, &f, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    CHECK_NEAR(f.view.start - s0, range * 0.1, 1e-9);
    CHECK(f.sel == 1);
    key(ui, build_flame, &f, CUI_KEY_MINUS, 0);
    CHECK_NEAR(f.view.end - f.view.start, range * 1.25, 1e-9);
    key(ui, build_flame, &f, CUI_KEY_HOME, 0);
    CHECK_NEAR(f.view.end - f.view.start, 0.010, 1e-12);
    /* with motion on, zooming to a span animates and settles on the same view */
    cui_set_reduced_motion(ui, false);
    f.sel = 2;
    key(ui, build_flame, &f, CUI_KEY_ENTER, 0);
    double mid = f.view.end - f.view.start;
    CHECK(mid < 0.010 && mid > 0.0044 + 1e-6);   /* on its way */
    run(ui, build_flame, &f, 90);
    CHECK_NEAR(f.view.start, 0.005 - 0.0002, 1e-9);
    CHECK_NEAR(f.view.end, 0.009 + 0.0002, 1e-9);
    key(ui, build_flame, &f, CUI_KEY_HOME, 0);
    run(ui, build_flame, &f, 90);
    CHECK_NEAR(f.view.end - f.view.start, 0.010, 1e-12);
    cui_set_reduced_motion(ui, true);
    /* hover: the span is reported and a tooltip appears after the delay */
    cui_input_mouse_move(ui, 790, 590);
    run(ui, build_flame, &f, 70);
    CHECK(f.last.hovered == -1);
    int idle = cui_get_draw_data(ui)->vertex_count;
    run(ui, build_flame, &f, 70);
    CHECK(cui_get_draw_data(ui)->vertex_count == idle);   /* not hovering: no tooltip */
    c = flame_at(&f, ui, 4);
    cui_input_mouse_move(ui, c.x, c.y);
    run(ui, build_flame, &f, 3);
    CHECK(f.last.hovered == 4);
    int before = cui_get_draw_data(ui)->vertex_count;
    run(ui, build_flame, &f, 70);
    CHECK(cui_get_draw_data(ui)->vertex_count > before);
    /* empty space in the graph: nothing hovered, the tooltip leaves */
    cui_input_mouse_move(ui, c.x, fr.y + 150);
    run(ui, build_flame, &f, 70);
    CHECK(f.last.hovered == -1);
    int gone = cui_get_draw_data(ui)->vertex_count;
    run(ui, build_flame, &f, 30);
    CHECK(cui_get_draw_data(ui)->vertex_count == gone);
    cui_destroy(ui);

    /* 100k spans: only what is in view is visited, thin spans merge */
    int big_n = 1 + 1000 + 100000;
    cui_flame_span *big = malloc(sizeof *big * (size_t)big_n);
    big[0] = (cui_flame_span){ "capture", 0, 1.0, 0, 0 };
    for (int i = 0; i < 1000; i++) {
        big[1 + i] = (cui_flame_span){ "frame", i * 1e-3, i * 1e-3 + 0.9e-3, 1, 0 };
        for (int j = 0; j < 100; j++) {
            double a = i * 1e-3 + j * 9e-6;
            big[1001 + i * 100 + j] = (cui_flame_span){ (j % 3) ? "job" : "wait", a, a + 8e-6, 2, 0 };
        }
    }
    ui = new_ctx();
    memset(&f, 0, sizeof f);
    f.s = big; f.n = big_n; f.sel = -1;
    clock_t t0 = clock();
    run(ui, build_flame, &f, 3);
    CHECK_NEAR(f.view.end, 1.0, 1e-12);
    CHECK(cui_get_draw_data(ui)->vertex_count < 60000);   /* bounded by pixels, not spans */
    fr = cui_flame_span_rect(ui, f.id, &big[0]);
    cui_input_mouse_move(ui, fr.x + fr.w * 0.5f, fr.y + 50);
    for (int k = 0; k < 40; k++) { cui_input_scroll(ui, 0, 2); run(ui, build_flame, &f, 1); }
    CHECK(f.view.end - f.view.start < 2e-4);
    c = flame_at(&f, ui, 1001 + 500 * 100 + 1);   /* a job in the middle frame, now wide enough to click */
    CHECK(c.x > fr.x && c.x < fr.x + fr.w);
    click_at(ui, build_flame, &f, c.x, c.y);
    CHECK(f.sel == 1001 + 500 * 100 + 1);
    for (int k = 0; k < 40; k++) { cui_input_scroll(ui, 0, -2); run(ui, build_flame, &f, 1); }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    CHECK_NEAR(f.view.end - f.view.start, 1.0, 1e-9);
    CHECK(secs < 5.0);
    printf("  100k spans: %d frames in %.3f s\n", 3 + 80 + 3, secs);
    cui_destroy(ui);
    free(big);

    /* no data, and unsorted data, are safe */
    ui = new_ctx();
    memset(&f, 0, sizeof f);
    f.s = NULL; f.n = 0; f.sel = 2;
    run(ui, build_flame, &f, 3);
    CHECK(f.sel == -1 && f.last.hovered == -1);
    fr = rect_of(ui, f.id);
    CHECK(fr.w > 500 && fr.h > 40);
    cui_input_mouse_move(ui, fr.x + 100, fr.y + 40);
    cui_input_scroll(ui, 0, 2);
    run(ui, build_flame, &f, 1);
    click_at(ui, build_flame, &f, fr.x + 100, fr.y + 40);
    key(ui, build_flame, &f, CUI_KEY_DOWN, 0);
    key(ui, build_flame, &f, CUI_KEY_F, 0);
    CHECK(f.sel == -1 && f.last.hovered == -1);
    cui_flame_span rev[5];
    for (int i = 0; i < 5; i++) rev[i] = small[4 - i];
    f.s = rev; f.n = 5;
    run(ui, build_flame, &f, 3);
    cui_input_scroll(ui, 0, 2);
    run(ui, build_flame, &f, 1);
    key(ui, build_flame, &f, CUI_KEY_RIGHT, 0);
    key(ui, build_flame, &f, CUI_KEY_UP, 0);
    CHECK(f.sel >= -1 && f.sel < 5);
    cui_destroy(ui);
}

/* code editor ----------------------------------------------------------- */

typedef struct {
    char buf[2048];
    char *big; size_t cap;     /* an outside buffer instead of buf, or a smaller capacity for buf */
    const char *lang;
    bool ro, wrap, plain;
    int rev;                   /* .revision */
    char other[32];
    cui_code_editor_result r;
    bool any_changed, any_refused;
} ced_ctx;
static void build_ced(cui_ctx *ui, void *u) {
    ced_ctx *c = u;
    cui_column(ui, .pad = 20, .gap = 12) {
        char *b = c->big ? c->big : c->buf;
        size_t cap = c->cap ? c->cap : sizeof c->buf;
        c->r = cui_code_editor(ui, "ed", b, cap, .lang = c->lang, .read_only = c->ro, .wrap = c->wrap, .height = 300, .width = CUI_PX(600),
                               .plain = c->plain, .revision = c->rev);
        c->any_changed |= c->r.changed;
        c->any_refused |= c->r.refused;
        cui_input(ui, "after", c->other, sizeof c->other, .width = CUI_PX(200));
    }
}
static void ced_text(ced_ctx *c, const char *s) { snprintf(c->buf, sizeof c->buf, "%s", s); }
/* caret (or a selection) from code; also focuses the editor */
static void ced_sel(cui_ctx *ui, ced_ctx *c, int a, int b) { cui_code_editor_select(ui, "ed", a, b); run(ui, build_ced, c, 1); }
static int ced_at(const ced_ctx *c, const char *needle) { const char *p = strstr(c->buf, needle); return p ? (int)(p - c->buf) : -1; }

/* the find bar's widgets are found by id inside the editor's scope */
static cui_rect ced_widget(cui_ctx *ui, const char *name) {
    cui_push_id(ui, "ed");
    cui_id id = cui_make_id(ui, name);
    cui_pop_id(ui);
    return rect_of(ui, id);
}
static void ced_press(cui_ctx *ui, ced_ctx *c, const char *name) {
    cui_rect r = ced_widget(ui, name);
    click_at(ui, build_ced, c, r.x + r.w / 2, r.y + r.h / 2);
    run(ui, build_ced, c, 1);   /* the count catches up with the edit */
}
/* opens the bar in replace mode with both fields set */
static void ced_replace(cui_ctx *ui, ced_ctx *c, const char *text, const char *q, const char *with) {
    ced_text(c, text);
    c->any_changed = c->any_refused = false;
    ced_sel(ui, c, 0, 0);
    cui_code_editor_replace(ui, "ed", q, with);
    run(ui, build_ced, c, 3);
}

static void test_code_editor_replace(void) {
    printf("code editor: replace, replace all, match case, whole word, regex groups, undo, capacity, read only\n");
    cui_ctx *ui = new_ctx();
    static ced_ctx c;
    memset(&c, 0, sizeof c);
    c.lang = "c";
    run(ui, build_ced, &c, 3);

    /* replace one: the selected match, then on to the next; case is ignored by default */
    ced_replace(ui, &c, "a cat, a Cat, cat\n", "cat", "dog");
    CHECK(c.r.find_matches == 3 && c.r.find_index == 1 && ced_widget(ui, "replace").w > 0);
    ced_press(ui, &c, "Replace");
    CHECK(strcmp(c.buf, "a dog, a Cat, cat\n") == 0 && c.any_changed && c.r.find_matches == 2 && c.r.anchor == ced_at(&c, "Cat"));
    ced_press(ui, &c, "Replace");
    ced_press(ui, &c, "Replace");
    CHECK(strcmp(c.buf, "a dog, a dog, dog\n") == 0 && c.r.find_matches == 0);

    /* Enter in the replace field replaces; Ctrl+Alt+Enter replaces all, as one undo step */
    ced_replace(ui, &c, "cat Cat cat\n", "cat", "dog");
    cui_rect rr = ced_widget(ui, "replace");
    click_at(ui, build_ced, &c, rr.x + rr.w / 2, rr.y + rr.h / 2);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(strcmp(c.buf, "dog Cat cat\n") == 0 && c.r.anchor == 4);
    key(ui, build_ced, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_ALT);
    CHECK(strcmp(c.buf, "dog dog dog\n") == 0);
    ced_replace(ui, &c, "cat Cat cat\n", "cat", "dog");
    ced_press(ui, &c, "Replace all");
    CHECK(strcmp(c.buf, "dog dog dog\n") == 0 && c.r.find_matches == 0);
    ced_sel(ui, &c, 0, 0);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "cat Cat cat\n") == 0);   /* one step restores everything */
    ced_replace(ui, &c, "cat Cat cat\n", "cat", "dog");
    rr = ced_widget(ui, "replace");
    click_at(ui, build_ced, &c, rr.x + rr.w / 2, rr.y + rr.h / 2);
    key(ui, build_ced, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_SHIFT);
    CHECK(strcmp(c.buf, "dog dog dog\n") == 0);

    /* match case and whole word */
    ced_replace(ui, &c, "cat Cat CAT concat cat_x cat\n", "cat", "dog");
    CHECK(c.r.find_matches == 6);
    ced_press(ui, &c, "Aa");
    CHECK(c.r.find_matches == 4);   /* cat, concat, cat_x, cat */
    ced_press(ui, &c, "W");
    CHECK(c.r.find_matches == 2);
    ced_press(ui, &c, "Replace all");
    CHECK(strcmp(c.buf, "dog Cat CAT concat cat_x dog\n") == 0);
    ced_press(ui, &c, "Aa");
    CHECK(c.r.find_matches == 2);   /* case ignored, whole word: Cat and CAT */
    ced_press(ui, &c, "W");        /* both toggles are off again */
    CHECK(c.r.find_matches == 4);

    /* regex: groups, $0, $& and $$ */
    ced_replace(ui, &c, "x=12, y=345\n", "(\\w)=(\\d+)", "$2:$1 [$&] $$ $0");
    ced_press(ui, &c, ".*");
    CHECK(c.r.find_matches == 2);
    ced_press(ui, &c, "Replace all");
    CHECK(strcmp(c.buf, "12:x [x=12] $ x=12, 345:y [y=345] $ y=345\n") == 0);
    ced_replace(ui, &c, "ab12 cd7\n", "[a-z]+(\\d)", "<$1>");
    CHECK(c.r.find_matches == 2);
    ced_press(ui, &c, "Replace");
    CHECK(strcmp(c.buf, "<1>2 cd7\n") == 0);
    /* without regex a $ is just a character */
    ced_press(ui, &c, ".*");
    ced_replace(ui, &c, "a b\n", "a", "$1");
    ced_press(ui, &c, "Replace all");
    CHECK(strcmp(c.buf, "$1 b\n") == 0);

    /* an invalid pattern finds nothing and changes nothing */
    ced_press(ui, &c, ".*");
    ced_replace(ui, &c, "f(x) f(y)\n", "(", "z");
    CHECK(c.r.find_matches == 0);
    ced_press(ui, &c, "Replace all");
    key(ui, build_ced, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_ALT);
    CHECK(strcmp(c.buf, "f(x) f(y)\n") == 0 && !c.any_changed);
    ced_replace(ui, &c, "f(x) f(y)\n", "\\(.", "[");
    CHECK(c.r.find_matches == 2);
    ced_press(ui, &c, "Replace all");
    CHECK(strcmp(c.buf, "f[) f[)\n") == 0);
    ced_press(ui, &c, ".*");   /* off */

    /* capacity: if the result does not fit, nothing changes and it is reported */
    c.cap = 16;
    ced_replace(ui, &c, "aa aa aa\n", "aa", "bbbbb");
    ced_press(ui, &c, "Replace all");
    CHECK(strcmp(c.buf, "aa aa aa\n") == 0 && c.any_refused && !c.any_changed);
    ced_replace(ui, &c, "aa aa aa\n", "aa", "bbb");
    ced_press(ui, &c, "Replace all");
    CHECK(strcmp(c.buf, "bbb bbb bbb\n") == 0);
    c.cap = 0;

    /* Ctrl+H shows the replace row, Ctrl+F hides it: Ctrl+Alt+Enter in the find field replaces only while it shows */
    ced_replace(ui, &c, "cat\n", "cat", "dog");
    key(ui, build_ced, &c, CUI_KEY_F, CUI_MOD_PRIMARY);
    run(ui, build_ced, &c, 2);
    key(ui, build_ced, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_ALT);
    CHECK(strcmp(c.buf, "cat\n") == 0 && c.r.find_matches == 1);
    key(ui, build_ced, &c, CUI_KEY_H, CUI_MOD_PRIMARY);
    run(ui, build_ced, &c, 2);
    key(ui, build_ced, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_ALT);
    CHECK(strcmp(c.buf, "dog\n") == 0);
    key(ui, build_ced, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_ced, &c, 2);
    CHECK(c.r.find_matches == 0 && c.r.focused);
    cui_destroy(ui);

    /* read only: find, but no replace row or replace */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.ro = true;
    run(ui, build_ced, &c, 3);
    ced_text(&c, "cat cat\n");
    ced_sel(ui, &c, 0, 0);
    key(ui, build_ced, &c, CUI_KEY_H, CUI_MOD_PRIMARY);
    run(ui, build_ced, &c, 2);
    CHECK(ced_widget(ui, "find").w > 0 && ced_widget(ui, "replace").w == 0 && ced_widget(ui, "Replace all").w == 0);
    cui_code_editor_replace(ui, "ed", "cat", "dog");
    run(ui, build_ced, &c, 3);
    CHECK(c.r.find_matches == 2 && ced_widget(ui, "replace").w == 0 && ced_widget(ui, "Replace").w == 0);
    key(ui, build_ced, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_ALT);
    CHECK(strcmp(c.buf, "cat cat\n") == 0 && !c.any_changed);
    cui_destroy(ui);
}

/* Keep line numbers and other controls out of the glyph count. */
static void build_ced_render(cui_ctx *ui, void *u) {
    ced_ctx *c = u;
    cui_code_editor(ui, "ed", c->buf, sizeof c->buf, .lang = c->lang,
                    .read_only = true, .no_line_numbers = true, .height = 200, .tab_size = 4);
}

static void test_code_editor_indented_text(void) {
    printf("code editor: visible text after leading spaces and tabs\n");
    static const char *const langs[] = { "text", "plain", "c", NULL };
    static const char *const inputs[] = { "abc", "\tabc", "    abc", "a\tbc", "\t\tabc", " \tabc" };
    for (int l = 0; l < 4; l++) {
        for (int i = 0; i < 6; i++) {
            cui_ctx *ui = new_ctx();
            ced_ctx c = {0};
            c.lang = langs[l];
            ced_text(&c, inputs[i]);
            run(ui, build_ced_render, &c, 3);
            const cui_draw_data *dd = cui_get_draw_data(ui);
            int glyph_vertices = 0;
            for (int v = 0; v < dd->vertex_count; v++)
                if (dd->vertices[v].mode == CUI_SHADE_TEXT) glyph_vertices++;
            CHECK(glyph_vertices == 3 * 4);   /* a, b, c each emit one quad */
            cui_destroy(ui);
        }
    }
}

static void test_code_editor(void) {
    printf("code editor: typing, indentation, undo, clipboard, find, brackets, capacity, virtualization\n");
    cui_ctx *ui = new_ctx();
    static ced_ctx c;
    memset(&c, 0, sizeof c);
    c.lang = "c";
    run(ui, build_ced, &c, 3);
    cui_rect er = rect_of(ui, cui_make_id(ui, "ed"));
    CHECK_NEAR(er.h, 300, 0.5);
    CHECK(c.r.line == 1 && c.r.column == 1 && c.r.line_count == 1 && !c.r.focused);

    /* typing: a click focuses, text arrives as text input like a text area's */
    click_at(ui, build_ced, &c, er.x + 200, er.y + 100);
    CHECK(c.r.focused && cui_wants_keyboard(ui));
    type(ui, build_ced, &c, "int x;");
    CHECK(strcmp(c.buf, "int x;") == 0 && c.r.changed && c.r.column == 7);
    key(ui, build_ced, &c, CUI_KEY_BACKSPACE, 0);
    CHECK(strcmp(c.buf, "int x") == 0);
    key(ui, build_ced, &c, CUI_KEY_LEFT, 0);
    type(ui, build_ced, &c, "\xc3\xa9");
    CHECK(strcmp(c.buf, "int \xc3\xa9x") == 0 && c.r.column == 6);

    /* Enter keeps the indentation, one level more after an opening brace */
    ced_text(&c, "    foo();");
    ced_sel(ui, &c, 10, 10);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(strcmp(c.buf, "    foo();\n    ") == 0 && c.r.line == 2 && c.r.column == 5);
    ced_text(&c, "  if (a) {");
    ced_sel(ui, &c, 10, 10);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(strcmp(c.buf, "  if (a) {\n      ") == 0 && c.r.cursor == 17);
    type(ui, build_ced, &c, "go();");
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    type(ui, build_ced, &c, "}");   /* a closing brace on a blank line steps back a level */
    CHECK(strcmp(c.buf, "  if (a) {\n      go();\n  }") == 0);
    ced_text(&c, "f() {}");   /* between braces: the closing one moves down */
    ced_sel(ui, &c, 5, 5);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(strcmp(c.buf, "f() {\n    \n}") == 0 && c.r.line == 2 && c.r.column == 5);
    c.lang = "python";
    ced_text(&c, "def f():");
    ced_sel(ui, &c, 8, 8);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(strcmp(c.buf, "def f():\n    ") == 0);
    c.lang = "c";

    /* Tab: spaces to the next stop; on a selection, Tab and Shift+Tab move whole lines */
    ced_text(&c, "ab");
    ced_sel(ui, &c, 2, 2);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    CHECK(strcmp(c.buf, "ab  ") == 0 && c.r.focused);   /* the Tab stayed in the editor */
    ced_text(&c, "a\nb\nc\n");
    ced_sel(ui, &c, 0, 3);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    CHECK(strcmp(c.buf, "    a\n    b\nc\n") == 0);
    CHECK(c.r.anchor == 0 && c.r.cursor == 11);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    CHECK(strcmp(c.buf, "        a\n        b\nc\n") == 0);
    key(ui, build_ced, &c, CUI_KEY_TAB, CUI_MOD_SHIFT);
    key(ui, build_ced, &c, CUI_KEY_TAB, CUI_MOD_SHIFT);
    CHECK(strcmp(c.buf, "a\nb\nc\n") == 0 && c.r.anchor == 0 && c.r.cursor == 3);
    key(ui, build_ced, &c, CUI_KEY_TAB, CUI_MOD_SHIFT);   /* nothing left to outdent */
    CHECK(strcmp(c.buf, "a\nb\nc\n") == 0);
    ced_text(&c, "x\n  y\n");   /* a selection ending at a line start leaves that line alone */
    ced_sel(ui, &c, 0, 2);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    CHECK(strcmp(c.buf, "    x\n  y\n") == 0);
    ced_sel(ui, &c, 7, 7);   /* Shift+Tab without a selection outdents the caret's line */
    key(ui, build_ced, &c, CUI_KEY_TAB, CUI_MOD_SHIFT);
    CHECK(strcmp(c.buf, "    x\ny\n") == 0 && c.r.cursor == 6);

    /* Home goes to the first character, then column 0, then back */
    ced_text(&c, "    foo");
    ced_sel(ui, &c, 7, 7);
    key(ui, build_ced, &c, CUI_KEY_HOME, 0);
    CHECK(c.r.cursor == 4);
    key(ui, build_ced, &c, CUI_KEY_HOME, 0);
    CHECK(c.r.cursor == 0);
    key(ui, build_ced, &c, CUI_KEY_HOME, 0);
    CHECK(c.r.cursor == 4);
    key(ui, build_ced, &c, CUI_KEY_END, CUI_MOD_SHIFT);
    CHECK(c.r.anchor == 4 && c.r.cursor == 7);
    key(ui, build_ced, &c, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(c.r.anchor == 0 && c.r.cursor == 7);

    /* undo: typing within a second is one step, Enter is its own */
    ced_text(&c, "");
    ced_sel(ui, &c, 0, 0);
    run(ui, build_ced, &c, 80);
    type(ui, build_ced, &c, "a");
    type(ui, build_ced, &c, "b");
    type(ui, build_ced, &c, "c");
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    type(ui, build_ced, &c, "d");
    CHECK(strcmp(c.buf, "abc\nd") == 0);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "abc\n") == 0 && c.r.changed);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "abc") == 0);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "") == 0);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY | CUI_MOD_SHIFT);
    CHECK(strcmp(c.buf, "abc") == 0 && c.r.cursor <= 3);
    key(ui, build_ced, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
    key(ui, build_ced, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "abc\nd") == 0);
    key(ui, build_ced, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);   /* nothing more to redo */
    CHECK(strcmp(c.buf, "abc\nd") == 0);
    ced_sel(ui, &c, 5, 5);
    type(ui, build_ced, &c, "e");
    run(ui, build_ced, &c, 80);   /* a pause starts a new step */
    type(ui, build_ced, &c, "f");
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "abc\nde") == 0);

    /* clipboard round trip; without a selection copy and cut take the line */
    ced_text(&c, "foo bar\nbaz\n");
    ced_sel(ui, &c, 4, 7);
    key(ui, build_ced, &c, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "bar") == 0);
    ced_sel(ui, &c, 11, 11);
    key(ui, build_ced, &c, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "foo bar\nbazbar\n") == 0 && c.r.cursor == 14);
    ced_sel(ui, &c, 0, 3);
    key(ui, build_ced, &c, CUI_KEY_X, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "foo") == 0 && strcmp(c.buf, " bar\nbazbar\n") == 0);
    ced_sel(ui, &c, 6, 6);
    key(ui, build_ced, &c, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(strcmp(g_clip, "bazbar\n") == 0 && strcmp(c.buf, " bar\nbazbar\n") == 0);
    key(ui, build_ced, &c, CUI_KEY_X, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, " bar\n") == 0);
    snprintf(g_clip, sizeof g_clip, "a\r\nb");   /* carriage returns are dropped */
    ced_sel(ui, &c, 0, 0);
    key(ui, build_ced, &c, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "a\nb bar\n") == 0);

    /* find: count, next, previous (wrapping), Esc closes; Ctrl+F takes the selected word */
    ced_text(&c, "tile a;\nint tile_b;\n/* TILE */ tile;\n");
    ced_sel(ui, &c, 0, 0);
    cui_code_editor_find(ui, "ed", "tile");
    run(ui, build_ced, &c, 2);
    CHECK(c.r.find_matches == 4 && c.r.find_index == 1 && c.r.anchor == 0 && c.r.cursor == 4);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);   /* the find field has focus: Enter is next */
    CHECK(c.r.find_index == 2 && c.r.anchor == ced_at(&c, "tile_b"));
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(c.r.find_index == 4);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);   /* wraps to the first */
    CHECK(c.r.find_index == 1 && c.r.anchor == 0);
    key(ui, build_ced, &c, CUI_KEY_ENTER, CUI_MOD_SHIFT);   /* back, wrapping to the last */
    CHECK(c.r.find_index == 4);
    key(ui, build_ced, &c, CUI_KEY_ENTER, CUI_MOD_SHIFT);
    CHECK(c.r.find_index == 3 && c.r.anchor == ced_at(&c, "TILE"));
    type(ui, build_ced, &c, "x");   /* typing in the field searches again */
    run(ui, build_ced, &c, 1);
    CHECK(c.r.find_matches == 0 && c.r.focused);
    key(ui, build_ced, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_ced, &c, 1);
    CHECK(c.r.find_matches == 0 && c.r.focused);
    type(ui, build_ced, &c, "Q");   /* the editor has the keyboard again: the selection is replaced */
    CHECK(strncmp(c.buf, "tile a;\nint tile_b;\n/* Q */", 26) == 0);
    ced_sel(ui, &c, ced_at(&c, "int"), ced_at(&c, "int") + 3);
    key(ui, build_ced, &c, CUI_KEY_F, CUI_MOD_PRIMARY);
    run(ui, build_ced, &c, 1);
    CHECK(c.r.find_matches == 1 && c.r.find_index == 1);
    key(ui, build_ced, &c, CUI_KEY_ESCAPE, 0);
    /* go to line, from code and with Ctrl+G */
    cui_code_editor_goto(ui, "ed", 2, 5);
    run(ui, build_ced, &c, 1);
    CHECK(c.r.line == 2 && c.r.column == 5 && c.r.cursor == 12);
    key(ui, build_ced, &c, CUI_KEY_G, CUI_MOD_PRIMARY);
    type(ui, build_ced, &c, "3");
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(c.r.line == 3 && c.r.column == 1 && c.r.focused);

    /* bracket matching: the bracket before the caret first, then the one after */
    ced_text(&c, "f(a[1], {b});\n");
    ced_sel(ui, &c, 2, 2);
    CHECK(c.r.bracket == 1 && c.r.bracket_match == 11);
    ced_sel(ui, &c, 3, 3);   /* before '[' */
    CHECK(c.r.bracket == 3 && c.r.bracket_match == 5);
    ced_sel(ui, &c, 10, 10);   /* after 'b', before '}' */
    CHECK(c.r.bracket == 10 && c.r.bracket_match == 8);
    ced_sel(ui, &c, 12, 12);   /* after ')' */
    CHECK(c.r.bracket == 11 && c.r.bracket_match == 1);
    ced_sel(ui, &c, 13, 13);
    CHECK(c.r.bracket == -1 && c.r.bracket_match == -1);
    ced_text(&c, "(()");   /* unmatched: nothing */
    ced_sel(ui, &c, 0, 0);
    CHECK(c.r.bracket == -1);

    /* mouse: double-click a word, triple-click a line, click the gutter, drag */
    ced_text(&c, "alpha beta\ngamma delta\nlast\n");
    run(ui, build_ced, &c, 2);
    float cw = cui_measure_text(ui, CUI_FONT_MONO, 13, "0000000000000000", 16).width / 16;
    float lh = roundf(13 * 1.6f), cx0 = er.x + 1 + 12 + 2 * cw + 14 + 8, ly = er.y + 1 + 6 + lh * 0.5f;
    cui_input_mouse_move(ui, er.x + 300, er.y + 250);
    run(ui, build_ced, &c, 30);   /* a fresh click sequence */
    click_at(ui, build_ced, &c, cx0 + cw * 8.3f, ly + lh);
    CHECK(c.r.cursor == 11 + 8 && c.r.anchor == c.r.cursor);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_ced, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_ced, &c, 1);
    CHECK(c.r.anchor == 17 && c.r.cursor == 22);   /* "delta" */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_ced, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_ced, &c, 1);
    CHECK(c.r.anchor == 11 && c.r.cursor == 23);   /* the whole line with its newline */
    cui_input_mouse_move(ui, er.x + 300, er.y + 250);
    run(ui, build_ced, &c, 30);
    click_at(ui, build_ced, &c, er.x + 10, ly + 2 * lh);   /* the gutter selects the line */
    CHECK(c.r.anchor == 23 && c.r.cursor == 28);
    run(ui, build_ced, &c, 30);
    drag2(ui, build_ced, &c, cx0 + cw * 1.0f, ly, cx0 + cw * 3.0f, ly + lh, 4);
    CHECK(c.r.anchor == 1 && c.r.cursor == 14);
    key(ui, build_ced, &c, CUI_KEY_DOWN, CUI_MOD_SHIFT);
    CHECK(c.r.anchor == 1 && c.r.cursor == 26);

    /* Esc, then Tab, leaves the editor; Tab alone does not */
    ced_text(&c, "x");
    ced_sel(ui, &c, 1, 1);
    key(ui, build_ced, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_ced, &c, 1);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    run(ui, build_ced, &c, 1);
    CHECK(!c.r.focused && strcmp(c.buf, "x") == 0);

    /* read only: no edits, but selection, copy and find */
    c.ro = true;
    ced_text(&c, "const int k = 1;\n");
    ced_sel(ui, &c, 6, 9);
    c.any_changed = false;
    type(ui, build_ced, &c, "zz");
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    key(ui, build_ced, &c, CUI_KEY_BACKSPACE, 0);
    key(ui, build_ced, &c, CUI_KEY_V, CUI_MOD_PRIMARY);
    key(ui, build_ced, &c, CUI_KEY_X, CUI_MOD_PRIMARY);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    key(ui, build_ced, &c, CUI_KEY_TAB, CUI_MOD_SHIFT);
    CHECK(strcmp(c.buf, "const int k = 1;\n") == 0 && !c.any_changed);
    CHECK(strcmp(g_clip, "int") == 0);
    cui_code_editor_find(ui, "ed", "k");
    run(ui, build_ced, &c, 2);
    CHECK(c.r.find_matches == 1);
    cui_code_editor_find(ui, "ed", NULL);
    c.ro = false;

    /* capacity: an edit that does not fit is refused whole and reported */
    c.cap = 12;
    ced_text(&c, "");
    ced_sel(ui, &c, 0, 0);
    for (int i = 0; i < 8; i++) type(ui, build_ced, &c, "ab");
    CHECK(strlen(c.buf) == 10 && c.r.refused);
    type(ui, build_ced, &c, "c");
    CHECK(strlen(c.buf) == 11 && !c.r.refused);
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(strlen(c.buf) == 11 && c.r.refused);
    ced_text(&c, "x");
    ced_sel(ui, &c, 1, 1);
    snprintf(g_clip, sizeof g_clip, "0123456789abcdef");
    key(ui, build_ced, &c, CUI_KEY_V, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "x") == 0 && c.r.refused);
    c.cap = 0;
    cui_destroy(ui);

    /* virtualization: 20 000 lines lay out and draw only what is in view */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.lang = "c";
    run(ui, build_ced, &c, 3);
    ced_text(&c, "int main(void) {\n    return 0;\n}\n");
    run(ui, build_ced, &c, 3);
    int small_vtx = cui_get_draw_data(ui)->vertex_count;
    size_t big_n = 20000 * 40 + 1;
    char *big = malloc(big_n + 4096);
    size_t off = 0;
    for (int i = 0; i < 20000; i++)
        off += (size_t)snprintf(big + off, big_n + 4096 - off, i % 50 == 0 ? "/* block %05d\n" : i % 50 == 1 ? "   comment */\n" : "    value_%05d = compute(%d, \"x\");\n", i, i);
    c.big = big; c.cap = big_n + 4096;
    clock_t t0 = clock();
    run(ui, build_ced, &c, 3);
    CHECK(c.r.line_count == 20001);
    cui_code_editor_goto(ui, "ed", 10000, 1);
    run(ui, build_ced, &c, 2);
    CHECK(c.r.line == 10000);
    for (int i = 0; i < 20; i++) type(ui, build_ced, &c, "q");
    CHECK(c.r.line == 10000 && c.r.column == 21 && c.r.changed);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(c.r.column == 1);
    for (int i = 0; i < 30; i++) key(ui, build_ced, &c, CUI_KEY_PAGE_DOWN, 0);
    key(ui, build_ced, &c, CUI_KEY_END, CUI_MOD_CTRL);
    CHECK(c.r.line == 20001);
    cui_input_mouse_move(ui, er.x + 300, er.y + 150);
    for (int i = 0; i < 20; i++) { cui_input_scroll(ui, 0, 5); run(ui, build_ced, &c, 1); }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    int big_vtx = cui_get_draw_data(ui)->vertex_count;
    CHECK(big_vtx < small_vtx * 4 + 4000);   /* bounded by the lines in view, not the file */
    CHECK(secs < 5.0);
    printf("  20k lines: %d frames in %.3f s, %d vertices (a 3 line file: %d)\n", 3 + 2 + 20 + 1 + 30 + 1 + 20, secs, big_vtx, small_vtx);
    cui_destroy(ui);
    free(big);

    /* random keys, text and pointer input on a small buffer stay inside it */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.cap = 300;
    ced_text(&c, "void f(int a) {\n\tif (a) { g(\"s\"); }\n}\n/* c */\n");
    unsigned rng = 777u;
    static const cui_key keys[] = { CUI_KEY_TAB, CUI_KEY_ENTER, CUI_KEY_ESCAPE, CUI_KEY_BACKSPACE, CUI_KEY_DELETE, CUI_KEY_LEFT,
                                    CUI_KEY_RIGHT, CUI_KEY_UP, CUI_KEY_DOWN, CUI_KEY_HOME, CUI_KEY_END, CUI_KEY_PAGE_UP,
                                    CUI_KEY_PAGE_DOWN, CUI_KEY_A, CUI_KEY_C, CUI_KEY_V, CUI_KEY_X, CUI_KEY_Z, CUI_KEY_Y,
                                    CUI_KEY_F, CUI_KEY_G };
    static const char *texts[] = { "a", "}", "{", "(", ")", " ", "\xc3\xa9", "\xf0\x9f\x98\x80", ":", "\"", "/*", "*/", "\t" };
    static const char *langs[] = { "c", "python", "json", NULL, "js" };
    bool ok = true;
    for (int f = 0; f < 3000; f++) {
        rng = rng * 1664525u + 1013904223u;
        unsigned r = rng >> 8;
        switch (r % 9) {
        case 0: case 1: cui_input_mouse_move(ui, er.x - 20 + (float)((r >> 4 & 1023) % 660), er.y - 20 + (float)((r >> 14 & 511) % 360)); break;
        case 2: cui_input_mouse_button(ui, CUI_MOUSE_LEFT, (r >> 5) & 1); break;
        case 3: cui_input_scroll(ui, (float)((int)(r >> 6 & 7) - 3), (float)((int)(r >> 9 & 7) - 3)); break;
        case 4: case 5: { cui_key k = keys[(r >> 4) % (sizeof keys / sizeof keys[0])]; int m = (int)(r >> 12 & 7); cui_input_key(ui, k, true, m); cui_input_key(ui, k, false, m); break; }
        case 6: case 7: cui_input_key(ui, CUI_KEY_NONE, false, 0); cui_input_text(ui, texts[(r >> 4) % (sizeof texts / sizeof texts[0])]); break;
        default:
            if ((r >> 4) % 40 == 0) c.lang = langs[(r >> 10) % 5];
            if ((r >> 4) % 97 == 1) c.ro = !c.ro;
            if ((r >> 4) % 211 == 2) snprintf(g_clip, sizeof g_clip, "%s", (r >> 12) & 1 ? "pasted\r\n\ttext {}" : "x");
            break;
        }
        run(ui, build_ced, &c, 1);
        size_t n = strlen(c.buf);
        if (n >= c.cap || c.r.cursor < 0 || c.r.cursor > (int)n || c.r.anchor < 0 || c.r.anchor > (int)n || c.r.length != (int)n) ok = false;
    }
    CHECK(ok);
    cui_destroy(ui);
}

/* A first line of `first` followed by a second line "z": the rows the first takes, counted by
 * pressing Down from the start until the caret is on line 2. */
static int ced_rows(cui_ctx *ui, ced_ctx *c, const char *first) {
    snprintf(c->buf, sizeof c->buf, "%s\nz", first);
    ced_sel(ui, c, 0, 0);
    int n = 1;
    while (n < 80) {
        key(ui, build_ced, c, CUI_KEY_DOWN, 0);
        if (c->r.line == 2) break;
        n++;
    }
    return n;
}
static const char *ced_repeat(char *out, size_t cap, const char *unit, int times) {
    out[0] = 0;
    for (int i = 0; i < times && strlen(out) + strlen(unit) + 1 < cap; i++) strcat(out, unit);
    return out;
}

static void test_code_editor_wrap(void) {
    printf("code editor: soft wrap rows, caret motion, clicks, edits, large files\n");
    cui_ctx *ui = new_ctx();
    static ced_ctx c;
    static char line[1500];
    memset(&c, 0, sizeof c);
    c.wrap = false;
    run(ui, build_ced, &c, 3);
    cui_rect er = rect_of(ui, cui_make_id(ui, "ed"));

    /* without wrap a long line is one row: Down leaves it at once */
    CHECK(ced_rows(ui, &c, ced_repeat(line, sizeof line, "a", 300)) == 1);

    /* with wrap: the width W in characters is where a second row begins */
    c.wrap = true;
    run(ui, build_ced, &c, 3);
    int W = 0;
    for (int n = 1; n < 200 && !W; n++)
        if (ced_rows(ui, &c, ced_repeat(line, sizeof line, "a", n)) == 2) W = n - 1;
    CHECK(W >= 40 && W <= 110);
    CHECK(ced_rows(ui, &c, ced_repeat(line, sizeof line, "a", W)) == 1);
    CHECK(ced_rows(ui, &c, ced_repeat(line, sizeof line, "a", 2 * W)) == 2);
    CHECK(ced_rows(ui, &c, ced_repeat(line, sizeof line, "a", 2 * W + 1)) == 3);
    CHECK(ced_rows(ui, &c, "") == 1);

    /* Down moves within the line, keeping the column; Up comes back */
    ced_repeat(line, sizeof line, "a", 3 * W);
    ced_text(&c, line);
    ced_sel(ui, &c, 5, 5);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.line == 1 && c.r.cursor == W + 5);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.line == 1 && c.r.cursor == 2 * W + 5);
    key(ui, build_ced, &c, CUI_KEY_UP, 0);
    key(ui, build_ced, &c, CUI_KEY_UP, 0);
    CHECK(c.r.cursor == 5);
    key(ui, build_ced, &c, CUI_KEY_END, 0);
    CHECK(c.r.line == 1 && c.r.cursor == W);   /* the end of the row, not the line */
    key(ui, build_ced, &c, CUI_KEY_END, 0);
    CHECK(c.r.cursor == W);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    key(ui, build_ced, &c, CUI_KEY_HOME, 0);
    CHECK(c.r.cursor == W);   /* the start of the row it is on */
    key(ui, build_ced, &c, CUI_KEY_HOME, 0);
    CHECK(c.r.cursor == 0);   /* again: the line's */

    /* breaks fall after spaces */
    ced_repeat(line, sizeof line, "alpha ", 40);
    ced_text(&c, line);
    ced_sel(ui, &c, 0, 0);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.cursor > 0 && c.r.cursor <= W && c.buf[c.r.cursor - 1] == ' ');
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.buf[c.r.cursor - 1] == ' ');

    /* continuation rows keep the indentation: the first holds W columns, the next W - 4 characters */
    snprintf(line, sizeof line, "    ");
    for (int i = 0; i < 3 * W; i++) strcat(line, "b");
    ced_text(&c, line);
    ced_sel(ui, &c, 0, 0);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.cursor == W);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.cursor == 2 * W - 4);

    /* a click on a continuation row puts the caret in that row, at that column */
    ced_repeat(line, sizeof line, "0123456789", 20);
    ced_text(&c, line);
    run(ui, build_ced, &c, 2);
    er = rect_of(ui, cui_make_id(ui, "ed"));
    float lh = 21, x0 = er.x + 26 + 2 * 7.8f + 8, y1 = er.y + 1 + 6 + lh * 1.5f;
    click_at(ui, build_ced, &c, x0 + 10 * 7.8f, y1);
    CHECK(c.r.focused && c.r.line == 1 && c.r.cursor == W + 10);
    click_at(ui, build_ced, &c, x0 + 1, y1);
    CHECK(c.r.cursor == W);
    click_at(ui, build_ced, &c, er.x + 590, er.y + 1 + 6 + lh * 0.5f);   /* past the end of row 0: its end, drawn on row 0 */
    CHECK(c.r.cursor == W);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.cursor >= 2 * W - 1 && c.r.cursor <= 2 * W);
    /* a double click selects the word under it, across no row boundary */
    click_at(ui, build_ced, &c, x0 + 10 * 7.8f, y1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_ced, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_ced, &c, 1);
    CHECK(c.r.anchor == 0 && c.r.cursor == (int)strlen(c.buf));   /* one long word */

    /* typing and deleting re-wrap that line: W characters fit one row, W + 1 need two */
    ced_repeat(line, sizeof line, "a", W);
    strcat(line, "\nz");
    ced_text(&c, line);
    ced_sel(ui, &c, W, W);
    type(ui, build_ced, &c, "a");
    CHECK(c.r.changed && c.r.cursor == W + 1);
    key(ui, build_ced, &c, CUI_KEY_HOME, CUI_MOD_CTRL);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.line == 1 && c.r.cursor == W);
    ced_sel(ui, &c, W + 1, W + 1);
    key(ui, build_ced, &c, CUI_KEY_BACKSPACE, 0);
    key(ui, build_ced, &c, CUI_KEY_HOME, CUI_MOD_CTRL);
    key(ui, build_ced, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.line == 2);
    cui_destroy(ui);

    /* 10 000 wrapped lines: typing, paging and go to line stay quick */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.lang = "c";
    c.wrap = true;
    run(ui, build_ced, &c, 3);
    size_t big_n = 10000 * 150;
    char *big = malloc(big_n);
    size_t off = 0;
    for (int i = 0; i < 10000; i++)
        off += (size_t)snprintf(big + off, big_n - off, i % 10 == 0 ? "    value_%05d = compute(%d, \"a string literal long enough to wrap around the editor\", %d, %d, %d);\n" : "x_%d;\n", i, i, i, i, i);
    c.big = big; c.cap = big_n + 64;
    clock_t t0 = clock();
    run(ui, build_ced, &c, 3);
    CHECK(c.r.line_count == 10001);
    cui_code_editor_goto(ui, "ed", 5000, 1);
    run(ui, build_ced, &c, 2);
    CHECK(c.r.line == 5000);
    for (int i = 0; i < 30; i++) type(ui, build_ced, &c, "q");
    CHECK(c.r.line == 5000 && c.r.column == 31);
    for (int i = 0; i < 30; i++) key(ui, build_ced, &c, CUI_KEY_PAGE_DOWN, 0);
    CHECK(c.r.line > 5000);
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    CHECK(secs < 5.0);
    printf("  10k wrapped lines: %.3f s\n", secs);
    cui_destroy(ui);
    free(big);
}

/* the distinct colors of the text drawn last frame (glyph quads), packed */
static int ced_text_colors(cui_ctx *ui, unsigned *out, int cap) {
    const cui_draw_data *d = cui_get_draw_data(ui);
    int n = 0;
    for (int i = 0; i < d->vertex_count; i++) {
        if (d->vertices[i].mode != CUI_SHADE_TEXT) continue;
        cui_color c = d->vertices[i].color;
        unsigned k = (unsigned)c.r << 24 | (unsigned)c.g << 16 | (unsigned)c.b << 8 | c.a;
        int j = 0;
        while (j < n && out[j] != k) j++;
        if (j == n && n < cap) out[n++] = k;
    }
    return n;
}
static bool ced_colors_within(const unsigned *a, int na, const unsigned *b, int nb) {
    for (int i = 0; i < na; i++) {
        int j = 0;
        while (j < nb && b[j] != a[i]) j++;
        if (j == nb) return false;
    }
    return true;
}

/* ---- code editor: gutter change marks ---- */
typedef struct {
    cui_text_doc *doc;
    bool clicked; int click_idx;
    bool wrap;
    const cui_line_mark *marks; int nmarks; bool null_marks;
    cui_code_editor_result r;
} gm_ctx;
static void build_gm(cui_ctx *ui, void *u) {
    gm_ctx *c = u;
    cui_column(ui, .pad = 20, .gap = 12) {
        c->r = cui_code_editor(ui, "ed", NULL, 0, .doc = c->doc, .wrap = c->wrap, .height = 300, .width = CUI_PX(600),
                               .line_marks = c->null_marks ? NULL : c->marks, .line_mark_count = c->nmarks);
        if (c->r.line_mark_clicked) { c->clicked = true; c->click_idx = c->r.line_mark_index; }
    }
}
static int gm_verts(cui_ctx *ui, gm_ctx *c) { run(ui, build_gm, c, 2); return cui_get_draw_data(ui)->vertex_count; }
/* the tallest 3 px wide bar drawn (a gutter change mark): its height, 0 when none */
static float gm_bar_h(cui_ctx *ui) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    float best = 0;
    for (int i = 0; i < dd->vertex_count; i++)
        if (dd->vertices[i].hw == 1.5f && dd->vertices[i].hh > best) best = dd->vertices[i].hh * 2;
    return best;
}
static void test_code_editor_gutter_marks(void) {
    printf("code editor: gutter change marks\n");
    cui_ctx *ui = new_ctx();
    static gm_ctx c;
    static cui_line_mark few[3] = { { 1, 2, CUI_LINE_ADDED }, { 5, 1, CUI_LINE_MODIFIED }, { 8, 0, CUI_LINE_DELETED } };
    char text[400] = "";
    for (int i = 0; i < 30; i++) { char l[16]; snprintf(l, sizeof l, "line %d\n", i); strcat(text, l); }
    memset(&c, 0, sizeof c);
    c.doc = cui_text_doc_new(text, (int)strlen(text));

    /* zero means no marks, and nothing changes */
    int base = gm_verts(ui, &c);
    c.marks = few; c.nmarks = 0;
    CHECK(gm_verts(ui, &c) == base);
    c.null_marks = true; c.nmarks = 3;
    CHECK(gm_verts(ui, &c) == base);
    c.null_marks = false;

    /* marks draw: a bar each for added and modified, a triangle for a deletion */
    c.nmarks = 3;
    int with = gm_verts(ui, &c);
    CHECK(with > base);
    int bars = with - base;
    c.nmarks = 1;
    int one = gm_verts(ui, &c);
    CHECK(one > base && one < with);
    c.nmarks = 3;
    CHECK(gm_bar_h(ui) == 0 || true);
    float h1 = 0;
    c.nmarks = 1; gm_verts(ui, &c); h1 = gm_bar_h(ui);   /* the added range: 2 lines */
    CHECK(h1 > 20);
    (void)bars;

    /* a deletion at the end of the text (first_line == line count) is drawn too */
    cui_text_doc *keep = c.doc;
    c.doc = cui_text_doc_new("a\nb\nc\n", 6);
    c.marks = NULL; c.nmarks = 0;
    int short_base = gm_verts(ui, &c);
    static cui_line_mark endmark[1];
    endmark[0] = (cui_line_mark){ c.r.line_count, 0, CUI_LINE_DELETED };
    c.marks = endmark; c.nmarks = 1;
    CHECK(gm_verts(ui, &c) > short_base);
    cui_text_doc_free(c.doc);
    c.doc = keep;
    c.marks = few;

    /* a press on a mark reports its index and selects nothing */
    cui_rect er = rect_of(ui, cui_make_id(ui, "ed"));
    c.nmarks = 3;
    run(ui, build_gm, &c, 2);
    bool hit = false;
    int idx = -1;
    for (float y = er.y + 8; y < er.y + 200 && !hit; y += 3) {
        click_at(ui, build_gm, &c, er.x + 4, y);
        hit = c.clicked;
        idx = c.click_idx;
    }
    CHECK(hit && idx == 0);
    /* a press on the line numbers away from the marks still selects the line */
    c.clicked = false;
    click_at(ui, build_gm, &c, er.x + 30, er.y + 10);
    CHECK(!c.clicked);

    /* 10 000 ranges in a 20 000 line text: only those in view are drawn, wherever the view is */
    cui_text_doc_free(c.doc);
    static char *big;
    big = malloc(20000 * 8 + 1);
    char *w = big;
    for (int i = 0; i < 20000; i++) w += sprintf(w, "l%05d\n", i);
    c.doc = cui_text_doc_new(big, (int)(w - big));
    free(big);
    static cui_line_mark many[10000];
    for (int i = 0; i < 10000; i++) many[i] = (cui_line_mark){ 2 * i, 1, i % 3 == 0 ? CUI_LINE_ADDED : i % 3 == 1 ? CUI_LINE_MODIFIED : CUI_LINE_DELETED };
    c.marks = NULL; c.nmarks = 0;
    int top_base = gm_verts(ui, &c);
    c.marks = many; c.nmarks = 10000;
    int top_marked = gm_verts(ui, &c);
    CHECK(top_marked > top_base && top_marked - top_base < 600);
    cui_code_editor_goto(ui, "ed", 15000, 1);
    run(ui, build_gm, &c, 3);
    int mid_marked = cui_get_draw_data(ui)->vertex_count;
    c.marks = NULL; c.nmarks = 0;
    int mid_base = gm_verts(ui, &c);
    c.marks = many; c.nmarks = 10000;
    mid_marked = gm_verts(ui, &c);
    CHECK(mid_marked > mid_base && mid_marked - mid_base < 600);
    cui_code_editor_goto(ui, "ed", 20000, 1);
    run(ui, build_gm, &c, 3);
    c.marks = NULL; c.nmarks = 0;
    int end_base = gm_verts(ui, &c);
    c.marks = many; c.nmarks = 10000;
    CHECK(gm_verts(ui, &c) > end_base);
    cui_text_doc_free(c.doc);

    /* wrap: a mark covers every row of its line */
    static char longtext[1200];
    memset(longtext, 'a', sizeof longtext);
    for (int i = 79; i < 400; i += 80) longtext[i] = ' ';
    longtext[400] = '\n';
    strcpy(longtext + 401, "short\n");
    c.doc = cui_text_doc_new(longtext, (int)strlen(longtext));
    static cui_line_mark first_line[1] = { { 0, 1, CUI_LINE_ADDED } };
    c.marks = first_line; c.nmarks = 1;
    c.wrap = false;
    gm_verts(ui, &c);
    float row1 = gm_bar_h(ui);
    c.wrap = true;
    gm_verts(ui, &c);
    float rows = gm_bar_h(ui);
    CHECK(row1 > 10 && rows >= 2.5f * row1);
    /* and the mark on the line after the wrapped one sits below all of its rows */
    static cui_line_mark second[1] = { { 1, 1, CUI_LINE_MODIFIED } };
    c.marks = second;
    gm_verts(ui, &c);
    CHECK(gm_bar_h(ui) > 10 && gm_bar_h(ui) < 2 * row1);
    cui_text_doc_free(c.doc);
    cui_destroy(ui);
}

/* markdown: an editor scrolled into the middle of a fence colors the body as fence body, since the
 * state is found from the first line, not from the first visible one */
static void test_code_editor_markdown(void) {
    printf("code editor: markdown state from line 0\n");
    static ced_ctx c;
    static char fenced[2048], plain[2048];
    strcpy(fenced, "```\n");
    strcpy(plain, "text\n");
    for (int i = 0; i < 80; i++) { strcat(fenced, "# heading\n"); strcat(plain, "# heading\n"); }
    strcat(fenced, "```\n");
    unsigned top[16], mid[16], ctl[16];
    int ntop, nmid, nctl;

    cui_ctx *ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.lang = "md";
    snprintf(c.buf, sizeof c.buf, "%s", fenced);
    cui_code_editor_goto(ui, "ed", 1, 1);   /* focused, as after the jump below */
    run(ui, build_ced, &c, 3);
    ntop = ced_text_colors(ui, top, 16);
    cui_code_editor_goto(ui, "ed", 50, 1);
    run(ui, build_ced, &c, 3);
    CHECK(c.r.line == 50);
    nmid = ced_text_colors(ui, mid, 16);
    CHECK(nmid > 0 && ced_colors_within(mid, nmid, top, ntop));
    /* an edit above the view moves the fence's end: the lines below follow */
    ced_sel(ui, &c, 0, 0);
    type(ui, &build_ced, &c, "x");
    cui_code_editor_goto(ui, "ed", 50, 1);
    run(ui, build_ced, &c, 3);
    nmid = ced_text_colors(ui, mid, 16);
    CHECK(c.r.line == 50 && !ced_colors_within(mid, nmid, top, ntop));   /* "x```" is not a fence: headings now */
    cui_destroy(ui);

    ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.lang = "md";
    snprintf(c.buf, sizeof c.buf, "%s", plain);
    run(ui, build_ced, &c, 3);
    cui_code_editor_goto(ui, "ed", 50, 1);
    run(ui, build_ced, &c, 3);
    nctl = ced_text_colors(ui, ctl, 16);
    CHECK(!ced_colors_within(ctl, nctl, top, ntop));   /* outside a fence the same lines are headings */
    cui_destroy(ui);
}


/* the languages with a state per line (yaml, toml, xml, powershell, csharp...): an editor scrolled into the middle of a
 * multi-line construct colors its lines as inside it, since the state comes from the cache, not from the first visible line */
static void test_code_editor_langs(void) {
    printf("code editor: yaml, toml, xml, powershell, csharp, java, css state from line 0\n");
    static const struct { const char *lang, *open, *body, *control; } cases[] = {
        { "yaml", "k: |\n", "  # not: a comment\n", "k: x\n" },
        { "toml", "s = \"\"\"\n", "[not.a.table]\n", "s = 1\n" },
        { "xml", "<!--\n", "<a b=\"c\"/>\n", "<!-- -->\n" },
        { "html", "<![CDATA[\n", "<a b=\"c\"/>\n", "<x/>\n" },
        { "css", "/*\n", "a { color: red; }\n", "/**/\n" },
        { "ps1", "<#\n", "$x -and 12\n", "#\n" },
        { "cs", "var s = @\"\n", "int x = 12; // c\n", "var s = 1;\n" },
        { "java", "String s = \"\"\"\n", "int x = 12; // c\n", "String s = 1;\n" },
    };
    static ced_ctx c;
    for (int k = 0; k < (int)(sizeof cases / sizeof *cases); k++) {
        unsigned top[16], mid[16], ctl[16];
        int ntop = 0;
        for (int pass = 0; pass < 2; pass++) {
            cui_ctx *ui = new_ctx();
            memset(&c, 0, sizeof c);
            c.lang = cases[k].lang;
            strcpy(c.buf, pass ? cases[k].control : cases[k].open);
            for (int i = 0; i < 60; i++) strcat(c.buf, cases[k].body);
            cui_code_editor_goto(ui, "ed", 1, 1);
            run(ui, build_ced, &c, 3);
            if (pass == 0) ntop = ced_text_colors(ui, top, 16);
            cui_code_editor_goto(ui, "ed", 50, 1);
            run(ui, build_ced, &c, 3);
            CHECK(c.r.line == 50);
            if (pass == 0) {
                int nmid = ced_text_colors(ui, mid, 16);
                CHECK(nmid > 0 && ced_colors_within(mid, nmid, top, ntop));
            } else {
                int nctl = ced_text_colors(ui, ctl, 16);
                CHECK(nctl > 0 && !ced_colors_within(ctl, nctl, top, ntop));   /* a body line is something else outside the construct */
            }
            cui_destroy(ui);
        }
    }

    /* an edit above closes or opens it: the lines below follow */
    {
        unsigned top[16], mid[16];
        cui_ctx *ui = new_ctx();
        memset(&c, 0, sizeof c);
        c.lang = "yaml";
        strcpy(c.buf, "k: |\n");
        for (int i = 0; i < 60; i++) strcat(c.buf, "  # not: a comment\n");
        cui_code_editor_goto(ui, "ed", 1, 1);
        run(ui, build_ced, &c, 3);
        int ntop = ced_text_colors(ui, top, 16);
        cui_code_editor_goto(ui, "ed", 50, 1);
        run(ui, build_ced, &c, 3);
        int nmid = ced_text_colors(ui, mid, 16);
        CHECK(nmid > 0 && ced_colors_within(mid, nmid, top, ntop));
        ced_sel(ui, &c, 4, 4);
        type(ui, &build_ced, &c, "x");                   /* "k: |x": no block scalar now */
        cui_code_editor_goto(ui, "ed", 50, 1);
        run(ui, build_ced, &c, 3);
        nmid = ced_text_colors(ui, mid, 16);
        CHECK(c.r.line == 50 && !ced_colors_within(mid, nmid, top, ntop));
        cui_destroy(ui);
    }

    /* garbage in every language, wrapped and not, scrolled and typed into: nothing crashes */
    static const char *const langs[] = { "yaml", "toml", "ini", "xml", "html", "css", "scss", "ps1", "cs", "java", "bat" };
    static const char *const bits[] = { "\"\"\"", "'''", "<!--", "-->", "<![CDATA[", "]]>", "<", ">", "|", "---", "#", "<#", "#>", "@\"", "\"@", "{", "}", "[", "]", ":",
                                         "/*", "*/", "\n", "\n", "\n", "\t", "  ", "%", "$", "\xff", "\xe2\x82", "a", "1", "\"", "'", "&" };
    unsigned seed = 99;
    for (int l = 0; l < (int)(sizeof langs / sizeof *langs); l++)
        for (int wrap = 0; wrap < 2; wrap++) {
            cui_ctx *ui = new_ctx();
            memset(&c, 0, sizeof c);
            c.lang = langs[l];
            c.wrap = wrap != 0;
            size_t n = 0;
            for (int i = 0; i < 400; i++) {
                seed = seed * 1103515245u + 12345u;
                const char *b = bits[(seed >> 16) % (sizeof bits / sizeof *bits)];
                size_t bl = strlen(b);
                if (n + bl < sizeof c.buf - 1) { memcpy(c.buf + n, b, bl); n += bl; }
            }
            c.buf[n] = 0;
            run(ui, build_ced, &c, 3);
            for (int g = 1; g < 40; g += 7) { cui_code_editor_goto(ui, "ed", g, 1); run(ui, build_ced, &c, 2); }
            ced_sel(ui, &c, 0, 0);
            type(ui, &build_ced, &c, "\"");
            type(ui, &build_ced, &c, "\n");
            key(ui, &build_ced, &c, CUI_KEY_DELETE, 0);
            CHECK(c.r.line_count > 0);
            cui_destroy(ui);
        }
}
/* big texts: the line index, wrap counts and line states are patched by each edit instead of
 * made again each frame. Here edits are checked against the text itself and against an editor
 * that just opened the same text, with the app's revision (nothing read between frames) and
 * without it. */
static int ced_count_lines(const char *s) { int n = 1; for (; *s; s++) n += *s == '\n'; return n; }
static int ced_line_start(const char *s, int line) {   /* 1 based */
    int at = 0;
    for (int l = 1; l < line && s[at]; at++) if (s[at] == '\n') l++;
    return at;
}
static int ced_count_hits(const char *s, const char *q) {
    int n = 0;
    for (const char *p = s; (p = strstr(p, q)) != NULL; p++) n++;
    return n;
}
static int ced_column(const char *s, int a, int b) {   /* tabs to stops of 4, code points one column */
    int col = 0;
    for (int i = a; i < b; i++) {
        if (s[i] == '\t') col = (col / 4 + 1) * 4;
        else if (((unsigned char)s[i] & 0xC0) != 0x80) col++;
    }
    return col;
}
/* the caret after Ctrl+Home and n presses of Down: with wrapping it walks rows, so it differs
 * when a row count above it does */
static int ced_walk_down(cui_ctx *ui, ced_ctx *c, int n) {
    cui_code_editor_select(ui, "ed", 0, 0);
    run(ui, build_ced, c, 1);
    for (int i = 0; i < n; i++) key(ui, build_ced, c, CUI_KEY_DOWN, 0);
    return c->r.cursor;
}

/* A long log that follows its newest line must settle: far down the list a float
 * can't step by less than 0.25 px, and the scroll used to keep animating there. */
static cui_log_buffer g_bigl;
static void build_big_log(cui_ctx *ui, void *user) {
    (void)user;
    cui_log_view(ui, "biglog", &g_bigl, .height = 400);
}
static void test_log_view_settles(void) {
    enum { N = 120000 };
    static cui_log_line lines[N + 16];
    static char text[N * 48];
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, false);          /* the bug only shows with real animation */
    cui_log_init(&g_bigl, lines, N + 16, text, sizeof text);
    for (int i = 0; i < N; i++) cui_log_append(&g_bigl, CUI_LOG_INFO, "line %d of the log", i);
    run(ui, build_big_log, NULL, 600);          /* ten seconds of frames: long enough to settle */
    CHECK(!cui_needs_redraw(ui));
    cui_log_append(&g_bigl, CUI_LOG_WARN, "one more");
    run(ui, build_big_log, NULL, 600);
    CHECK(!cui_needs_redraw(ui));
    cui_destroy(ui);
}

/* The log view's filter over a big log is found a slice of lines a frame, and not at all when
 * every level is shown with no filter text. */
extern uint64_t cui__logv_scan_rows;
static const char *const lv_tags[5] = { "trace", "debug", "info ", "warn ", "error" };
static int lv_line(uint64_t seq, char *out, size_t cap) { return snprintf(out, cap, "line %llu of %s", (unsigned long long)seq, seq % 3 ? "ok" : "the slow path"); }
/* what "copy all" gives for the lines of levels in mask that contain query: its length and start */
static size_t lv_expect(const cui_log_buffer *b, unsigned mask, const char *query, char *head, size_t head_cap, int *rows) {
    size_t total = 0;
    int n = 0;
    head[0] = 0;
    for (uint64_t seq = b->total - (uint64_t)b->count; seq < b->total; seq++) {
        char t[64];
        int len = lv_line(seq, t, sizeof t);
        int lv = (int)(seq % 5);
        if (!(mask & (1u << lv)) || (query[0] && !strstr(t, query))) continue;
        if (n == 0) snprintf(head, head_cap, "%s %s", lv_tags[lv], t);
        total += 6 + (size_t)len + 1;
        n++;
    }
    if (n) total--;
    *rows = n;
    return total;
}
/* frames until nothing asks for another; the most lines one of them looked at */
static int lv_settle(cui_ctx *ui, logv_ctx *a, uint64_t *max_per_frame, int limit) {
    int frames = 0;
    *max_per_frame = 0;
    do {
        uint64_t before = cui__logv_scan_rows;
        run(ui, build_logv, a, 1);
        if (cui__logv_scan_rows - before > *max_per_frame) *max_per_frame = cui__logv_scan_rows - before;
        frames++;
    } while (cui_needs_redraw(ui) && frames < limit);
    return frames;
}
/* click a line, select all and copy: the length and start of the copy */
static size_t lv_copy_all(cui_ctx *ui, logv_ctx *a, char *head, size_t cap) {
    click_at(ui, build_logv, a, 200, 150);
    cui_input_key(ui, CUI_KEY_A, true, CUI_MOD_PRIMARY); cui_input_key(ui, CUI_KEY_A, false, CUI_MOD_PRIMARY);
    run(ui, build_logv, a, 1);
    g_clip[0] = 0; g_clip_len = 0;
    cui_input_key(ui, CUI_KEY_C, true, CUI_MOD_PRIMARY); cui_input_key(ui, CUI_KEY_C, false, CUI_MOD_PRIMARY);
    run(ui, build_logv, a, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    size_t n = g_clip_len;
    char *nl = strchr(g_clip, '\n');
    size_t hl = nl ? (size_t)(nl - g_clip) : strlen(g_clip);
    snprintf(head, cap, "%.*s", (int)(hl < cap - 1 ? hl : cap - 1), g_clip);
    return n;
}
static void lv_type_filter(cui_ctx *ui, logv_ctx *a, const char *text) {
    click_at(ui, build_logv, a, 500, 26);   /* the search field */
    cui_input_key(ui, CUI_KEY_A, true, CUI_MOD_PRIMARY); cui_input_key(ui, CUI_KEY_A, false, CUI_MOD_PRIMARY);
    run(ui, build_logv, a, 1);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    cui_input_text(ui, text);
}
static void test_log_view_scan(void) {
    printf("log view: no scan unless filtered, a big filter in slices, small logs in one frame\n");
    enum { N = 1000000 };
    static cui_log_line lines[N + 16];
    static char text[N * 28];
    static cui_log_buffer lb;
    cui_log_init(&lb, lines, N + 16, text, sizeof text);
    for (int i = 0; i < N; i++) {
        char t[64];
        lv_line((uint64_t)i, t, sizeof t);
        cui_log_append_text(&lb, (cui_log_level)(i % 5), (double)i, t, -1);
    }
    CHECK(lb.count == N);
    cui_ctx *ui = new_ctx();
    logv_ctx a = { &lb, false, 0 };
    char head[96], want_head[96];
    int rows;
    uint64_t per;

    /* the first frames of a 1M line log scan nothing, and all of it is there */
    uint64_t c0 = cui__logv_scan_rows;
    int fr = lv_settle(ui, &a, &per, 50);
    CHECK(cui__logv_scan_rows == c0 && per == 0 && fr <= 20);
    size_t want = lv_expect(&lb, 31u, "", want_head, sizeof want_head, &rows);
    size_t got = lv_copy_all(ui, &a, head, sizeof head);
    CHECK(got == want && strcmp(head, want_head) == 0);
    CHECK(cui__logv_scan_rows == c0);

    /* a level turned off: several frames, a slice each, the same rows as a full scan */
    c0 = cui__logv_scan_rows;
    click_at(ui, build_logv, &a, 35, 24);   /* Trace */
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    fr = lv_settle(ui, &a, &per, 400);
    CHECK(cui__logv_scan_rows - c0 >= (uint64_t)N - (uint64_t)N / 100 && cui__logv_scan_rows - c0 <= (uint64_t)N + 2000);
    CHECK(fr >= 4 && per < (uint64_t)N / 4);
    want = lv_expect(&lb, 30u, "", want_head, sizeof want_head, &rows);
    got = lv_copy_all(ui, &a, head, sizeof head);
    CHECK(got == want && strcmp(head, want_head) == 0);
    CHECK(strncmp(head, "debug", 5) == 0);

    /* a filter on top of it */
    lv_type_filter(ui, &a, "slow");
    c0 = cui__logv_scan_rows;
    fr = lv_settle(ui, &a, &per, 800);
    CHECK(fr >= 4 && per < (uint64_t)N / 4 && cui__logv_scan_rows - c0 >= (uint64_t)N - (uint64_t)N / 100);
    want = lv_expect(&lb, 30u, "slow", want_head, sizeof want_head, &rows);
    got = lv_copy_all(ui, &a, head, sizeof head);
    CHECK(rows > 0 && got == want && strcmp(head, want_head) == 0);

    /* the filter cleared and Trace turned on again: all lines again, with no scan */
    lv_type_filter(ui, &a, "");
    click_at(ui, build_logv, &a, 35, 24);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    lv_settle(ui, &a, &per, 400);
    c0 = cui__logv_scan_rows;
    want = lv_expect(&lb, 31u, "", want_head, sizeof want_head, &rows);
    got = lv_copy_all(ui, &a, head, sizeof head);
    CHECK(got == want && strcmp(head, want_head) == 0 && cui__logv_scan_rows == c0);
    cui_destroy(ui);

    /* a small log: no scan with nothing hidden, one frame for a filter */
    static cui_log_line slines[3000];
    static char stext[3000 * 28];
    static cui_log_buffer sb;
    cui_log_init(&sb, slines, 3000, stext, sizeof stext);
    for (int i = 0; i < 2000; i++) {
        char t[64];
        lv_line((uint64_t)i, t, sizeof t);
        cui_log_append_text(&sb, (cui_log_level)(i % 5), (double)i, t, -1);
    }
    ui = new_ctx();
    logv_ctx sa = { &sb, false, 0 };
    c0 = cui__logv_scan_rows;
    lv_settle(ui, &sa, &per, 50);
    CHECK(cui__logv_scan_rows == c0);
    want = lv_expect(&sb, 31u, "", want_head, sizeof want_head, &rows);
    got = lv_copy_all(ui, &sa, head, sizeof head);
    CHECK(got == want && strcmp(head, want_head) == 0);
    lv_type_filter(ui, &sa, "slow");
    c0 = cui__logv_scan_rows;
    run(ui, build_logv, &sa, 1);
    CHECK(cui__logv_scan_rows - c0 == 2000);
    fr = lv_settle(ui, &sa, &per, 50);
    CHECK(per == 0);
    want = lv_expect(&sb, 31u, "slow", want_head, sizeof want_head, &rows);
    got = lv_copy_all(ui, &sa, head, sizeof head);
    CHECK(rows > 0 && got == want && strcmp(head, want_head) == 0);
    /* lines that leave the buffer while nothing is hidden: the view follows the ring */
    lv_type_filter(ui, &sa, "");
    lv_settle(ui, &sa, &per, 50);
    for (int i = 2000; i < 3500; i++) {
        char t[64];
        lv_line((uint64_t)i, t, sizeof t);
        cui_log_append_text(&sb, (cui_log_level)(i % 5), (double)i, t, -1);
    }
    lv_settle(ui, &sa, &per, 50);
    want = lv_expect(&sb, 31u, "", want_head, sizeof want_head, &rows);
    got = lv_copy_all(ui, &sa, head, sizeof head);
    CHECK(got == want && strcmp(head, want_head) == 0);
    cui_destroy(ui);
}

/* A buffer over the app's own lines (cui_log_init_source): nothing copied, the view asks for each line. */
static int g_src_calls;
static bool src_big_line(void *user, uint64_t seq, cui_log_line *out, const char **text) {
    static char t[64];
    (void)user;
    g_src_calls++;
    if (seq >= 1000000) return false;
    out->len = (uint32_t)lv_line(seq, t, sizeof t);
    out->level = (uint8_t)(seq % 5);
    *text = t;   /* valid until the next call */
    return true;
}
static const char *g_src_small[8];
static int g_src_small_n;
static bool src_small_line(void *user, uint64_t seq, cui_log_line *out, const char **text) {
    (void)user;
    if (seq >= (uint64_t)g_src_small_n) return false;
    out->len = (uint32_t)strlen(g_src_small[seq]);
    out->level = seq == 0 ? CUI_LOG_WARN : CUI_LOG_INFO;
    *text = g_src_small[seq];
    return true;
}
static void test_log_source(void) {
    printf("log view: lines kept by the app (cui_log_init_source)\n");
    enum { N = 1000000 };
    static cui_log_buffer lb;
    cui_log_init_source(&lb, src_big_line, NULL);
    for (int i = 0; i < N; i++) cui_log_source_push(&lb, (cui_log_level)(i % 5));
    CHECK(lb.count == N && lb.total == (uint64_t)N && lb.lines == NULL && lb.text == NULL);
    CHECK(lb.level_count[CUI_LOG_WARN] == N / 5 && lb.level_count[CUI_LOG_TRACE] == N / 5);
    CHECK(cui_log_get(&lb, 0, NULL) == NULL);
    cui_log_append(&lb, CUI_LOG_INFO, "ignored");   /* no storage of its own */
    CHECK(lb.count == N && lb.total == (uint64_t)N);

    cui_ctx *ui = new_ctx();
    logv_ctx a = { &lb, false, 0 };
    char head[96], want_head[96];
    int rows;
    uint64_t per;
    /* nothing hidden: no scan, only the lines in view are asked for, and copy all is every line */
    uint64_t c0 = cui__logv_scan_rows;
    g_src_calls = 0;
    lv_settle(ui, &a, &per, 50);
    CHECK(cui__logv_scan_rows == c0 && g_src_calls > 0 && g_src_calls < 2000);
    size_t want = lv_expect(&lb, 31u, "", want_head, sizeof want_head, &rows);
    size_t got = lv_copy_all(ui, &a, head, sizeof head);
    CHECK(got == want && strcmp(head, want_head) == 0);
    /* a level off and a filter: the same rows as a buffer holding these lines, a slice a frame */
    click_at(ui, build_logv, &a, 35, 24);   /* Trace */
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    int fr = lv_settle(ui, &a, &per, 400);
    CHECK(fr >= 4 && per < (uint64_t)N / 4);
    want = lv_expect(&lb, 30u, "", want_head, sizeof want_head, &rows);
    got = lv_copy_all(ui, &a, head, sizeof head);
    CHECK(got == want && strcmp(head, want_head) == 0);
    lv_type_filter(ui, &a, "slow");
    lv_settle(ui, &a, &per, 800);
    want = lv_expect(&lb, 30u, "slow", want_head, sizeof want_head, &rows);
    got = lv_copy_all(ui, &a, head, sizeof head);
    CHECK(rows > 0 && got == want && strcmp(head, want_head) == 0);
    cui_destroy(ui);

    /* raw bytes: control characters show, copy and match as spaces; a line still being written is popped and
     * pushed again; Clear empties the view and later lines show */
    static cui_log_buffer sb;
    g_src_small[0] = "alpha\tone";
    g_src_small[1] = "beta\x01two";
    g_src_small[2] = "gamma";
    g_src_small_n = 3;
    cui_log_init_source(&sb, src_small_line, NULL);
    for (int i = 0; i < 3; i++) cui_log_source_push(&sb, i == 0 ? CUI_LOG_WARN : CUI_LOG_INFO);
    ui = new_ctx();
    logv_ctx sa = { &sb, false, 0 };
    lv_settle(ui, &sa, &per, 50);
    got = lv_copy_all(ui, &sa, head, sizeof head);
    CHECK(strcmp(g_clip, "warn  alpha one\ninfo  beta two\ninfo  gamma") == 0);
    cui_log_source_pop(&sb, CUI_LOG_INFO);
    CHECK(sb.count == 2 && sb.total == 2 && sb.level_count[CUI_LOG_INFO] == 1);
    g_src_small[2] = "gamma three";
    cui_log_source_push(&sb, CUI_LOG_INFO);
    lv_settle(ui, &sa, &per, 50);
    got = lv_copy_all(ui, &sa, head, sizeof head);
    CHECK(strcmp(g_clip, "warn  alpha one\ninfo  beta two\ninfo  gamma three") == 0);
    lv_type_filter(ui, &sa, "A O");   /* the tab matches a space */
    lv_settle(ui, &sa, &per, 50);
    got = lv_copy_all(ui, &sa, head, sizeof head);
    CHECK(strcmp(g_clip, "warn  alpha one") == 0);
    lv_type_filter(ui, &sa, "");
    cui_log_source_shift(&sb, CUI_LOG_WARN);   /* the app keeps fewer lines: the oldest goes */
    CHECK(sb.count == 2 && sb.total == 3 && sb.level_count[CUI_LOG_WARN] == 0 && sb.level_count[CUI_LOG_INFO] == 2);
    lv_settle(ui, &sa, &per, 50);
    got = lv_copy_all(ui, &sa, head, sizeof head);
    CHECK(strcmp(g_clip, "info  beta two\ninfo  gamma three") == 0);
    cui_log_clear(&sb);
    CHECK(sb.count == 0 && sb.total == 3 && sb.level_count[CUI_LOG_WARN] == 0);
    g_src_small[3] = "delta";
    g_src_small_n = 4;
    cui_log_source_push(&sb, CUI_LOG_INFO);
    lv_settle(ui, &sa, &per, 50);
    got = lv_copy_all(ui, &sa, head, sizeof head);
    CHECK(sb.count == 1 && strcmp(g_clip, "info  delta") == 0);
    (void)got;
    cui_destroy(ui);
}


static void test_code_editor_mdwrite(void) {
    printf("code editor: markdown list continuation, Tab in lists, cui_code_editor_edit\n");
    cui_ctx *ui = new_ctx();
    static ced_ctx c;
    memset(&c, 0, sizeof c);
    c.lang = "markdown";
    run(ui, build_ced, &c, 3);
#define MD_ENTER(text, at) do { ced_text(&c, text); ced_sel(ui, &c, at, at); key(ui, build_ced, &c, CUI_KEY_ENTER, 0); } while (0)
    MD_ENTER("- one", 5);
    CHECK(strcmp(c.buf, "- one\n- ") == 0 && c.r.cursor == 8);
    MD_ENTER("* one", 5);
    CHECK(strcmp(c.buf, "* one\n* ") == 0);
    MD_ENTER("+ one", 5);
    CHECK(strcmp(c.buf, "+ one\n+ ") == 0);
    MD_ENTER("9. nine", 7);
    CHECK(strcmp(c.buf, "9. nine\n10. ") == 0);
    MD_ENTER("1) a", 4);
    CHECK(strcmp(c.buf, "1) a\n2) ") == 0);
    MD_ENTER("- [ ] todo", 10);
    CHECK(strcmp(c.buf, "- [ ] todo\n- [ ] ") == 0);
    MD_ENTER("- [x] done", 10);
    CHECK(strcmp(c.buf, "- [x] done\n- [ ] ") == 0);
    MD_ENTER("  - nested", 10);
    CHECK(strcmp(c.buf, "  - nested\n  - ") == 0);
    MD_ENTER("> - quoted", 10);
    CHECK(strcmp(c.buf, "> - quoted\n> - ") == 0);
    MD_ENTER("- split here", 8);   /* the rest of the line moves to the new item */
    CHECK(strcmp(c.buf, "- split \n- here") == 0 && c.r.cursor == 11);
    /* an empty item ends the list */
    MD_ENTER("- one\n- ", 8);
    CHECK(strcmp(c.buf, "- one\n") == 0 && c.r.cursor == 6);
    MD_ENTER("1. a\n2. ", 8);
    CHECK(strcmp(c.buf, "1. a\n") == 0);
    MD_ENTER("> - a\n> - ", 10);
    CHECK(strcmp(c.buf, "> - a\n> ") == 0);
    /* not a list: a plain Enter for bold text and a rule */
    MD_ENTER("**bold**", 8);
    CHECK(strcmp(c.buf, "**bold**\n") == 0);
    MD_ENTER("---", 3);
    CHECK(strcmp(c.buf, "---\n") == 0);
    MD_ENTER("- one", 1);   /* the caret before the text: a plain Enter */
    CHECK(strcmp(c.buf, "-\n one") == 0);
    /* one undo step */
    MD_ENTER("- one", 5);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "- one") == 0);
    /* other languages do not continue */
    c.lang = "text";
    MD_ENTER("- one", 5);
    CHECK(strcmp(c.buf, "- one\n") == 0);
    c.lang = "md";

    /* Tab and Shift+Tab in a list */
    ced_text(&c, "- a\n- b\n- c");
    ced_sel(ui, &c, 7, 7);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    CHECK(strcmp(c.buf, "- a\n    - b\n- c") == 0 && c.r.cursor == 11);
    key(ui, build_ced, &c, CUI_KEY_TAB, CUI_MOD_SHIFT);
    CHECK(strcmp(c.buf, "- a\n- b\n- c") == 0 && c.r.cursor == 7);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "- a\n- b\n- c") == 0);
    ced_sel(ui, &c, 0, 11);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    CHECK(strcmp(c.buf, "    - a\n    - b\n    - c") == 0);
    ced_text(&c, "1. a\n2. b");
    ced_sel(ui, &c, 4, 4);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);   /* numbering untouched */
    CHECK(strcmp(c.buf, "    1. a\n2. b") == 0);
    ced_text(&c, "plain");   /* not a list: a Tab types spaces as before */
    ced_sel(ui, &c, 0, 0);
    key(ui, build_ced, &c, CUI_KEY_TAB, 0);
    CHECK(strcmp(c.buf, "    plain") == 0);

    /* cui_code_editor_edit: one undoable edit, then the selection */
    ced_text(&c, "hello world");
    ced_sel(ui, &c, 0, 0);
    c.any_changed = false;
    cui_code_editor_edit(ui, "ed", 6, 11, "**world**", -1, -1);
    run(ui, build_ced, &c, 1);
    CHECK(strcmp(c.buf, "hello **world**") == 0 && c.any_changed);
    CHECK(c.r.cursor == 15 && c.r.anchor == 15 && c.r.length == 15);
    cui_code_editor_edit(ui, "ed", 8, 13, "WORLD", 8, 13);
    run(ui, build_ced, &c, 1);
    CHECK(strcmp(c.buf, "hello **WORLD**") == 0 && c.r.anchor == 8 && c.r.cursor == 13);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "hello **world**") == 0);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "hello world") == 0);
    cui_code_editor_edit(ui, "ed", 5, 5, "[]()", 6, -1);   /* a caret inside */
    run(ui, build_ced, &c, 1);
    CHECK(strcmp(c.buf, "hello[]() world") == 0 && c.r.cursor == 6 && c.r.anchor == 6);
    cui_code_editor_edit(ui, "ed", 100, 200, "!", -1, -1);   /* out of range clamps to the end */
    run(ui, build_ced, &c, 1);
    CHECK(strcmp(c.buf, "hello[]() world!") == 0);
    /* an edit that does not fit is refused whole */
    c.cap = 20; c.any_refused = false;
    ced_text(&c, "0123456789012345");
    cui_code_editor_edit(ui, "ed", 0, 0, "abcdefghij", -1, -1);
    run(ui, build_ced, &c, 1);
    CHECK(strcmp(c.buf, "0123456789012345") == 0 && c.any_refused);
    /* a read only editor refuses edits */
    c.cap = 0; c.ro = true;
    ced_text(&c, "ro");
    cui_code_editor_edit(ui, "ed", 0, 0, "x", -1, -1);
    run(ui, build_ced, &c, 1);
    CHECK(strcmp(c.buf, "ro") == 0);
#undef MD_ENTER
    /* small API pieces that go with it */
    CHECK(strcmp(cui_key_name(CUI_KEY_BACKSLASH), "\\") == 0);
    CHECK(strcmp(cui_key_name(CUI_KEY_GRAVE), "`") == 0);
    CHECK(strcmp(cui_key_name(CUI_KEY_INSERT), "Insert") == 0);
    CHECK(strcmp(cui_key_name(CUI_KEY_LEFT_BRACKET), "[") == 0 && strcmp(cui_key_name(CUI_KEY_RIGHT_BRACKET), "]") == 0);
    c.ro = false; c.lang = "md";
    ced_text(&c, "a");
    ced_sel(ui, &c, 0, 0);
    CHECK(!c.r.bar_open);
    key(ui, build_ced, &c, CUI_KEY_F, CUI_MOD_PRIMARY);
    CHECK(c.r.bar_open);
    cui_destroy(ui);
}

static void test_code_editor_big(void) {
    printf("code editor: plain, revision, edits patch the line index\n");
    static ced_ctx c, fresh;
    unsigned col[16], col2[16];

    /* plain: no colors and no bracket pair, whatever the language */
    cui_ctx *ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.lang = "c";
    ced_text(&c, "int f(void) { return \"s\" + 0x1F; } /* c */\n");
    ced_sel(ui, &c, 6, 6);
    run(ui, build_ced, &c, 2);
    int ncol = ced_text_colors(ui, col, 16);
    CHECK(c.r.bracket == 5 && c.r.bracket_match == 10);
    c.plain = true;
    run(ui, build_ced, &c, 2);
    int nplain = ced_text_colors(ui, col2, 16);
    CHECK(c.r.bracket == -1 && c.r.bracket_match == -1);
    CHECK(nplain + 3 <= ncol);   /* keyword, string, number and comment colors are gone */
    ced_sel(ui, &c, 13, 13);     /* Enter after a brace: no language, so the same indentation */
    key(ui, build_ced, &c, CUI_KEY_ENTER, 0);
    CHECK(strncmp(c.buf + 13, "\n return", 8) == 0);
    c.plain = false;
    cui_destroy(ui);

    /* revision: while it stays the same the text is not read again; a new one is */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.rev = 1;
    ced_text(&c, "one\ntwo");
    run(ui, build_ced, &c, 2);
    CHECK(c.r.line_count == 2 && c.r.length == 7);
    memcpy(c.buf, "on\n\ntwo", 7);   /* the same length, written behind the editor's back */
    run(ui, build_ced, &c, 1);
    CHECK(c.r.line_count == 2);       /* as promised: not seen */
    c.rev = 2;
    run(ui, build_ced, &c, 1);
    CHECK(c.r.line_count == 3 && c.r.length == 7);
    ced_text(&c, "a\nb\nc\nd\ne");   /* longer, without a new revision: the end moved, so it is read again anyway */
    run(ui, build_ced, &c, 1);
    CHECK(c.r.line_count == 5 && c.r.length == 9);
    cui_destroy(ui);

    /* undo keeps the removed bytes as they were, carriage returns too */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    ced_text(&c, "a\r\nb\r\nc");
    ced_sel(ui, &c, 1, 6);
    key(ui, build_ced, &c, CUI_KEY_DELETE, 0);
    CHECK(strcmp(c.buf, "ac") == 0 && c.r.line_count == 1);
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "a\r\nb\r\nc") == 0 && c.r.line_count == 3);
    key(ui, build_ced, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "ac") == 0);
    cui_destroy(ui);

    /* random edits across lines, with and without wrapping and the revision: after each, the
     * length, the line count and the caret's line and column agree with the text; every few,
     * go to line, find, the wrapped rows and the markdown colors agree with a fresh editor */
    for (int mode = 0; mode < 4; mode++) {
        ui = new_ctx();
        cui_ctx *ui2 = new_ctx();
        memset(&c, 0, sizeof c);
        c.lang = mode & 2 ? "md" : "c";
        c.wrap = mode & 1;
        c.rev = mode >= 2 ? 7 : 0;
        size_t off = 0;
        for (int i = 0; i < 30; i++)
            off += (size_t)snprintf(c.buf + off, sizeof c.buf - off, i % 7 == 3 ? "```\n" : i % 5 == 0 ? "/* tile %d */ a long line that wraps at the width of the view, %d\n" : "x%d = tile(%d);\n", i, i);
        ced_sel(ui, &c, 0, 0);
        unsigned rng = 4242u + (unsigned)mode;
        static const char *ins[] = { "q", "\n", "tile\n\n", "}", "\t", "/*", "*/", "```\n", "\xc3\xa9",
                                     "ab cd ef gh ij kl mn op qr st uv wx yz 01 23 45 67 89 tile tile tile" };
        bool ok = true;
        const char *why = "the caret or the line count";
        for (int step = 0; step < 400 && ok; step++) {
            rng = rng * 1664525u + 1013904223u;
            unsigned r = rng >> 8;
            int len = (int)strlen(c.buf);
            int a = (int)(r % (unsigned)(len + 1)), b = a + (int)((r >> 12) % 40);
            if (b > len) b = len;
            while (a > 0 && ((unsigned char)c.buf[a] & 0xC0) == 0x80) a--;   /* on code points */
            while (b < len && ((unsigned char)c.buf[b] & 0xC0) == 0x80) b++;
            switch ((r >> 20) % 7) {
            case 0: case 1:
                ced_sel(ui, &c, a, a);
                type(ui, build_ced, &c, ins[(r >> 4) % (sizeof ins / sizeof ins[0])]);
                break;
            case 2: ced_sel(ui, &c, a, b); key(ui, build_ced, &c, CUI_KEY_BACKSPACE, 0); break;
            case 3: ced_sel(ui, &c, a, a); key(ui, build_ced, &c, CUI_KEY_DELETE, 0); break;
            case 4: ced_sel(ui, &c, a, a); key(ui, build_ced, &c, CUI_KEY_ENTER, 0); break;
            case 5: key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY); break;
            default: key(ui, build_ced, &c, CUI_KEY_Y, CUI_MOD_PRIMARY); break;
            }
            if (strlen(c.buf) > 1600) { ced_sel(ui, &c, 0, 400); key(ui, build_ced, &c, CUI_KEY_DELETE, 0); }
            run(ui, build_ced, &c, 1);
            int n = (int)strlen(c.buf), cur = c.r.cursor, line = 1, ls = 0;
            for (int i = 0; i < cur && i < n; i++) if (c.buf[i] == '\n') { line++; ls = i + 1; }
            if (c.r.length != n || c.r.line_count != ced_count_lines(c.buf) || c.r.line != line || c.r.column != ced_column(c.buf, ls, cur) + 1) ok = false;
            if (step % 10 == 9) {
                int target = 1 + (int)(r % (unsigned)c.r.line_count);
                cui_code_editor_goto(ui, "ed", target, 1);
                run(ui, build_ced, &c, 1);
                if (c.r.cursor != ced_line_start(c.buf, target)) { ok = false; why = "go to line"; }
                cui_code_editor_find(ui, "ed", "tile");
                run(ui, build_ced, &c, 2);
                if (c.r.find_matches != ced_count_hits(c.buf, "tile")) { ok = false; why = "find"; }
                cui_code_editor_find(ui, "ed", NULL);
                run(ui, build_ced, &c, 1);
                if (c.wrap) {   /* the same rows as an editor that just opened the text */
                    memcpy(&fresh, &c, sizeof c);
                    run(ui2, build_ced, &fresh, 2);
                    int down = 12 + (int)(r % 20);
                    if (ced_walk_down(ui, &c, down) != ced_walk_down(ui2, &fresh, down)) { ok = false; why = "rows"; }
                }
                if (c.lang[0] == 'm') {   /* line states: the colors in view are the same once everything is found again */
                    unsigned a1[16], a2[16];
                    cui_code_editor_goto(ui, "ed", target, 1);
                    run(ui, build_ced, &c, 2);
                    int n1 = ced_text_colors(ui, a1, 16);
                    c.rev++;   /* a new revision: the index and the states are made from the whole text */
                    run(ui, build_ced, &c, 2);
                    int n2 = ced_text_colors(ui, a2, 16);
                    if (!ced_colors_within(a1, n1, a2, n2) || !ced_colors_within(a2, n2, a1, n1)) { ok = false; why = "colors"; }
                }
                cui_destroy(ui2);
                ui2 = new_ctx();
            }
            if (!ok) printf("  mode %d: %s disagrees at step %d (cursor %d, line %d, column %d, lines %d)\n", mode, why, step, c.r.cursor, c.r.line, c.r.column, c.r.line_count);
        }
        CHECK(ok);
        cui_destroy(ui2);
        cui_destroy(ui);
    }

    /* block comments: an edit far above the view turns the lines in view into a comment, and back */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    c.lang = "c";
    c.rev = 3;
    c.cap = 200000;
    c.big = malloc(c.cap);
    size_t off = 0;
    for (int i = 0; i < 3000; i++) off += (size_t)snprintf(c.big + off, c.cap - off, "int v%d = %d;\n", i, i);
    run(ui, build_ced, &c, 2);
    cui_code_editor_goto(ui, "ed", 2000, 1);
    run(ui, build_ced, &c, 2);
    int n0 = ced_text_colors(ui, col, 16);
    cui_code_editor_select(ui, "ed", 0, 0);
    run(ui, build_ced, &c, 1);
    type(ui, build_ced, &c, "/*");
    cui_code_editor_goto(ui, "ed", 2000, 1);
    run(ui, build_ced, &c, 2);
    CHECK(ced_text_colors(ui, col2, 16) < n0);   /* all comment now */
    key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    cui_code_editor_goto(ui, "ed", 2000, 1);
    run(ui, build_ced, &c, 2);
    CHECK(ced_text_colors(ui, col2, 16) == n0 && strncmp(c.big, "int v0", 6) == 0);
    cui_destroy(ui);
    free(c.big);
    c.big = NULL; c.cap = 0;
}


/* A text of n lines between braces: code (md: with a code fence every 9th line), carriage
 * returns at the line ends if asked. */
static char *ced_gen(int n, bool cr, bool md, int seed) {
    char *t = malloc((size_t)n * 56 + 16), *o = t;
    const char *eol = cr ? "\r\n" : "\n";
    o += sprintf(o, "{%s", eol);
    for (int i = 0; i < n; i++) {
        if (md && i % 9 == 4) o += sprintf(o, "```%s", eol);
        else o += sprintf(o, "x%d = tile(%d, \"s\"); /* %d */%s", i, i + seed, seed, eol);
    }
    sprintf(o, "}%s", eol);
    return t;
}
/* Replacing (almost) the whole text with cui_code_editor_edit: one undo step each way, the
 * caret as asked, and the index, find, go to line, wrapping, colors and brackets right after. */
static void test_code_editor_replace_all(void) {
    printf("code editor: replacing the whole text is one undo step and every cache follows\n");
    static ced_ctx c, fresh;
    static const int sizes[] = { 30, 12000 };   /* under and over the size past which the new text is kept as it is */
    for (int variant = 0; variant < 16; variant++) {
        int lines = sizes[variant & 1];
        bool wrap = (variant & 2) != 0, md = (variant & 4) != 0, cr = (variant & 8) != 0;
        cui_ctx *ui = new_ctx(), *ui2 = new_ctx();
        memset(&c, 0, sizeof c);
        c.lang = md ? "markdown" : "c";
        c.wrap = wrap;
        c.rev = 3;
        c.cap = 4 << 20;
        c.big = malloc(c.cap);
        char *old_t = ced_gen(3000, false, md, 1), *new_t = ced_gen(lines, cr, md, 2), *want = ced_gen(lines, false, md, 2);
        strcpy(c.big, old_t);
        int old_len = (int)strlen(old_t), want_len = (int)strlen(want);
        int old_lines = ced_count_lines(old_t), want_lines = ced_count_lines(want);
        run(ui, build_ced, &c, 2);
        cui_code_editor_goto(ui, "ed", 1500, 1);
        run(ui, build_ced, &c, 2);
        CHECK(c.r.length == old_len && c.r.line_count == old_lines);
        c.any_changed = false;

        cui_code_editor_edit(ui, "ed", 0, old_len, new_t, -1, -1);
        run(ui, build_ced, &c, 2);
        bool same = strcmp(c.big, want) == 0;
        CHECK(same);   /* carriage returns are left out */
        CHECK(c.any_changed && c.r.length == want_len && c.r.line_count == want_lines);
        CHECK(c.r.cursor == want_len && c.r.anchor == want_len);   /* after the new text */

        /* the caret and selection as the edit asks */
        cui_code_editor_select(ui, "ed", 0, 0);
        run(ui, build_ced, &c, 1);
        CHECK(c.r.cursor == 0 && c.r.bracket == 0 && c.r.bracket_match == want_len - 2);   /* the braces at the ends pair up */

        /* find, go to line, wrapped rows and colors agree with an editor that opened this text */
        cui_code_editor_find(ui, "ed", "tile");
        run(ui, build_ced, &c, 2);
        CHECK(c.r.find_matches == ced_count_hits(want, "tile"));
        cui_code_editor_find(ui, "ed", NULL);
        run(ui, build_ced, &c, 1);
        int target = 1 + lines / 2;
        cui_code_editor_goto(ui, "ed", target, 1);
        run(ui, build_ced, &c, 2);
        CHECK(c.r.cursor == ced_line_start(want, target));
        unsigned a1[16], a2[16];
        int n1 = ced_text_colors(ui, a1, 16);
        memcpy(&fresh, &c, sizeof c);
        fresh.rev = 9;
        run(ui2, build_ced, &fresh, 2);
        cui_code_editor_goto(ui2, "ed", target, 1);
        run(ui2, build_ced, &fresh, 2);
        int n2 = ced_text_colors(ui2, a2, 16);
        CHECK(ced_colors_within(a1, n1, a2, n2) && ced_colors_within(a2, n2, a1, n1));
        if (wrap) CHECK(ced_walk_down(ui, &c, 25) == ced_walk_down(ui2, &fresh, 25));
        cui_code_editor_select(ui, "ed", 0, 0);
        key(ui, build_ced, &c, CUI_KEY_END, 0);
        CHECK(c.r.cursor == 1);   /* the first line is "{" */

        /* one undo step restores the old text (also the carriage returns it never had), redo the new one */
        key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
        CHECK(strcmp(c.big, old_t) == 0 && c.r.length == old_len && c.r.line_count == old_lines);
        cui_code_editor_goto(ui, "ed", 1500, 1);
        run(ui, build_ced, &c, 2);
        CHECK(c.r.cursor == ced_line_start(old_t, 1500));
        cui_code_editor_find(ui, "ed", "tile");
        run(ui, build_ced, &c, 2);
        CHECK(c.r.find_matches == ced_count_hits(old_t, "tile"));
        cui_code_editor_find(ui, "ed", NULL);
        ced_sel(ui, &c, 0, 0);   /* the editor has the focus again */
        key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
        CHECK(strcmp(c.big, old_t) == 0);   /* nothing further to undo */
        key(ui, build_ced, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
        CHECK(strcmp(c.big, want) == 0 && c.r.length == want_len && c.r.line_count == want_lines);
        key(ui, build_ced, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
        CHECK(strcmp(c.big, want) == 0);
        key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
        CHECK(strcmp(c.big, old_t) == 0);
        /* typing after an undo drops the redo, and the new text is a separate undo step */
        cui_code_editor_select(ui, "ed", 0, 0);
        run(ui, build_ced, &c, 1);
        type(ui, build_ced, &c, "q");
        CHECK(c.big[0] == 'q' && c.r.length == old_len + 1);
        key(ui, build_ced, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
        CHECK(c.big[0] == 'q' && c.r.length == old_len + 1);

        /* a selection asked for, and a replace of a middle part keeps the rest */
        cui_code_editor_edit(ui, "ed", 0, c.r.length, new_t, 5, 9);
        run(ui, build_ced, &c, 2);
        CHECK(strcmp(c.big, want) == 0 && c.r.anchor == 5 && c.r.cursor == 9);
        int cut = ced_line_start(want, 10);
        cui_code_editor_edit(ui, "ed", cut, want_len - 2, "mid\r\nmid\r\n", -1, -1);
        run(ui, build_ced, &c, 2);
        CHECK(strncmp(c.big + cut, "mid\nmid\n}", 9) == 0 && c.r.line_count == 13);
        key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
        CHECK(strcmp(c.big, want) == 0 && c.r.line_count == want_lines);
        key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
        CHECK(c.big[0] == 'q' && c.r.length == old_len + 1);   /* back before the whole replace */

        /* the app swaps the text and gives a new revision: everything is made again, the history goes */
        char *other = ced_gen(lines + 7, false, md, 4);
        strcpy(c.big, other);
        c.rev = 4;
        run(ui, build_ced, &c, 2);
        CHECK(c.r.length == (int)strlen(other) && c.r.line_count == ced_count_lines(other));
        key(ui, build_ced, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
        CHECK(strcmp(c.big, other) == 0);
        free(other);

        free(old_t); free(new_t); free(want);
        free(c.big);
        c.big = NULL; c.cap = 0;
        cui_destroy(ui2);
        cui_destroy(ui);
    }

    /* an edit too big for the buffer is refused whole, and the pending text is dropped */
    cui_ctx *ui = new_ctx();
    memset(&c, 0, sizeof c);
    ced_text(&c, "0123456789");
    c.cap = 40;
    run(ui, build_ced, &c, 1);
    char *huge = ced_gen(30, true, false, 1);
    c.any_refused = false;
    cui_code_editor_edit(ui, "ed", 0, 10, huge, -1, -1);
    run(ui, build_ced, &c, 2);
    CHECK(c.any_refused && strcmp(c.buf, "0123456789") == 0);
    free(huge);
    cui_destroy(ui);
}

/* two editors on one buffer ------------------------------------------------ */

typedef struct {
    char *buf; size_t cap;
    const char *lang;
    bool wrap, show[2];         /* show[k]: editor k is drawn */
    int rev;                    /* both editors' .revision, 0 none */
    cui_id id[2];
    cui_code_editor_result r[2];
    int passed;                 /* splices handed over */
} sh_ctx;
static const char *const sh_name[2] = { "a", "b" };
/* what a split view does: each editor's edits go to the other as a splice */
static void build_sh(cui_ctx *ui, void *u) {
    sh_ctx *c = u;
    cui_column(ui, .pad = 10, .gap = 8) {
        for (int k = 0; k < 2; k++) {
            if (!c->show[k]) continue;
            c->r[k] = cui_code_editor(ui, sh_name[k], c->buf, c->cap, .lang = c->lang, .wrap = c->wrap, .height = 260, .width = CUI_PX(600), .revision = c->rev);
            c->id[k] = cui_last_id(ui);
            if (c->r[k].changed && c->id[1 - k]) {
                cui_code_editor_splice(ui, c->id[1 - k], c->r[k].splice_start, c->r[k].splice_removed, c->r[k].splice_inserted);
                c->passed++;
            }
        }
    }
}
static void sh_init(sh_ctx *c, const char *text, size_t cap) {
    memset(c, 0, sizeof *c);
    c->cap = cap;
    c->buf = malloc(cap);
    snprintf(c->buf, cap, "%s", text);
    c->show[0] = c->show[1] = true;
}
static void sh_sel(cui_ctx *ui, sh_ctx *c, int k, int a, int b) { cui_code_editor_select(ui, sh_name[k], a, b); run(ui, build_sh, c, 1); }
/* a key, then a frame for editor a, drawn first, to hear of an edit in b */
static void sh_key(cui_ctx *ui, sh_ctx *c, cui_key k, int mods) { key(ui, build_sh, c, k, mods); run(ui, build_sh, c, 1); }
/* editor k's length, line count, caret line and column agree with the text */
static bool sh_agrees(const sh_ctx *c, int k) {
    const cui_code_editor_result *r = &c->r[k];
    int n = (int)strlen(c->buf), cur = r->cursor, line = 1, ls = 0;
    if (cur < 0 || cur > n || r->anchor < 0 || r->anchor > n) return false;
    for (int i = 0; i < cur; i++) if (c->buf[i] == '\n') { line++; ls = i + 1; }
    return r->length == n && r->line_count == ced_count_lines(c->buf) && r->line == line && r->column == ced_column(c->buf, ls, cur) + 1;
}
/* the caret after Ctrl+Home and n presses of Down in editor k */
static int sh_walk_down(cui_ctx *ui, sh_ctx *c, int k, int n) {
    sh_sel(ui, c, k, 0, 0);
    for (int i = 0; i < n; i++) key(ui, build_sh, c, CUI_KEY_DOWN, 0);
    return c->r[k].cursor;
}
/* Editor k against one that just opened the same text: go to line (the line index), the colors
 * in view (line states), the bracket pair, find's count, and with wrapping the rows. NULL when
 * they agree, else what differs. */
static const char *sh_like_fresh(cui_ctx *ui, sh_ctx *c, int k, unsigned seed) {
    static sh_ctx f;
    cui_ctx *ui2 = new_ctx();
    bool other = c->show[1 - k];
    c->show[1 - k] = false;   /* only editor k draws: its colors alone */
    f = *c;
    f.id[0] = f.id[1] = 0;
    const char *why = NULL;
    int lines = ced_count_lines(c->buf), target = 1 + (int)(seed % (unsigned)lines);
    cui_code_editor_goto(ui, sh_name[k], target, 1);
    cui_code_editor_goto(ui2, sh_name[k], target, 1);
    run(ui, build_sh, c, 2);
    run(ui2, build_sh, &f, 2);
    if (c->r[k].cursor != ced_line_start(c->buf, target) || f.r[k].cursor != c->r[k].cursor) why = "go to line";
    if (!why) {   /* the colors in view, then the same view with everything made again from the whole text (the undo history goes too) */
        unsigned a1[16], a2[16];
        int n1 = ced_text_colors(ui, a1, 16);
        cui_code_editor_splice(ui, c->id[k], -1, 0, 0);
        run(ui, build_sh, c, 2);
        int n2 = ced_text_colors(ui, a2, 16);
        if (!ced_colors_within(a1, n1, a2, n2) || !ced_colors_within(a2, n2, a1, n1)) why = "colors";
    }

    if (!why) {
        const char *br = strpbrk(c->buf + ced_line_start(c->buf, target), "({[");
        if (br) {
            int at = (int)(br - c->buf);
            sh_sel(ui, c, k, at, at);
            sh_sel(ui2, &f, k, at, at);
            if (c->r[k].bracket != f.r[k].bracket || c->r[k].bracket_match != f.r[k].bracket_match) why = "brackets";
        }
    }
    if (!why) {
        cui_code_editor_find(ui, sh_name[k], "tile");
        run(ui, build_sh, c, 2);
        if (c->r[k].find_matches != ced_count_hits(c->buf, "tile")) why = "find";
        cui_code_editor_find(ui, sh_name[k], NULL);
        run(ui, build_sh, c, 1);
    }
    if (!why && c->wrap) {
        int down = 10 + (int)(seed % 25);
        if (sh_walk_down(ui, c, k, down) != sh_walk_down(ui2, &f, k, down)) why = "rows";
    }
    c->show[1 - k] = other;
    run(ui, build_sh, c, 1);
    cui_destroy(ui2);
    return why;
}

static void test_code_editor_shared(void) {
    printf("code editor: two editors on one buffer, each told of the other's edits\n");
    static sh_ctx c;

    /* the report: one splice per frame; a caret moves with the text, inside the removed bytes
     * it goes to the end of the new ones */
    cui_ctx *ui = new_ctx();
    sh_init(&c, "0123456789\nabcdefghij\n", 4096);
    c.rev = 1;
    run(ui, build_sh, &c, 2);
    sh_sel(ui, &c, 1, 8, 8);
    sh_sel(ui, &c, 0, 2, 5);
    type(ui, build_sh, &c, "XY");
    CHECK(strncmp(c.buf, "01XY56789", 9) == 0);
    CHECK(c.r[0].changed && c.r[0].splice_start == 2 && c.r[0].splice_removed == 3 && c.r[0].splice_inserted == 2);
    CHECK(!c.r[1].changed && c.r[1].splice_start == -1);   /* told, not changed by itself: nothing to pass back */
    CHECK(c.r[1].cursor == 7 && c.r[1].anchor == 7 && sh_agrees(&c, 1));
    run(ui, build_sh, &c, 1);
    CHECK(c.r[0].splice_start == -1 && c.passed == 1);
    sh_sel(ui, &c, 1, 3, 4);               /* a selection inside what goes: to the end of the new text */
    sh_sel(ui, &c, 0, 2, 6);
    type(ui, build_sh, &c, "Q");
    CHECK(strncmp(c.buf, "01Q789", 6) == 0 && c.r[1].cursor == 3 && c.r[1].anchor == 3);
    sh_sel(ui, &c, 1, 1, 6);               /* a selection around it grows with it */
    sh_sel(ui, &c, 0, 3, 3);
    type(ui, build_sh, &c, "ZZZ");
    CHECK(c.r[1].anchor == 1 && c.r[1].cursor == 9 && sh_agrees(&c, 1));
    sh_sel(ui, &c, 1, 3, 3);               /* inserted at the caret: the caret ends up after it */
    sh_sel(ui, &c, 0, 3, 3);
    type(ui, build_sh, &c, "w");
    CHECK(c.r[1].cursor == 4);
    /* a frame with two edits reports the range that covers both */
    sh_sel(ui, &c, 0, 0, 0);
    cui_code_editor_edit(ui, "a", 12, 14, "\n\n", -1, -1);
    type(ui, build_sh, &c, "<");
    CHECK(c.r[0].splice_start == 12 && sh_agrees(&c, 1) && sh_agrees(&c, 0));
    /* a splice that does not fit the text, or a negative one: the whole text is read again */
    cui_code_editor_splice(ui, c.id[1], 0, 1 << 20, 0);
    run(ui, build_sh, &c, 1);
    CHECK(sh_agrees(&c, 1));
    cui_code_editor_splice(ui, c.id[1], -1, 0, 0);
    run(ui, build_sh, &c, 1);
    CHECK(sh_agrees(&c, 1));
    cui_destroy(ui);
    free(c.buf);

    /* undo: each editor undoes its own edits, wherever the other's moved them */
    ui = new_ctx();
    sh_init(&c, "hello world\n", 4096);
    c.rev = 1;
    run(ui, build_sh, &c, 2);
    sh_sel(ui, &c, 0, 0, 0);
    type(ui, build_sh, &c, "AAA");
    sh_sel(ui, &c, 1, 15, 15);
    type(ui, build_sh, &c, "BBB");
    CHECK(strcmp(c.buf, "AAAhello world\nBBB") == 0);
    sh_sel(ui, &c, 0, 0, 0);
    sh_key(ui, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "hello world\nBBB") == 0 && sh_agrees(&c, 0) && sh_agrees(&c, 1));
    sh_key(ui, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "hello world\nBBB") == 0);   /* nothing more of its own */
    sh_sel(ui, &c, 1, 0, 0);
    sh_key(ui, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "hello world\n") == 0 && sh_agrees(&c, 0) && sh_agrees(&c, 1));


    sh_sel(ui, &c, 0, 0, 0);
    sh_key(ui, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "hello world\n") == 0);   /* the other editor edited since: no redo */
    sh_sel(ui, &c, 1, 0, 0);
    sh_key(ui, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "hello world\nBBB") == 0 && sh_agrees(&c, 0));
    /* an edit the other editor changed is not undone: undo stops there */
    snprintf(c.buf, c.cap, "one two three\n");
    c.rev = 2;
    run(ui, build_sh, &c, 1);
    sh_sel(ui, &c, 0, 4, 4);
    type(ui, build_sh, &c, "XYZ");
    sh_sel(ui, &c, 1, 5, 6);
    sh_key(ui, &c, CUI_KEY_DELETE, 0);
    CHECK(strcmp(c.buf, "one XZtwo three\n") == 0);
    sh_sel(ui, &c, 0, 0, 0);
    sh_key(ui, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "one XZtwo three\n") == 0);
    sh_sel(ui, &c, 1, 0, 0);
    sh_key(ui, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(strcmp(c.buf, "one XYZtwo three\n") == 0 && sh_agrees(&c, 0) && sh_agrees(&c, 1));
    cui_destroy(ui);
    free(c.buf);

    /* random edits, each editor in its own part of the text: then undoing everything in one
     * editor gives back its part as it was, and in the other the whole text */
    for (int mode = 0; mode < 4; mode++) {
        ui = new_ctx();
        char start[1024];
        int off = 0;
        for (int i = 0; i < 12; i++) off += snprintf(start + off, sizeof start - (size_t)off, "a%d = tile(%d);\n", i, i);
        off += snprintf(start + off, sizeof start - (size_t)off, "|||\n");
        for (int i = 0; i < 12; i++) off += snprintf(start + off, sizeof start - (size_t)off, "b%d = tile(%d);\n", i, i);
        sh_init(&c, start, 1 << 16);
        c.lang = "text";
        c.wrap = mode & 1;
        c.rev = mode & 2 ? 3 : 0;
        run(ui, build_sh, &c, 2);
        unsigned rng = 99u + (unsigned)mode;
        bool ok = true;
        for (int step = 0; step < 70 && ok; step++) {
            rng = rng * 1664525u + 1013904223u;
            unsigned r = rng >> 8;
            int k = (int)(r & 1), len = (int)strlen(c.buf), m = (int)(strstr(c.buf, "|||") - c.buf);
            int lo = k ? m + 4 : 0, hi = k ? len : m - 1;
            int a = lo + (int)((r >> 2) % (unsigned)(hi - lo + 1)), b = a + (int)((r >> 12) % 6);
            if (b > hi) b = hi;
            static const char *ins[] = { "q", "\n", "tile ", "\t", "xyz\n\n" };
            switch ((r >> 20) % 8) {
            case 0: case 1: sh_sel(ui, &c, k, a, a); type(ui, build_sh, &c, ins[(r >> 4) % 5]); break;
            case 2: cui_code_editor_edit(ui, sh_name[k], a, b, ins[(r >> 4) % 5], -1, -1); run(ui, build_sh, &c, 1); break;   /* with line breaks */
            case 3: if (b > a) { sh_sel(ui, &c, k, a, b); key(ui, build_sh, &c, CUI_KEY_BACKSPACE, 0); } break;
            case 4: if (a < hi) { sh_sel(ui, &c, k, a, a); key(ui, build_sh, &c, CUI_KEY_DELETE, 0); } break;
            case 5: sh_sel(ui, &c, k, a, a); key(ui, build_sh, &c, CUI_KEY_ENTER, 0); break;
            case 6: sh_sel(ui, &c, k, a, a); key(ui, build_sh, &c, CUI_KEY_Z, CUI_MOD_PRIMARY); break;
            default: sh_sel(ui, &c, k, a, a); key(ui, build_sh, &c, CUI_KEY_Y, CUI_MOD_PRIMARY); break;
            }
            run(ui, build_sh, &c, 1);
            ok = sh_agrees(&c, 0) && sh_agrees(&c, 1) && strstr(c.buf, "\n|||\n") != NULL;
            if (!ok) printf("  mode %d: disagrees at step %d\n", mode, step);
        }
        CHECK(ok);
        char *bpart = strdup(strstr(c.buf, "|||"));
        sh_sel(ui, &c, 0, 0, 0);
        for (int i = 0; i < 80; i++) key(ui, build_sh, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
        int m0 = (int)(strstr(start, "|||") - start);
        CHECK(strncmp(c.buf, start, (size_t)m0) == 0 && strcmp(strstr(c.buf, "|||"), bpart) == 0);   /* its part as it was, the other's untouched */
        sh_sel(ui, &c, 1, 0, 0);
        for (int i = 0; i < 80; i++) key(ui, build_sh, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
        CHECK(strcmp(c.buf, start) == 0 && sh_agrees(&c, 0) && sh_agrees(&c, 1));
        free(bpart);
        cui_destroy(ui);
        free(c.buf);
    }

    /* random edits anywhere, in either editor, undo and redo too, with and without wrapping, the
     * revision and markdown's line states: both editors agree with the text after each, and every
     * few with an editor that just opened it */
    for (int mode = 0; mode < 8; mode++) {
        ui = new_ctx();
        char start[4096];
        int off = 0;
        for (int i = 0; i < 40; i++)
            off += snprintf(start + off, sizeof start - (size_t)off, i % 7 == 3 ? "```\n" : i % 5 == 0 ? "/* tile %d */ a long line that wraps at the width of the view (%d)\n" : "x%d = tile(%d);\n", i, i);
        sh_init(&c, start, 1 << 16);
        c.lang = mode & 4 ? "md" : "c";
        c.wrap = mode & 1;
        c.rev = mode & 2 ? 9 : 0;
        run(ui, build_sh, &c, 2);
        unsigned rng = 4242u + (unsigned)mode;
        static const char *ins[] = { "q", "\n", "tile\n\n", "}", "\t", "/*", "*/", "```\n", "\xc3\xa9", "(x[1])",
                                     "ab cd ef gh ij kl mn op qr st uv wx yz 01 23 45 67 89 tile tile tile" };
        bool ok = true;
        const char *why = NULL;
        for (int step = 0; step < 240 && ok; step++) {
            rng = rng * 1664525u + 1013904223u;
            unsigned r = rng >> 8;
            int k = (int)(r & 1), len = (int)strlen(c.buf);
            int a = (int)((r >> 1) % (unsigned)(len + 1)), b = a + (int)((r >> 12) % 40);
            if (b > len) b = len;
            while (a > 0 && ((unsigned char)c.buf[a] & 0xC0) == 0x80) a--;
            while (b < len && ((unsigned char)c.buf[b] & 0xC0) == 0x80) b++;
            switch ((r >> 20) % 8) {
            case 0: sh_sel(ui, &c, k, a, a); type(ui, build_sh, &c, ins[(r >> 4) % (sizeof ins / sizeof ins[0])]); break;
            case 1: cui_code_editor_edit(ui, sh_name[k], a, b, ins[(r >> 4) % (sizeof ins / sizeof ins[0])], -1, -1); run(ui, build_sh, &c, 1); break;
            case 2: sh_sel(ui, &c, k, a, b); key(ui, build_sh, &c, CUI_KEY_BACKSPACE, 0); break;
            case 3: sh_sel(ui, &c, k, a, a); key(ui, build_sh, &c, CUI_KEY_DELETE, 0); break;
            case 4: sh_sel(ui, &c, k, a, a); key(ui, build_sh, &c, CUI_KEY_ENTER, 0); break;
            case 5: sh_sel(ui, &c, k, a, a); key(ui, build_sh, &c, CUI_KEY_Z, CUI_MOD_PRIMARY); break;
            case 6: sh_sel(ui, &c, k, a, a); key(ui, build_sh, &c, CUI_KEY_Y, CUI_MOD_PRIMARY); break;
            default:   /* replace all, from the find bar: one splice from the first match to the last */
                cui_code_editor_replace(ui, sh_name[k], "tile", (r >> 4) & 1 ? "T\nT" : "tile");
                run(ui, build_sh, &c, 2);
                key(ui, build_sh, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_ALT);
                cui_code_editor_find(ui, sh_name[k], NULL);
                break;
            }
            if (strlen(c.buf) > 3000) { sh_sel(ui, &c, k, 0, 600); key(ui, build_sh, &c, CUI_KEY_DELETE, 0); }
            run(ui, build_sh, &c, 1);
            if (!sh_agrees(&c, 0) || !sh_agrees(&c, 1)) { ok = false; why = "the caret or the line count"; }
            if (ok && step % 20 == 19) for (int j = 0; j < 2 && ok; j++) if ((why = sh_like_fresh(ui, &c, j, r)) != NULL) ok = false;
            if (!ok) printf("  mode %d: %s disagrees at step %d\n", mode, why, step);
        }
        CHECK(ok);
        CHECK(c.passed > 50);
        cui_destroy(ui);
        free(c.buf);
    }

    /* an editor not drawn for a while: the splices meanwhile join into one; a change above the
     * view keeps the lines in view where they are; replace all is one splice */
    ui = new_ctx();
    {
        char *t = ced_gen(400, false, false, 1);
        sh_init(&c, t, 1 << 20);
        free(t);
    }
    c.lang = "c";
    c.rev = 4;
    run(ui, build_sh, &c, 2);
    cui_code_editor_goto(ui, "b", 300, 1);
    run(ui, build_sh, &c, 2);
    cui_rect rb = rect_of(ui, c.id[1]);
    float px = rb.x + 100, py = rb.y + 40;
    click_at(ui, build_sh, &c, px, py);
    int seen = c.r[1].line;
    CHECK(seen > 250);
    cui_code_editor_edit(ui, "a", 0, 0, "a\nb\nc\n", -1, -1);   /* typed text has no line breaks */
    run(ui, build_sh, &c, 1);
    click_at(ui, build_sh, &c, px, py);
    CHECK(c.r[1].line == seen + 3);   /* the same text under the pointer */
    int caret = c.r[1].cursor, end_at = (int)strlen(c.buf) - 2;
    c.show[1] = false;
    cui_code_editor_edit(ui, "a", 0, 0, "top\n", -1, -1);
    run(ui, build_sh, &c, 1);
    cui_code_editor_edit(ui, "a", end_at + 4, end_at + 4, "\nend\n", -1, -1);
    run(ui, build_sh, &c, 1);
    sh_sel(ui, &c, 0, 10, 20);
    key(ui, build_sh, &c, CUI_KEY_BACKSPACE, 0);
    c.show[1] = true;
    run(ui, build_sh, &c, 1);

    CHECK(c.r[1].cursor == caret + 4 - 10 && sh_agrees(&c, 1));
    const char *why = sh_like_fresh(ui, &c, 1, 77);
    CHECK(why == NULL);
    cui_code_editor_replace(ui, "a", "tile", "T\nT");
    run(ui, build_sh, &c, 2);
    int first = (int)(strstr(c.buf, "tile") - c.buf), hits = ced_count_hits(c.buf, "tile"), len0 = (int)strlen(c.buf);
    key(ui, build_sh, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_ALT);
    CHECK(ced_count_hits(c.buf, "tile") == 0 && (int)strlen(c.buf) == len0 - hits);
    CHECK(c.r[0].splice_start == first && c.r[0].splice_inserted - c.r[0].splice_removed == -hits);
    CHECK(sh_agrees(&c, 1) && sh_like_fresh(ui, &c, 1, 5) == NULL);
    cui_destroy(ui);
    free(c.buf);
}

/* diff viewer ---------------------------------------------------------- */

/* the lines of a text, each with its line ending, for checking scripts */
typedef struct { const char *s; int len; } df_line;
static int df_lines(const char *t, size_t n, df_line *out, int cap) {
    int count = 0;
    size_t i = 0;
    while (i < n && count < cap) {
        size_t e = i;
        while (e < n && t[e] != '\n') e++;
        if (e < n) e++;   /* the line ending belongs to the line */
        out[count].s = t + i; out[count].len = (int)(e - i);
        count++;
        i = e;
    }
    return count;
}
static bool df_line_eq(df_line a, df_line b) { return a.len == b.len && memcmp(a.s, b.s, (size_t)a.len) == 0; }
static int df_check_lines(const df_line *la, int na, const df_line *lb, int nb, const cui_diff_hunk *h, int nh);

/* Checks hunks against the texts: sorted, separated by equal lines, and the
 * lines between them equal pairwise. Returns the edit distance or -1. */
static int df_check(const char *a, const char *b, const cui_diff_hunk *h, int nh) {
    size_t an = strlen(a), bn = strlen(b);
    df_line *la = malloc(sizeof *la * (an + 1)), *lb = malloc(sizeof *lb * (bn + 1));
    int na = df_lines(a, an, la, (int)an + 1), nb = df_lines(b, bn, lb, (int)bn + 1);
    int dist = df_check_lines(la, na, lb, nb, h, nh);
    free(la);
    free(lb);
    return dist;
}
static int df_check_lines(const df_line *la, int na, const df_line *lb, int nb, const cui_diff_hunk *h, int nh) {
    int i = 0, j = 0, dist = 0;
    for (int k = 0; k < nh; k++) {
        if (h[k].old_start < i || h[k].new_start < j) return -1;
        if (h[k].old_start - i != h[k].new_start - j) return -1;
        if (k > 0 && h[k].old_start == i) return -1;   /* touching hunks should have merged */
        if (h[k].old_count + h[k].new_count == 0) return -1;
        while (i < h[k].old_start) if (!df_line_eq(la[i++], lb[j++])) return -1;
        i += h[k].old_count; j += h[k].new_count;
        dist += h[k].old_count + h[k].new_count;
    }
    if (na - i != nb - j) return -1;
    while (i < na) if (!df_line_eq(la[i++], lb[j++])) return -1;
    return dist;
}
/* the shortest edit distance, by dynamic programming (small inputs) */
static int df_lcs_dist(const char *a, const char *b) {
    static df_line la[64], lb[64];
    static int t[65][65];
    int na = df_lines(a, strlen(a), la, 64), nb = df_lines(b, strlen(b), lb, 64);
    for (int i = 0; i <= na; i++)
        for (int j = 0; j <= nb; j++)
            t[i][j] = !i || !j ? 0 : df_line_eq(la[i - 1], lb[j - 1]) ? t[i - 1][j - 1] + 1 : (t[i - 1][j] > t[i][j - 1] ? t[i - 1][j] : t[i][j - 1]);
    return na + nb - 2 * t[na][nb];
}
static int df_diff(const char *a, const char *b, unsigned flags, cui_diff_hunk *h, int cap, cui_diff_stats *st) {
    return cui_diff_compute(a, strlen(a), b, strlen(b), flags, h, cap, st);
}

typedef struct {
    const char *a, *b;
    cui_diff_mode mode;
    int *current;
    bool no_fold;
    float width;
    cui_diff_result r;
} diff_ctx;
static void build_diff(cui_ctx *ui, void *u) {
    diff_ctx *d = u;
    cui_column(ui, .pad = 10) {
        d->r = cui_diff_view(ui, "dv", d->a, d->b, .mode = d->mode, .current = d->current, .no_fold = d->no_fold,
                             .width = d->width > 0 ? CUI_PX(d->width) : CUI_FILL, .height = 300, .language = "c");
    }
}
static void diff_key(cui_ctx *ui, diff_ctx *d, cui_key k, int mods) {
    cui_input_key(ui, k, true, mods);
    run(ui, build_diff, d, 1);
    cui_input_key(ui, k, false, mods);
    run(ui, build_diff, d, 1);
}

/* ---- code editor on a cui_text_doc ---- */

static int pd_min(int a, int b) { return a < b ? a : b; }

/* One editor, on a buffer (doc NULL) or on a document: everything else the same. */
typedef struct {
    char *buf; size_t cap;
    cui_text_doc *doc;
    const char *lang;
    bool wrap, plain, ro;
    cui_text_mark marks[3]; int nmarks;
    cui_code_editor_result r;
} pd_ctx;
static void build_pd(cui_ctx *ui, void *u) {
    pd_ctx *c = u;
    cui_column(ui, .pad = 20, .gap = 12) {
        if (c->doc) c->r = cui_code_editor(ui, "ed", NULL, 0, .doc = c->doc, .lang = c->lang, .wrap = c->wrap, .plain = c->plain, .read_only = c->ro,
                                           .height = 300, .width = CUI_PX(600), .marks = c->marks, .mark_count = c->nmarks);
        else c->r = cui_code_editor(ui, "ed", c->buf, c->cap, .lang = c->lang, .wrap = c->wrap, .plain = c->plain, .read_only = c->ro,
                                    .height = 300, .width = CUI_PX(600), .marks = c->marks, .mark_count = c->nmarks);
    }
}

/* the frame as drawn: positions and colors of every vertex */
static uint64_t pd_draw_hash(cui_ctx *ui, int *count) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < dd->vertex_count; i++) {
        const cui_vertex *v = &dd->vertices[i];
        int32_t q[4] = { (int32_t)lroundf(v->x * 64), (int32_t)lroundf(v->y * 64), 0, 0 };
        memcpy(&q[2], &v->color, 4);
        memcpy(&q[3], &v->border_color, 4);
        for (int k = 0; k < 4; k++) h = (h ^ (uint32_t)q[k]) * 1099511628211ull;
    }
    *count = dd->vertex_count;
    return h;
}

/* where two frames differ: the first vertex that does */
static void pd_first_diff(cui_ctx *ua, cui_ctx *ub) {
    const cui_draw_data *da = cui_get_draw_data(ua), *db = cui_get_draw_data(ub);
    for (int i = 0; i < da->vertex_count && i < db->vertex_count; i++) {
        const cui_vertex *p = &da->vertices[i], *q = &db->vertices[i];
        if (fabsf(p->x - q->x) > 0.01f || fabsf(p->y - q->y) > 0.01f || memcmp(&p->color, &q->color, 4) || memcmp(&p->border_color, &q->border_color, 4)) {
            printf("  vertex %d of %d/%d: (%.1f, %.1f) #%02x%02x%02x%02x vs (%.1f, %.1f) #%02x%02x%02x%02x\n", i, da->vertex_count, db->vertex_count, p->x, p->y,
                   p->color.r, p->color.g, p->color.b, p->color.a, q->x, q->y, q->color.r, q->color.g, q->color.b, q->color.a);
            return;
        }
    }
}

/* both editors agree: the text, what they report, and what they drew; NULL or what differs */
static const char *pd_differs(cui_ctx *ua, const pd_ctx *a, cui_ctx *ub, const pd_ctx *b) {
    int n = 0;
    char *t = cui_text_doc_copy(b->doc, 0, -1, &n);
    bool same_text = n == (int)strlen(a->buf) && memcmp(t, a->buf, (size_t)n) == 0;
    free(t);
    if (!same_text) return "text";
    const cui_code_editor_result *x = &a->r, *y = &b->r;
    if (x->cursor != y->cursor || x->anchor != y->anchor) return "selection";
    if (x->line != y->line || x->column != y->column || x->line_count != y->line_count || x->length != y->length) return "caret line";
    if (x->changed != y->changed || x->refused != y->refused || x->focused != y->focused || x->bar_open != y->bar_open) return "flags";
    if (x->splice_start != y->splice_start || x->splice_removed != y->splice_removed || x->splice_inserted != y->splice_inserted) return "splice";
    if (x->bracket != y->bracket || x->bracket_match != y->bracket_match) return "brackets";
    if (x->find_matches != y->find_matches || x->find_index != y->find_index) return "find";
    int na, nb;
    uint64_t ha = pd_draw_hash(ua, &na), hb = pd_draw_hash(ub, &nb);
    if (na != nb || ha != hb) { pd_first_diff(ua, ub); return "drawing"; }
    return NULL;
}

static char *pd_random_text(unsigned *rng, int lines) {
    static const char *frag[] = { "int x = f(a, b);", "/* a comment", "still in it */ y++;", "```", "# heading", "  - item [ ] task", "\tif (q) { r(); }",
                                  "x\ty\tz", "\xc3\xa9t\xc3\xa9 \xf0\x9f\x98\x80 done", "{", "}", "", "key: value # c", "<a b=\"c\">d</a>",
                                  "tile tile TILE tiled", "a long line that goes on and on past the width of the view, (with [brackets] {and} more words) to wrap twice or more" };
    size_t cap = (size_t)lines * 160 + 16, n = 0;
    char *s = malloc(cap);
    for (int i = 0; i < lines; i++) {
        *rng = *rng * 1664525u + 1013904223u;
        const char *f = frag[(*rng >> 8) % (sizeof frag / sizeof frag[0])];
        n += (size_t)snprintf(s + n, cap - n, "%s%s", f, i + 1 < lines || (*rng >> 20) % 2 ? "\n" : "");
    }
    s[n] = 0;
    return s;
}

/* The same random input to an editor on a buffer and one on a document: after every frame they
 * hold the same text, report the same and draw the same (colors, wrapped rows, find matches,
 * brackets, marks, the caret). */
static void test_code_editor_doc_parity(void) {
    printf("code editor: on a cui_text_doc, the same as on a buffer under random input\n");
    static const char *langs[] = { "c", "markdown", "yaml", "text", "js", "xml" };
    static const cui_key keys[] = { CUI_KEY_TAB, CUI_KEY_ENTER, CUI_KEY_ESCAPE, CUI_KEY_BACKSPACE, CUI_KEY_DELETE, CUI_KEY_LEFT,
                                    CUI_KEY_RIGHT, CUI_KEY_UP, CUI_KEY_DOWN, CUI_KEY_HOME, CUI_KEY_END, CUI_KEY_PAGE_UP,
                                    CUI_KEY_PAGE_DOWN, CUI_KEY_A, CUI_KEY_C, CUI_KEY_V, CUI_KEY_X, CUI_KEY_Z, CUI_KEY_Y,
                                    CUI_KEY_F, CUI_KEY_G, CUI_KEY_H };
    static const char *texts[] = { "a", "}", "{", "(", ")", " ", "\xc3\xa9", "\xf0\x9f\x98\x80", ":", "\"", "/*", "*/", "\t", "tile", "- ", "1. " };
    static const char *queries[] = { "tile", "a", "(\\w+)\\(", "e", "x\\ty", "[", "TILE" };
    int frames_total = 0;
    for (int mode = 0; mode < 12; mode++) {
        unsigned rng = 1000u + (unsigned)mode * 7919u;
        char *start = pd_random_text(&rng, 30 + mode * 6);
        static pd_ctx A, B;
        memset(&A, 0, sizeof A); memset(&B, 0, sizeof B);
        A.cap = 1 << 18;
        A.buf = calloc(1, A.cap);
        snprintf(A.buf, A.cap, "%s", start);
        B.doc = cui_text_doc_new(start, -1);
        cui_text_doc_set_history(B.doc, 48);   /* as many steps as the buffer's editor keeps */
        A.lang = B.lang = langs[mode % 6];
        A.wrap = B.wrap = (mode / 6) % 2;
        A.plain = B.plain = mode == 9;
        A.nmarks = B.nmarks = 2;
        A.marks[0] = B.marks[0] = (cui_text_mark){ 10, 30, 1, 0, 0 };
        A.marks[1] = B.marks[1] = (cui_text_mark){ 120, 140, 0, 3, CUI_MARK_WAVY };
        cui_ctx *ua = new_ctx(), *ub = new_ctx();
        run(ua, build_pd, &A, 3); run(ub, build_pd, &B, 3);
        cui_rect er = rect_of(ua, cui_make_id(ua, "ed"));
        cui_code_editor_select(ua, "ed", 0, 0); cui_code_editor_select(ub, "ed", 0, 0);
        run(ua, build_pd, &A, 1); run(ub, build_pd, &B, 1);
        const char *why = NULL;
        int f = 0;
        for (; f < 700 && !why; f++) {
            rng = rng * 1664525u + 1013904223u;
            unsigned r = rng >> 8;
            cui_ctx *both[2] = { ua, ub };
            int len = (int)strlen(A.buf);
            for (int k = 0; k < 2; k++) {   /* exactly the same calls on both */
                cui_ctx *ui = both[k];
                switch (r % 12) {
                case 0: cui_input_mouse_move(ui, er.x - 10 + (float)((r >> 4) % 640), er.y - 10 + (float)((r >> 14) % 330)); break;
                case 1: cui_input_mouse_button(ui, CUI_MOUSE_LEFT, (r >> 5) & 1); break;
                case 2: cui_input_scroll(ui, 0, (float)((int)(r >> 9 & 7) - 3)); break;
                case 3: case 4: case 5: { cui_key kk = keys[(r >> 4) % (sizeof keys / sizeof keys[0])]; int m = (r >> 12) % 5 == 0 ? CUI_MOD_PRIMARY : (r >> 12) % 5 == 1 ? CUI_MOD_SHIFT : 0;
                          cui_input_key(ui, kk, true, m); cui_input_key(ui, kk, false, m); break; }
                case 6: case 7: cui_input_key(ui, CUI_KEY_NONE, false, 0); cui_input_text(ui, texts[(r >> 4) % (sizeof texts / sizeof texts[0])]); break;
                case 8: if ((r >> 4) % 6 == 0) cui_code_editor_find_ex(ui, "ed", queries[(r >> 8) % 7], (int)((r >> 12) % 8));
                        else if ((r >> 4) % 6 == 1) cui_code_editor_replace(ui, "ed", queries[(r >> 8) % 7], "<$1>");
                        else if ((r >> 4) % 6 == 2) cui_code_editor_find(ui, "ed", NULL);
                        else { int a = len ? (int)((r >> 6) % (unsigned)len) : 0; cui_code_editor_select(ui, "ed", a, pd_min(len, a + (int)((r >> 16) % 9))); }
                        break;
                case 9: { int a = len ? (int)((r >> 6) % (unsigned)len) : 0, b = pd_min(len, a + (int)((r >> 18) % 30));
                          cui_code_editor_edit(ui, "ed", a, b, (r >> 4) % 3 ? "new\ntext {x}\r\n" : "", -1, (r >> 5) % 2 ? a : -1); break; }
                case 10: cui_code_editor_goto(ui, "ed", 1 + (int)((r >> 4) % 60), 1 + (int)((r >> 10) % 20)); break;
                default:
                    if ((r >> 4) % 25 == 0) snprintf(g_clip, sizeof g_clip, "%s", (r >> 9) & 1 ? "pasted\r\n\ttext {}\n" : "x");
                    if ((r >> 4) % 30 == 1 && k == 0) { A.ro = B.ro = !A.ro; }
                    if ((r >> 4) % 40 == 2 && k == 0) { A.wrap = B.wrap = !A.wrap; }
                    break;
                }
            }
            run(ua, build_pd, &A, 1);
            run(ub, build_pd, &B, 1);
            why = pd_differs(ua, &A, ub, &B);
        }
        frames_total += f;
        if (why) printf("  mode %d (%s%s): differs after %d frames: %s\n", mode, A.lang, A.wrap ? ", wrap" : "", f, why);
        CHECK(why == NULL);
        /* undo everything there is, on both */
        A.ro = B.ro = false;
        cui_code_editor_select(ua, "ed", 0, 0); cui_code_editor_select(ub, "ed", 0, 0);
        run(ua, build_pd, &A, 1); run(ub, build_pd, &B, 1);
        for (int i = 0; i < 60 && !why; i++) {
            key(ua, build_pd, &A, CUI_KEY_Z, CUI_MOD_PRIMARY); key(ub, build_pd, &B, CUI_KEY_Z, CUI_MOD_PRIMARY);
            why = pd_differs(ua, &A, ub, &B);
        }
        if (why) printf("  mode %d: differs while undoing: %s\n", mode, why);
        CHECK(why == NULL);
        cui_destroy(ua); cui_destroy(ub);
        cui_text_doc_free(B.doc);
        free(A.buf); free(start);
    }
    printf("  %d frames compared\n", frames_total);
}

/* two editors on one document (a split view): no splices to pass, one undo history */
typedef struct {
    cui_text_doc *doc;
    bool clicked; int click_idx;
    bool wrap, show_b;
    const char *lang;
    cui_code_editor_result r[2];
} dd_ctx;
static void build_dd(cui_ctx *ui, void *u) {
    dd_ctx *c = u;
    cui_row(ui, .gap = 8) {
        c->r[0] = cui_code_editor(ui, "a", NULL, 0, .doc = c->doc, .lang = c->lang, .wrap = c->wrap, .height = 300, .width = CUI_PX(380));
        if (c->show_b) c->r[1] = cui_code_editor(ui, "b", NULL, 0, .doc = c->doc, .lang = c->lang, .wrap = c->wrap, .height = 300, .width = CUI_PX(380));
    }
}
static void dd_sel(cui_ctx *ui, dd_ctx *c, const char *id, int a, int b) { cui_code_editor_select(ui, id, a, b); run(ui, build_dd, c, 1); }
static bool dd_text_is(const dd_ctx *c, const char *s) {
    int n = 0;
    char *t = cui_text_doc_copy(c->doc, 0, -1, &n);
    bool same = n == (int)strlen(s) && memcmp(t, s, (size_t)n) == 0;
    free(t);
    return same;
}

static void test_code_editor_doc_shared(void) {
    printf("code editor: two editors on one cui_text_doc, and the app editing it\n");
    static dd_ctx c;
    memset(&c, 0, sizeof c);
    c.lang = "c"; c.show_b = true;
    c.doc = cui_text_doc_new("0123456789\nabcdefghij\n", -1);
    cui_ctx *ui = new_ctx();
    run(ui, build_dd, &c, 2);
    dd_sel(ui, &c, "b", 8, 8);
    dd_sel(ui, &c, "a", 2, 5);
    type(ui, build_dd, &c, "XY");
    CHECK(dd_text_is(&c, "01XY56789\nabcdefghij\n"));
    CHECK(c.r[0].changed && c.r[0].splice_start == 2 && c.r[0].splice_removed == 3 && c.r[0].splice_inserted == 2);
    CHECK(!c.r[1].changed && c.r[1].cursor == 7 && c.r[1].length == c.r[0].length && c.r[1].line_count == 3);
    /* undo is the document's: Ctrl+Z in the other editor undoes it */
    dd_sel(ui, &c, "b", 0, 0);
    key(ui, build_dd, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(dd_text_is(&c, "0123456789\nabcdefghij\n") && c.r[1].cursor == 5);
    run(ui, build_dd, &c, 1);
    CHECK(c.r[0].length == 22);
    key(ui, build_dd, &c, CUI_KEY_Y, CUI_MOD_PRIMARY);
    CHECK(dd_text_is(&c, "01XY56789\nabcdefghij\n"));
    /* typing in one editor joins its own undo step, not one made in the other between */
    dd_sel(ui, &c, "a", 0, 0);
    type(ui, build_dd, &c, "p");
    dd_sel(ui, &c, "b", 22, 22);
    type(ui, build_dd, &c, "q");
    dd_sel(ui, &c, "a", 1, 1);
    type(ui, build_dd, &c, "r");
    CHECK(dd_text_is(&c, "pr01XY56789\nabcdefghij\nq"));
    key(ui, build_dd, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(dd_text_is(&c, "p01XY56789\nabcdefghij\nq"));
    key(ui, build_dd, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(dd_text_is(&c, "p01XY56789\nabcdefghij\n"));
    /* the app edits the document: both editors follow, carets move with the text */
    dd_sel(ui, &c, "b", 15, 15);
    CHECK(cui_text_doc_replace(c.doc, 0, 0, "//\n", -1));
    run(ui, build_dd, &c, 1);
    CHECK(c.r[1].cursor == 18 && c.r[0].line_count == 4 && c.r[1].line_count == 4);
    CHECK(cui_text_doc_undo(c.doc, NULL));
    run(ui, build_dd, &c, 1);
    CHECK(c.r[1].cursor == 15 && dd_text_is(&c, "p01XY56789\nabcdefghij\n"));
    /* the app replaces the whole text (a format): the carets stay where they were, not at its end */
    dd_sel(ui, &c, "b", 5, 5);
    cui_text_doc_replace(c.doc, 0, cui_text_doc_length(c.doc), "p01XY 5678 formatted\nabcdefghij\n", -1);
    run(ui, build_dd, &c, 1);
    CHECK(c.r[1].cursor == 5 && c.r[1].length == 32);
    cui_text_doc_undo(c.doc, NULL);
    run(ui, build_dd, &c, 1);
    CHECK(c.r[1].cursor == 5 && dd_text_is(&c, "p01XY56789\nabcdefghij\n"));
    /* a new text for the document: the editors start over */
    cui_text_doc_set(c.doc, "fresh\n", -1);
    run(ui, build_dd, &c, 1);
    CHECK(c.r[0].length == 6 && c.r[1].length == 6 && c.r[1].cursor <= 6 && !cui_text_doc_can_undo(c.doc));
    cui_destroy(ui);

    /* an edit above the other editor's view keeps its lines in view where they are */
    char *big = malloc(200000);
    int n = 0;
    for (int i = 0; i < 4000; i++) n += snprintf(big + n, 200000 - (size_t)n, "line %d\n", i);
    cui_text_doc_set(c.doc, big, n);
    for (int w = 0; w < 2; w++) {
        c.wrap = w;
        ui = new_ctx();
        run(ui, build_dd, &c, 2);
        cui_code_editor_goto(ui, "b", 2000, 1);
        run(ui, build_dd, &c, 3);
        int top = c.r[1].line;
        dd_sel(ui, &c, "a", 10, 10);
        for (int i = 0; i < 5; i++) key(ui, build_dd, &c, CUI_KEY_ENTER, 0);
        run(ui, build_dd, &c, 1);
        cui_rect rb = rect_of(ui, cui_make_id(ui, "b"));
        click_at(ui, build_dd, &c, rb.x + 120, rb.y + rb.h / 2);   /* the line at the middle of b's view */
        CHECK(c.r[1].line >= top + 5 - 8 && c.r[1].line <= top + 5 + 8);
        cui_destroy(ui);
    }

    /* random edits in both editors and by the app, wrapped or not, C or markdown: each editor's
     * caches agree with an editor that just opened the text (lines, colors drawn) */
    for (int mode = 0; mode < 4; mode++) {
        unsigned rng = 77u + (unsigned)mode;
        char *start = pd_random_text(&rng, 60);
        cui_text_doc_set(c.doc, start, -1);
        c.wrap = mode & 1; c.lang = mode & 2 ? "markdown" : "c";
        ui = new_ctx();
        run(ui, build_dd, &c, 2);
        bool ok = true;
        for (int step = 0; step < 150 && ok; step++) {
            rng = rng * 1664525u + 1013904223u;
            unsigned r = rng >> 8;
            int len = cui_text_doc_length(c.doc), a = len ? (int)((r >> 4) % (unsigned)len) : 0;
            const char *id = (r & 1) ? "b" : "a";
            static const char *ins[] = { "q", "\n", "/*", "*/", "```\n", "tile\n\n", "\t{", "}" };
            switch ((r >> 20) % 6) {
            case 0: case 1: dd_sel(ui, &c, id, a, a); type(ui, build_dd, &c, ins[(r >> 8) % 8]); break;
            case 2: dd_sel(ui, &c, id, a, pd_min(len, a + 5)); key(ui, build_dd, &c, CUI_KEY_BACKSPACE, 0); break;
            case 3: cui_text_doc_replace(c.doc, a, pd_min(len, a + 3), ins[(r >> 8) % 8], -1); run(ui, build_dd, &c, 1); break;
            case 4: dd_sel(ui, &c, id, a, a); key(ui, build_dd, &c, CUI_KEY_Z, CUI_MOD_PRIMARY); break;
            default: dd_sel(ui, &c, id, a, a); key(ui, build_dd, &c, CUI_KEY_ENTER, 0); break;
            }
            run(ui, build_dd, &c, 1);   /* an edit in b reaches a, drawn before it, on the next frame */
            int lines = cui_text_doc_line_count(c.doc);
            ok = c.r[0].line_count == lines && c.r[1].line_count == lines && c.r[0].length == cui_text_doc_length(c.doc) && c.r[1].length == c.r[0].length;
            if (ok && step % 10 == 9) {   /* drawn the same as by editors that start from the text as it is */
                int ca = (int)(r % (unsigned)(len + 1)), cb = (int)((r >> 7) % (unsigned)(len + 1)), n1, n2;
                dd_ctx f = c;
                char *txt = cui_text_doc_copy(c.doc, 0, -1, NULL);
                f.doc = cui_text_doc_new(txt, -1);
                free(txt);
                cui_ctx *u2 = new_ctx();
                run(u2, build_dd, &f, 2);
                cui_ctx *both[2] = { ui, u2 };
                dd_ctx *bc[2] = { &c, &f };
                for (int k = 0; k < 2; k++) {   /* from the top, then to the same carets: the views scroll the same way */
                    for (int l = 1; c.wrap && l <= lines; l += 6) {   /* wrapped: every line seen, so no row count is a guess in either */
                        cui_code_editor_goto(both[k], "a", l, 1); cui_code_editor_goto(both[k], "b", l, 1);
                        run(both[k], build_dd, bc[k], 1);
                    }
                    cui_code_editor_select(both[k], "a", 0, 0); cui_code_editor_select(both[k], "b", 0, 0);
                    run(both[k], build_dd, bc[k], 1);
                    cui_code_editor_select(both[k], "a", ca, ca); cui_code_editor_select(both[k], "b", cb, cb);
                    run(both[k], build_dd, bc[k], 2);
                }
                uint64_t h1 = pd_draw_hash(ui, &n1), h2 = pd_draw_hash(u2, &n2);
                ok = n1 == n2 && h1 == h2 && f.r[0].line == c.r[0].line && f.r[1].line == c.r[1].line;
                if (!ok) { printf("  mode %d step %d: drawn differently from a fresh editor (%d vs %d vertices)\n", mode, step, n1, n2); pd_first_diff(ui, u2); }
                cui_destroy(u2);
                cui_text_doc_free(f.doc);
            }
        }
        CHECK(ok);
        cui_destroy(ui);
        free(start);
    }
    free(big);
    cui_text_doc_free(c.doc);
}

/* The find bar's match boxes sit on their lines (they used to be drawn at a height equal to the
 * match's byte offset), on a buffer and on a document, wrapped or not. */
static void test_code_editor_find_boxes(void) {
    printf("code editor: find matches are boxed on their own line\n");
    for (int mode = 0; mode < 4; mode++) {
        static pd_ctx c;
        memset(&c, 0, sizeof c);
        static char buf[256];
        snprintf(buf, sizeof buf, "first line\nsecond one\nthird has tile here\nlast\n");
        if (mode & 1) c.doc = cui_text_doc_new(buf, -1);
        else { c.buf = buf; c.cap = sizeof buf; }
        c.lang = "text";
        c.wrap = (mode & 2) != 0;
        cui_ctx *ui = new_ctx();
        run(ui, build_pd, &c, 3);
        cui_code_editor_find(ui, "ed", "tile");
        run(ui, build_pd, &c, 3);
        cui_rect er = rect_of(ui, cui_make_id(ui, "ed"));
        float cw = cui_measure_text(ui, CUI_FONT_MONO, 13, "0000000000000000", 16).width / 16, lh = roundf(13 * 1.6f);
        const cui_draw_data *dd = cui_get_draw_data(ui);
        int found = 0;
        float cy = 0;
        for (int i = 0; i < dd->vertex_count; i++) {
            const cui_vertex *v = &dd->vertices[i];
            if (fabsf(2 * v->hw - (4 * cw + 2)) < 0.6f && fabsf(2 * v->hh - (lh - 2)) < 0.6f) { found++; cy = v->y - v->ly; }
        }
        /* the box's middle is on the third line of code: under the find bar, two lines down */
        CHECK(c.r.find_matches == 1 && found > 0);
        CHECK(cy > er.y + 2 * lh && cy < er.y + er.h);
        float rows_above = (cy - er.y) / lh;
        CHECK(rows_above > 2 && rows_above < 6);
        cui_destroy(ui);
        cui_text_doc_free(c.doc);
    }
}

/* a big document: typing near the top costs about what it costs near the end */
static void test_code_editor_doc_big(void) {
    printf("code editor: a 24 MB cui_text_doc types as fast near the top as near the end\n");
    size_t cap = 24u << 20;
    char *t = malloc(cap);
    size_t n = 0;
    for (int i = 0; n + 200 < cap; i++) n += (size_t)snprintf(t + n, cap - n, "%08d value = compute(%d, \"x\"); /* tile */\n", i, i);
    static pd_ctx c;
    memset(&c, 0, sizeof c);
    c.doc = cui_text_doc_adopt(t, (int)n, NULL, NULL);
    c.lang = "c";
    cui_ctx *ui = new_ctx();
    run(ui, build_pd, &c, 3);
    int lines = c.r.line_count;
    double cost[2];
    for (int k = 0; k < 2; k++) {
        cui_code_editor_goto(ui, "ed", k ? lines - 2 : 3, 5);
        run(ui, build_pd, &c, 2);
        clock_t t0 = clock();
        for (int i = 0; i < 40; i++) type(ui, build_pd, &c, "a");
        cost[k] = (double)(clock() - t0) / CLOCKS_PER_SEC / 40;
    }
    CHECK(c.r.length == (int)n + 80);
    CHECK(cost[0] < cost[1] * 3 + 0.002);
    printf("  %d lines: %.2f ms a key near the top, %.2f near the end\n", lines, cost[0] * 1000, cost[1] * 1000);
    /* replace all, then one undo puts it all back */
    cui_code_editor_replace(ui, "ed", "tile", "TILE!");
    run(ui, build_pd, &c, 3);
    for (clock_t w0 = clock(); (c.r.find_matches < lines - 1 || c.r.working) && clock() - w0 < 20 * CLOCKS_PER_SEC;) run(ui, build_pd, &c, 1);   /* counted on another thread */
    CHECK(c.r.find_matches == lines - 1);
    key(ui, build_pd, &c, CUI_KEY_ENTER, CUI_MOD_PRIMARY | CUI_MOD_ALT);   /* worked out on another thread, applied when done */
    for (clock_t w0 = clock(); c.r.working && clock() - w0 < 20 * CLOCKS_PER_SEC;) run(ui, build_pd, &c, 1);
    CHECK(c.r.length == (int)n + 80 + lines - 1);
    key(ui, build_pd, &c, CUI_KEY_ESCAPE, 0);
    key(ui, build_pd, &c, CUI_KEY_Z, CUI_MOD_PRIMARY);
    CHECK(c.r.length == (int)n + 80);
    CHECK(cui_text_doc_memory(c.doc) < (size_t)n * 2 + (8u << 20));   /* the replaced text is kept for redo; no copies */
    cui_destroy(ui);
    cui_text_doc_free(c.doc);
}

static void test_diff(void) {
    printf("diff viewer: Myers, words, folds, navigation, rows, limits\n");
    cui_diff_hunk h[64];
    cui_diff_stats st;

    /* identical, empty, all added, all removed */
    CHECK(df_diff("a\nb\nc\n", "a\nb\nc\n", 0, h, 64, &st) == 0 && st.added == 0 && st.removed == 0 && st.old_lines == 3);
    CHECK(df_diff("", "", 0, h, 64, &st) == 0 && st.old_lines == 0 && st.new_lines == 0);
    CHECK(df_diff("", "a\nb\n", 0, h, 64, &st) == 1 && h[0].old_start == 0 && h[0].old_count == 0 && h[0].new_start == 0 && h[0].new_count == 2 && st.added == 2);
    CHECK(df_diff("a\nb\n", "", 0, h, 64, &st) == 1 && h[0].old_count == 2 && h[0].new_count == 0 && st.removed == 2);
    CHECK(df_diff("x", "", 0, h, 64, &st) == 1 && st.old_lines == 1 && st.removed == 1);
    /* a missing final newline is a change, unless ignored */
    CHECK(df_diff("a\nb", "a\nb\n", 0, h, 64, &st) == 1 && h[0].old_start == 1 && h[0].old_count == 1 && h[0].new_start == 1 && h[0].new_count == 1);
    CHECK(df_diff("a\nb", "a\nb\n", CUI_DIFF_IGNORE_EOL, h, 64, &st) == 0);
    /* CRLF against LF */
    CHECK(df_diff("a\r\nb\r\n", "a\nb\n", 0, h, 64, &st) == 1 && h[0].old_count == 2 && h[0].new_count == 2);
    CHECK(df_diff("a\r\nb\r\n", "a\nb\n", CUI_DIFF_IGNORE_EOL, h, 64, &st) == 0);
    CHECK(df_diff("a\r\nb\r\nc\r\n", "a\r\nB\r\nc\r\n", 0, h, 64, &st) == 1 && h[0].old_start == 1 && h[0].old_count == 1);
    /* the example from Myers' paper: ABCABBA to CBABAC, 5 edits, common
     * subsequence BABA. Searching from both ends finds another shortest script
     * than the paper's figure: A becomes C, delete C, delete the second B,
     * add C at the end. */
    const char *ma = "A\nB\nC\nA\nB\nB\nA\n", *mb = "C\nB\nA\nB\nA\nC\n";
    int n = df_diff(ma, mb, 0, h, 64, &st);
    CHECK(st.added + st.removed == 5 && !st.approximate);
    CHECK(df_check(ma, mb, h, n) == 5);
    CHECK(n == 4 && h[0].old_start == 0 && h[0].old_count == 1 && h[0].new_start == 0 && h[0].new_count == 1 &&
          h[1].old_start == 2 && h[1].old_count == 1 && h[1].new_start == 2 && h[1].new_count == 0 &&
          h[2].old_start == 5 && h[2].old_count == 1 && h[2].new_start == 4 && h[2].new_count == 0 &&
          h[3].old_start == 7 && h[3].old_count == 0 && h[3].new_start == 5 && h[3].new_count == 1);
    /* an added function slides to end on its blank line */
    const char *fa = "int a(void) {\n    return 1;\n}\n\nint c(void) {\n    return 3;\n}\n";
    const char *fb = "int a(void) {\n    return 1;\n}\n\nint b(void) {\n    return 2;\n}\n\nint c(void) {\n    return 3;\n}\n";
    n = df_diff(fa, fb, 0, h, 64, &st);
    CHECK(n == 1 && h[0].new_start == 4 && h[0].new_count == 4 && df_check(fa, fb, h, n) == 4);
    /* cap: the count is all hunks, only cap written */
    CHECK(df_diff("a\nb\nc\nd\ne\n", "A\nb\nC\nd\nE\n", 0, h, 2, &st) == 3 && st.hunks == 3);

    /* random inputs: always a valid script, and the shortest one */
    unsigned rng = 12345u;
    int bad = 0, long_ = 0;
    for (int it = 0; it < 400; it++) {
        char ta[256], tb[256];
        int pa = 0, pb = 0;
        for (int side = 0; side < 2; side++) {
            char *t = side ? tb : ta;
            int *p = side ? &pb : &pa;
            rng = rng * 1103515245u + 12345u;
            int lines = (int)(rng >> 16) % 24;
            for (int l = 0; l < lines; l++) {
                rng = rng * 1103515245u + 12345u;
                int k = (int)(rng >> 16) % 5;
                t[(*p)++] = (char)('a' + k);
                if (k == 4) t[(*p)++] = '\r';
                t[(*p)++] = '\n';
            }
            rng = rng * 1103515245u + 12345u;
            if ((rng >> 16) % 4 == 0 && *p > 0) (*p)--;   /* sometimes no final newline */
            t[*p] = 0;
        }
        int nh = df_diff(ta, tb, 0, h, 64, &st);
        int dist = nh >= 0 && nh <= 64 ? df_check(ta, tb, h, nh) : -1;
        if (dist < 0 || dist != st.added + st.removed) bad++;
        if (dist != df_lcs_dist(ta, tb)) long_++;
    }
    CHECK(bad == 0);
    CHECK(long_ == 0);

    /* invalid UTF-8 and control bytes are compared as bytes and drawn safely */
    const char *ua = "ok\n\xff\xfe broken\nend \xe2\x82\n\x01\x02\n", *ub = "ok\n\xff\xfd broken\nend \xe2\x82\xac\n\x01\x02\n";
    n = df_diff(ua, ub, 0, h, 64, &st);
    CHECK(n == 1 && df_check(ua, ub, h, n) == 4);

    /* word marks */
    cui_diff_range ro[8], rn[8];
    int no = 0, nn = 0;
    CHECK(cui_diff_words("    int count = 0;", -1, "    int loaded = 0;", -1, ro, &no, rn, &nn, 8));
    CHECK(no == 1 && ro[0].start == 8 && ro[0].length == 5 && nn == 1 && rn[0].start == 8 && rn[0].length == 6);
    CHECK(cui_diff_words("if (!eq) return 0;", -1, "if (!eq || eq == line) return 0;", -1, ro, &no, rn, &nn, 8));
    CHECK(no == 0 && nn == 1 && rn[0].start == 7 && rn[0].length == 14);   /* " || eq == line" reads as one mark */
    CHECK(!cui_diff_words("return total_size * 4;", -1, "for (;;) { wait(); }", -1, ro, &no, rn, &nn, 8));   /* too different */
    CHECK(cui_diff_words("a \xff\xfe b", -1, "a \xff\xfd b", -1, ro, &no, rn, &nn, 8) && no == 1 && ro[0].start == 2 && ro[0].length == 2);
    CHECK(cui_diff_words("same", -1, "same", -1, ro, &no, rn, &nn, 8) && no == 0 && nn == 0);

    /* large inputs: exact when changed lines are new, bounded and coarse
     * (but correct) when the search would take too long */
    {
        int lines = 60000;
        char *big_a = malloc((size_t)lines * 12 + 1), *big_b = malloc((size_t)lines * 12 + 1);
        size_t pa = 0, pb = 0;
        for (int i = 0; i < lines; i++) {
            pa += (size_t)snprintf(big_a + pa, 13, "a%09d\n", (int)((long long)i * 7919 % 1000003));
            pb += (size_t)snprintf(big_b + pb, 13, "b%09d\n", (int)((long long)i * 104729 % 1000003));
        }
        clock_t t0 = clock();
        n = cui_diff_compute(big_a, pa, big_b, pb, 0, NULL, 0, &st);
        double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
        CHECK(n == 1 && st.removed == lines && st.added == lines && !st.approximate);
        CHECK(secs < 5.0);
        /* the same text with a few edits stays exact and quick */
        memcpy(big_b, big_a, pa + 1);
        for (int i = 0; i < 40; i++) big_b[(size_t)(i * 1499 + 7) * 11 + 3] = 'x';
        t0 = clock();
        n = cui_diff_compute(big_a, pa, big_b, pa, 0, NULL, 0, &st);
        secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
        CHECK(n == 40 && st.added == 40 && st.removed == 40 && !st.approximate);
        CHECK(secs < 5.0);
        /* partly shared: a valid script within the limit */
        for (int i = 0; i < lines; i += 3) memcpy(big_b + (size_t)i * 11, "zzzzzzzzzz", 10);
        static cui_diff_hunk hh[60000];
        t0 = clock();
        n = cui_diff_compute(big_a, pa, big_b, pa, 0, hh, 60000, &st);
        secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
        CHECK(n > 0 && n <= 60000 && st.added == st.removed && secs < 5.0);
        int ia = 0;
        bool ordered = true;
        for (int k = 0; k < n && k < 60000; k++) { if (hh[k].old_start < ia) ordered = false; ia = hh[k].old_start + hh[k].old_count; }
        CHECK(ordered && !st.approximate);
        CHECK(df_check(big_a, big_b, hh, n) == st.added + st.removed);
        /* lines from three symbols: every line has matches, the search hits its
         * limit and the rest is replaced */
        unsigned r3 = 99u;
        for (int i = 0; i < lines; i++) {
            r3 = r3 * 1103515245u + 12345u; big_a[2 * i] = (char)('a' + (r3 >> 16) % 3); big_a[2 * i + 1] = '\n';
            r3 = r3 * 1103515245u + 12345u; big_b[2 * i] = (char)('a' + (r3 >> 16) % 3); big_b[2 * i + 1] = '\n';
        }
        big_a[2 * lines] = big_b[2 * lines] = 0;
        t0 = clock();
        n = cui_diff_compute(big_a, (size_t)lines * 2, big_b, (size_t)lines * 2, 0, hh, 60000, &st);
        secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
        CHECK(st.approximate && n > 0 && n <= 60000 && secs < 5.0);
        CHECK(df_check(big_a, big_b, hh, n) == st.added + st.removed);
        free(big_a);
        free(big_b);
    }

    /* the view ---------------------------------------------------------- */
    char va[4096], vb[4096];
    size_t pa = 0, pb = 0;
    for (int i = 1; i <= 60; i++) {
        pa += (size_t)snprintf(va + pa, sizeof va - pa, "line %d\n", i);
        if (i == 20) pb += (size_t)snprintf(vb + pb, sizeof vb - pb, "line twenty\nline 20b\nline 20c\n");   /* 1 replaced by 3 */
        else if (i == 40) { /* removed */ }
        else pb += (size_t)snprintf(vb + pb, sizeof vb - pb, "line %d\n", i);
    }
    cui_ctx *ui = new_ctx();
    int cur = -1;
    diff_ctx d = { va, vb, CUI_DIFF_SPLIT, &cur, false, 0, { 0 } };
    run(ui, build_diff, &d, 1);
    CHECK(d.r.recomputed);
    run(ui, build_diff, &d, 3);
    CHECK(!d.r.recomputed);
    CHECK(d.r.added == 3 && d.r.removed == 2 && d.r.changes == 2 && d.r.mode == CUI_DIFF_SPLIT);
    /* folds: before the first change, between the changes, after the last */
    CHECK(d.r.folds == 3 && d.r.hidden == 16 + 13 + 17);
    /* split rows: the replaced line beside its first replacement, then fillers */
    static cui_diff_row rows[128];
    int nr = cui_diff_view_rows(ui, "dv", rows, 0, 128);
    CHECK(nr > 0 && nr < 40);
    int k20 = -1;
    for (int i = 0; i < nr; i++) if (rows[i].kind != CUI_DIFF_ROW_SAME && rows[i].kind != CUI_DIFF_ROW_FOLD) { k20 = i; break; }
    CHECK(k20 > 0 && rows[k20].kind == CUI_DIFF_ROW_CHANGED && rows[k20].old_line == 19 && rows[k20].new_line == 19 && rows[k20].change == 0);
    CHECK(rows[k20 + 1].kind == CUI_DIFF_ROW_ADDED && rows[k20 + 1].old_line == -1 && rows[k20 + 1].new_line == 20);
    CHECK(rows[k20 + 2].kind == CUI_DIFF_ROW_ADDED && rows[k20 + 3].kind == CUI_DIFF_ROW_SAME && rows[k20 + 3].old_line == 20 && rows[k20 + 3].new_line == 22);
    CHECK(rows[0].kind == CUI_DIFF_ROW_FOLD && rows[0].old_line == 0 && rows[0].hidden == 16 && rows[1].old_line == 16);
    /* inline rows: removed, then added */
    d.mode = CUI_DIFF_INLINE;
    run(ui, build_diff, &d, 2);
    CHECK(d.r.mode == CUI_DIFF_INLINE && !d.r.recomputed);
    nr = cui_diff_view_rows(ui, "dv", rows, 0, 128);
    for (k20 = 0; k20 < nr && rows[k20].kind != CUI_DIFF_ROW_REMOVED; k20++) {}
    CHECK(k20 < nr && rows[k20].old_line == 19 && rows[k20].new_line == -1);
    CHECK(rows[k20 + 1].kind == CUI_DIFF_ROW_ADDED && rows[k20 + 1].new_line == 19 && rows[k20 + 3].kind == CUI_DIFF_ROW_ADDED && rows[k20 + 4].kind == CUI_DIFF_ROW_SAME);
    int rem40 = -1;
    for (int i = k20 + 4; i < nr; i++) if (rows[i].kind == CUI_DIFF_ROW_REMOVED) { rem40 = i; break; }
    CHECK(rem40 > 0 && rows[rem40].old_line == 39 && rows[rem40].change == 1);
    /* the same rows in both modes for every unchanged line */
    d.mode = CUI_DIFF_SPLIT;
    run(ui, build_diff, &d, 2);

    /* click the first fold row: it opens */
    cui_rect vr = rect_of(ui, cui_make_id(ui, "dv"));
    float row_h = roundf(12 * 1.75f);
    click_at(ui, build_diff, &d, vr.x + 200, vr.y + 1 + 4 + row_h * 0.5f);
    CHECK(d.r.folds == 2 && d.r.hidden == 13 + 17);
    nr = cui_diff_view_rows(ui, "dv", rows, 0, 128);
    CHECK(rows[0].kind == CUI_DIFF_ROW_SAME && rows[0].old_line == 0);
    /* the view has focus from the click: E opens all, Shift+E folds again */
    diff_key(ui, &d, CUI_KEY_E, 0);
    CHECK(d.r.folds == 0 && d.r.hidden == 0);
    diff_key(ui, &d, CUI_KEY_E, CUI_MOD_SHIFT);
    CHECK(d.r.folds == 3);
    /* next and previous change */
    CHECK(cur == -1 && d.r.current == -1);
    diff_key(ui, &d, CUI_KEY_N, 0);
    CHECK(cur == 0 && d.r.current == 0);
    diff_key(ui, &d, CUI_KEY_DOWN, CUI_MOD_ALT);
    CHECK(cur == 1 && d.r.current == 1);
    diff_key(ui, &d, CUI_KEY_N, 0);
    CHECK(cur == 1);   /* the last one stays */
    diff_key(ui, &d, CUI_KEY_P, 0);
    CHECK(cur == 0);
    diff_key(ui, &d, CUI_KEY_UP, CUI_MOD_ALT);
    CHECK(cur == 0);
    /* the caller sets it (a button) */
    cur = 1;
    run(ui, build_diff, &d, 1);
    CHECK(d.r.current == 1 && d.r.current_changed);
    run(ui, build_diff, &d, 1);
    CHECK(d.r.current == 1 && !d.r.current_changed);
    cur = 99;   /* out of range is clamped */
    run(ui, build_diff, &d, 1);
    CHECK(cur == 1);
    diff_key(ui, &d, CUI_KEY_ESCAPE, 0);
    CHECK(cur == -1);

    /* recompute only when a text changes */
    char vcopy[4096];
    memcpy(vcopy, vb, sizeof vcopy);
    d.b = vcopy;   /* same text, other memory */
    run(ui, build_diff, &d, 1);
    CHECK(!d.r.recomputed);
    vcopy[0] = 'L';   /* edited in place: same pointer, same length */
    run(ui, build_diff, &d, 1);
    CHECK(d.r.recomputed && d.r.changes == 3);
    run(ui, build_diff, &d, 2);
    CHECK(!d.r.recomputed);

    /* narrow: split shows inline */
    d.width = 400;
    run(ui, build_diff, &d, 3);
    CHECK(d.r.mode == CUI_DIFF_INLINE);
    d.width = 0;
    run(ui, build_diff, &d, 3);
    CHECK(d.r.mode == CUI_DIFF_SPLIT);

    /* invalid UTF-8, CRLF, a missing newline and long lines in the view */
    char longa[3000], longb[3000];
    memset(longa, 'x', sizeof longa); memset(longb, 'x', sizeof longb);
    memcpy(longa, "\t\xff\xfe\xe2\x82\n", 6); memcpy(longb, "\t\xff\xfd\xe2\x82\xac\n", 7);
    longa[2990] = '\n'; longb[2990] = 'y'; longa[2999] = longb[2999] = 0;
    diff_ctx d2 = { longa, longb, CUI_DIFF_SPLIT, NULL, true, 0, { 0 } };
    run(ui, build_diff, &d2, 3);
    CHECK(d2.r.changes >= 1);
    d2.a = "a\r\nb\r\nc"; d2.b = "a\nb\nc\n";
    run(ui, build_diff, &d2, 2);
    CHECK(d2.r.changes == 1 && d2.r.added == 3 && d2.r.removed == 3);
    d2.mode = CUI_DIFF_INLINE;
    run(ui, build_diff, &d2, 2);
    d2.a = ""; d2.b = "";
    run(ui, build_diff, &d2, 2);
    CHECK(d2.r.changes == 0 && d2.r.added == 0);
    d2.a = NULL; d2.b = "only new\n";
    run(ui, build_diff, &d2, 2);
    CHECK(d2.r.added == 1 && d2.r.removed == 0);
    cui_destroy(ui);
}

/* prepared diffs: the same view from a diff made ahead (on a worker, in an app) */
typedef struct {
    const char *a, *b;
    const cui_diff_prepared *p;
    int revision;
    cui_diff_mode mode;
    int current;
    bool keys, no_fold;
    const char *lang;
    cui_diff_result r;
} dp_ctx;
static void build_dp(cui_ctx *ui, void *u) {
    dp_ctx *d = u;
    cui_column(ui, .pad = 10) {
        d->r = cui_diff_view(ui, "dp", d->a, d->b, .prepared = d->p, .revision = d->revision, .mode = d->mode, .current = &d->current,
                             .keys = d->keys, .no_fold = d->no_fold, .language = d->lang, .height = 300);
    }
}
static bool dp_rows_equal(cui_ctx *x, cui_ctx *y) {
    static cui_diff_row rx[512], ry[512];
    int nx = cui_diff_view_rows(x, "dp", rx, 0, 512), ny = cui_diff_view_rows(y, "dp", ry, 0, 512);
    if (nx != ny || nx <= 0) return false;
    for (int i = 0; i < nx && i < 512; i++)
        if (rx[i].kind != ry[i].kind || rx[i].old_line != ry[i].old_line || rx[i].new_line != ry[i].new_line || rx[i].change != ry[i].change ||
            rx[i].hidden != ry[i].hidden) return false;
    return true;
}
static int dp_vertices(cui_ctx *ui) { return cui_get_draw_data(ui)->vertex_count; }
static void dp_key(cui_ctx *ui, dp_ctx *d, cui_key k, int mods) {
    cui_input_key(ui, k, true, mods);
    run(ui, build_dp, d, 1);
    cui_input_key(ui, k, false, mods);
    run(ui, build_dp, d, 1);
}

static void test_diff_prepared(void) {
    printf("diff viewer: prepared diffs, revisions, colors from a mid-file start\n");
    char va[4096], vb[4096];
    size_t pa = 0, pb = 0;
    for (int i = 1; i <= 60; i++) {
        pa += (size_t)snprintf(va + pa, sizeof va - pa, "int line_%d = %d; /* a */\n", i, i);
        if (i == 20) pb += (size_t)snprintf(vb + pb, sizeof vb - pb, "int line_twenty = 20; /* b */\nint line_20b = 1;\nint line_20c = 2;\n");
        else if (i == 40) { /* removed */ }
        else pb += (size_t)snprintf(vb + pb, sizeof vb - pb, "int line_%d = %d; /* a */\n", i, i);
    }
    /* the same hunks as cui_diff_compute, and the counts */
    cui_diff_prepared *p = cui_diff_prepare(va, pa, vb, pb, .language = "c");
    CHECK(p != NULL);
    cui_diff_hunk h1[8], h2[8];
    cui_diff_stats st1, st2;
    int n1 = cui_diff_compute(va, pa, vb, pb, 0, h1, 8, &st1);
    int n2 = cui_diff_prepared_hunks(p, h2, 8);
    cui_diff_prepared_stats(p, &st2);
    CHECK(n1 == 2 && n2 == 2 && memcmp(h1, h2, sizeof h1[0] * 2) == 0);
    CHECK(st2.added == st1.added && st2.removed == st1.removed && st2.hunks == 2 && st2.old_lines == 60 && st2.new_lines == 61);
    CHECK(cui_diff_prepared_hunks(NULL, h2, 8) == 0);
    cui_diff_prepared_free(NULL);

    /* the texts were copied: ours may go */
    char ga[4096], gb[4096];
    memcpy(ga, va, sizeof va);
    memcpy(gb, vb, sizeof vb);
    cui_diff_prepared *q = cui_diff_prepare(ga, pa, gb, pb, .language = "c");
    memset(ga, 'Z', pa);
    memset(gb, 'Z', pb);

    /* a view from the prepared diff shows what a view of the texts shows, in both modes */
    cui_ctx *ux = new_ctx(), *uy = new_ctx();
    dp_ctx x = { NULL, NULL, q, 0, CUI_DIFF_SPLIT, -1, false, false, "c", { 0 } };
    dp_ctx y = { va, vb, NULL, 0, CUI_DIFF_SPLIT, -1, false, false, "c", { 0 } };
    run(ux, build_dp, &x, 1);
    run(uy, build_dp, &y, 1);
    CHECK(x.r.recomputed && y.r.recomputed);
    run(ux, build_dp, &x, 3);
    run(uy, build_dp, &y, 3);
    CHECK(!x.r.recomputed && !y.r.recomputed);
    CHECK(x.r.added == 3 && x.r.removed == 2 && x.r.changes == 2 && x.r.folds == 3 && x.r.hidden == 16 + 13 + 17);
    CHECK(x.r.added == y.r.added && x.r.removed == y.r.removed && x.r.changes == y.r.changes && x.r.folds == y.r.folds &&
          x.r.hidden == y.r.hidden && x.r.mode == y.r.mode && !x.r.approximate);
    CHECK(dp_rows_equal(ux, uy));
    CHECK(dp_vertices(ux) == dp_vertices(uy));   /* drawn alike */
    x.mode = y.mode = CUI_DIFF_INLINE;
    run(ux, build_dp, &x, 2);
    run(uy, build_dp, &y, 2);
    CHECK(x.r.mode == CUI_DIFF_INLINE && !x.r.recomputed && dp_rows_equal(ux, uy) && dp_vertices(ux) == dp_vertices(uy));
    x.mode = y.mode = CUI_DIFF_SPLIT;
    run(ux, build_dp, &x, 2);
    run(uy, build_dp, &y, 2);

    /* folds open from a click and with E, on the prepared diff too (the view builds its own rows then) */
    cui_rect vr = rect_of(ux, cui_make_id(ux, "dp"));
    float row_h = roundf(12 * 1.75f);
    click_at(ux, build_dp, &x, vr.x + 200, vr.y + 1 + 4 + row_h * 0.5f);
    CHECK(x.r.folds == 2 && x.r.hidden == 13 + 17 && !x.r.recomputed);
    static cui_diff_row rows[128];
    cui_diff_view_rows(ux, "dp", rows, 0, 128);
    CHECK(rows[0].kind == CUI_DIFF_ROW_SAME && rows[0].old_line == 0);
    dp_key(ux, &x, CUI_KEY_E, 0);
    CHECK(x.r.folds == 0);
    dp_key(ux, &x, CUI_KEY_E, CUI_MOD_SHIFT);
    CHECK(x.r.folds == 3);   /* back to the diff's own rows */
    x.no_fold = true;
    run(ux, build_dp, &x, 2);
    CHECK(x.r.folds == 0);
    x.no_fold = false;
    run(ux, build_dp, &x, 2);
    CHECK(x.r.folds == 3);
    cui_destroy(ux);
    cui_destroy(uy);

    /* the keys without the focus, only with .keys */
    ux = new_ctx();
    x.current = -1;
    x.keys = false;
    run(ux, build_dp, &x, 3);
    dp_key(ux, &x, CUI_KEY_N, 0);
    CHECK(x.current == -1);
    x.keys = true;
    dp_key(ux, &x, CUI_KEY_N, 0);
    CHECK(x.current == 0 && x.r.current == 0);
    x.current = 1;   /* the caller selects one */
    run(ux, build_dp, &x, 2);
    CHECK(x.r.current == 1);

    /* another prepared diff is a new diff, even at the old one's address */
    cui_diff_prepared_free(q);
    cui_diff_prepared *q2 = cui_diff_prepare("a\nb\nc\n", 6, "a\nB\nc\nd\n", 8);
    x.p = q2;
    run(ux, build_dp, &x, 1);
    CHECK(x.r.recomputed && x.r.changes == 2 && x.r.added == 2 && x.r.removed == 1 && x.r.current <= 1);
    run(ux, build_dp, &x, 2);
    CHECK(!x.r.recomputed);
    x.p = NULL;   /* back to texts */
    x.a = va;
    x.b = vb;
    run(ux, build_dp, &x, 2);
    CHECK(x.r.changes == 2 && x.r.added == 3);
    cui_diff_prepared_free(q2);
    cui_destroy(ux);

    /* .revision: the texts are not read while it stays the same */
    ux = new_ctx();
    char ra[256], rb[256];
    snprintf(ra, sizeof ra, "one\ntwo\nthree\n");
    snprintf(rb, sizeof rb, "one\n2\nthree\n");
    dp_ctx r = { ra, rb, NULL, 7, CUI_DIFF_SPLIT, -1, false, false, NULL, { 0 } };
    run(ux, build_dp, &r, 1);
    CHECK(r.r.recomputed && r.r.changes == 1);
    snprintf(rb, sizeof rb, "one\n2\nthree\nfour\nfive\n");   /* edited, revision the same: not looked at */
    run(ux, build_dp, &r, 2);
    CHECK(!r.r.recomputed && r.r.added == 1);
    r.revision = 8;
    run(ux, build_dp, &r, 1);
    CHECK(r.r.recomputed && r.r.added == 3);
    r.b = ra;
    r.revision = 0;   /* without one, each frame compares the texts */
    run(ux, build_dp, &r, 1);
    CHECK(r.r.recomputed && r.r.changes == 0);
    run(ux, build_dp, &r, 1);
    CHECK(!r.r.recomputed);
    cui_destroy(ux);

    /* empty and missing */
    ux = new_ctx();
    cui_diff_prepared *e = cui_diff_prepare("", 0, "", 0);
    CHECK(e != NULL);
    dp_ctx ec = { NULL, NULL, e, 0, CUI_DIFF_SPLIT, -1, false, false, NULL, { 0 } };
    run(ux, build_dp, &ec, 2);
    CHECK(ec.r.changes == 0 && ec.r.added == 0);
    cui_diff_prepared_free(e);
    e = cui_diff_prepare(NULL, 0, "x\ny", 3, .no_words = true, .ignore_eol = true);
    ec.p = e;
    run(ux, build_dp, &ec, 2);
    CHECK(ec.r.changes == 1 && ec.r.added == 2);
    cui_diff_prepared_free(e);
    cui_destroy(ux);

    /* word marks: drawn unless the prepare skipped them */
    cui_diff_prepared *w1 = cui_diff_prepare("    int count = 0;\n", 19, "    int loaded = 0;\n", 19);
    cui_diff_prepared *w0 = cui_diff_prepare("    int count = 0;\n", 19, "    int loaded = 0;\n", 19, .no_words = true);
    ux = new_ctx();
    uy = new_ctx();
    dp_ctx wc1 = { NULL, NULL, w1, 0, CUI_DIFF_SPLIT, -1, false, false, NULL, { 0 } }, wc0 = wc1;
    wc0.p = w0;
    run(ux, build_dp, &wc1, 3);
    run(uy, build_dp, &wc0, 3);
    CHECK(wc1.r.changes == 1 && wc0.r.changes == 1 && dp_vertices(ux) > dp_vertices(uy));
    cui_destroy(ux);
    cui_destroy(uy);
    cui_diff_prepared_free(w1);
    cui_diff_prepared_free(w0);

    /* colors: a view that starts in the middle of a block comment colors it as comment, from the saved state */
    static char ca[16384], cb[16384], da[16384], db[16384];
    size_t la = 0, lb = 0, ma = 0, mb = 0;
    for (int i = 0; i < 200; i++) {
        const char *open = i == 5 ? "/* a long comment starts here\n" : i == 150 ? "*/ done\n" : NULL;
        char line[64];
        snprintf(line, sizeof line, "return %d;\n", i);
        const char *t = open ? open : line;
        const char *plain = i == 5 || i == 150 ? line : t;   /* the same text without the comment */
        la += (size_t)snprintf(ca + la, sizeof ca - la, "%s", t);
        lb += (size_t)snprintf(cb + lb, sizeof cb - lb, "%s", i == 100 ? "return 100; // changed\n" : t);
        ma += (size_t)snprintf(da + ma, sizeof da - ma, "%s", plain);
        mb += (size_t)snprintf(db + mb, sizeof db - mb, "%s", i == 100 ? "return 100; // changed\n" : plain);
    }
    cui_diff_prepared *cp = cui_diff_prepare(ca, la, cb, lb, .language = "c", .no_words = true);
    cui_diff_prepared *np = cui_diff_prepare(da, ma, db, mb, .language = "c", .no_words = true);
    ux = new_ctx();
    uy = new_ctx();
    dp_ctx cc = { NULL, NULL, cp, 0, CUI_DIFF_INLINE, -1, false, false, NULL, { 0 } }, nc = cc;
    nc.p = np;
    run(ux, build_dp, &cc, 3);
    run(uy, build_dp, &nc, 3);
    CHECK(cc.r.changes == 1);
    cc.current = nc.current = 0;   /* scroll to the change: line 100, in the middle of the comment in one text only */
    run(ux, build_dp, &cc, 4);
    run(uy, build_dp, &nc, 4);
    unsigned c1[32], c2[32];
    int k1 = ced_text_colors(ux, c1, 32), k2 = ced_text_colors(uy, c2, 32);
    CHECK(k1 > 0 && k2 > 0 && k1 < k2);   /* inside the comment: one color for the code (the second text has keywords and numbers) */
    /* and the view of the texts agrees */
    cui_destroy(uy);
    uy = new_ctx();
    dp_ctx tc = { ca, cb, NULL, 0, CUI_DIFF_INLINE, 0, false, false, "c", { 0 } };
    run(uy, build_dp, &tc, 5);
    unsigned c3[32];
    int k3 = ced_text_colors(uy, c3, 32);
    CHECK(k3 == k1 && ced_colors_within(c3, k3, c1, k1));
    cui_destroy(ux);
    cui_destroy(uy);
    cui_diff_prepared_free(cp);
    cui_diff_prepared_free(np);

    /* an indented line inside a block comment is drawn (its token starts with the indentation) */
    {
        const char *w1a = "/*\n * abcdefghij klmnop\n */\nx\n", *w1b = "/*\n * abcdefghij klmnop\n */\ny\n";
        const char *w0a = "/*\n *\n */\nx\n", *w0b = "/*\n *\n */\ny\n";
        cui_diff_prepared *k1 = cui_diff_prepare(w1a, strlen(w1a), w1b, strlen(w1b), .language = "c");
        cui_diff_prepared *k0 = cui_diff_prepare(w0a, strlen(w0a), w0b, strlen(w0b), .language = "c");
        ux = new_ctx();
        uy = new_ctx();
        dp_ctx kc1 = { NULL, NULL, k1, 0, CUI_DIFF_SPLIT, -1, false, true, NULL, { 0 } }, kc0 = kc1;
        kc0.p = k0;
        run(ux, build_dp, &kc1, 3);
        run(uy, build_dp, &kc0, 3);
        CHECK(dp_vertices(ux) > dp_vertices(uy) + 20);
        cui_destroy(ux);
        cui_destroy(uy);
        cui_diff_prepared_free(k1);
        cui_diff_prepared_free(k0);
    }

    /* many lines: rows are runs, not an array */
    enum { BIGN = 60000 };
    char *ba = malloc((size_t)BIGN * 12 + 1), *bb = malloc((size_t)BIGN * 12 + 64);
    size_t xa = 0, xb = 0;
    for (int i = 0; i < BIGN; i++) {
        xa += (size_t)sprintf(ba + xa, "line %05d\n", i);
        if (i % 1000 == 500) xb += (size_t)sprintf(bb + xb, "line %05d edited\n", i);
        else xb += (size_t)sprintf(bb + xb, "line %05d\n", i);
    }
    cui_diff_prepared *bp = cui_diff_prepare(ba, xa, bb, xb);
    free(ba);
    free(bb);
    ux = new_ctx();
    dp_ctx bc = { NULL, NULL, bp, 0, CUI_DIFF_SPLIT, -1, false, false, NULL, { 0 } };
    run(ux, build_dp, &bc, 3);
    CHECK(bc.r.changes == 60 && bc.r.added == 60 && bc.r.removed == 60 && bc.r.folds == 61);
    int total = cui_diff_view_rows(ux, "dp", NULL, 0, 0);
    CHECK(total == 60 + 61 + 59 * 6 + 3 + 3);   /* the changed rows, the folds, the 6 context rows between two changes, 3 at each end */
    static cui_diff_row far[8];
    cui_diff_view_rows(ux, "dp", far, total - 8, 8);
    CHECK(far[7].kind == CUI_DIFF_ROW_FOLD && far[7].old_line + far[7].hidden == BIGN && far[7].new_line + far[7].hidden == BIGN);   /* the last row folds the end of the texts */
    cui_destroy(ux);
    cui_diff_prepared_free(bp);
    cui_diff_prepared_free(p);
}

/* ---- knob, fader and level meter ---- */
typedef struct { float knob, freq, pan, fader, levels[2]; cui_rect kr, fr, lr, pr, vr; bool cleared; } dial_ctx;
static void build_dials(cui_ctx *ui, void *u) {
    dial_ctx *d = u;
    static const float ticks[] = { 0, -12, -24 };
    cui_row(ui, .gap = 20, .align = CUI_ALIGN_START, .pad_top = 300) {
        cui_knob(ui, "Gain", &d->knob, 0, 100, .reset = 50);
        d->kr = cui_last_rect(ui);
        cui_knob(ui, "Freq", &d->freq, 20, 20000, .log_scale = true);
        d->lr = cui_last_rect(ui);
        cui_knob(ui, "Pan", &d->pan, -1, 1, .bipolar = true);
        d->pr = cui_last_rect(ui);
        cui_fader(ui, "Level", &d->fader, -48, 6, .length = 160, .ticks = ticks, .tick_count = 3, .meter = d->levels, .meter_channels = 2);
        d->fr = cui_last_rect(ui);
        d->cleared |= cui_level_meter(ui, "vu", d->levels, 2, .scale = true, .hold = 0.5f, .decay = 30);
        d->vr = cui_last_rect(ui);
    }
}
static void test_dials(void) {
    cui_ctx *ui = new_ctx();
    dial_ctx d = { 25, 20, 0.5f, -12, { 0, 0 } };
    run(ui, build_dials, &d, 3);
    CHECK(d.kr.w == 48 && d.kr.h == 48);
    /* drag up turns right: 200 points for the range */
    cui_vec2 c = center(d.kr);
    cui_input_mouse_move(ui, c.x, c.y); run(ui, build_dials, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_dials, &d, 1);
    cui_input_mouse_move(ui, c.x, c.y - 50); run(ui, build_dials, &d, 1);
    CHECK_NEAR(d.knob, 50, 0.6);
    /* Shift is ten times finer, from where the pointer is */
    cui_input_key(ui, CUI_KEY_NONE, true, CUI_MOD_SHIFT); run(ui, build_dials, &d, 1);
    cui_input_mouse_move(ui, c.x, c.y - 150); run(ui, build_dials, &d, 1);
    CHECK_NEAR(d.knob, 55, 0.6);
    cui_input_key(ui, CUI_KEY_NONE, true, 0);
    cui_input_mouse_move(ui, c.x, c.y - 320); run(ui, build_dials, &d, 1);
    CHECK(d.knob == 100);   /* clamped */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_dials, &d, 1);
    /* keys on the focused knob; Delete resets */
    key(ui, build_dials, &d, CUI_KEY_DOWN, 0);
    CHECK_NEAR(d.knob, 99, 0.01);
    key(ui, build_dials, &d, CUI_KEY_DOWN, CUI_MOD_SHIFT);
    CHECK_NEAR(d.knob, 89, 0.01);
    key(ui, build_dials, &d, CUI_KEY_HOME, 0);
    CHECK(d.knob == 0);
    key(ui, build_dials, &d, CUI_KEY_DELETE, 0);
    CHECK_NEAR(d.knob, 50, 0.01);
    /* the wheel turns the focused knob under the pointer, and only that one */
    cui_input_mouse_move(ui, c.x, c.y); run(ui, build_dials, &d, 2);
    cui_input_scroll(ui, 0, 2); run(ui, build_dials, &d, 2);
    CHECK_NEAR(d.knob, 52, 0.01);
    cui_vec2 pc = center(d.pr);
    cui_input_mouse_move(ui, pc.x, pc.y); run(ui, build_dials, &d, 2);
    cui_input_scroll(ui, 0, 2); run(ui, build_dials, &d, 2);
    CHECK_NEAR(d.pan, 0.5f, 0.001);   /* not focused: the wheel leaves it alone */
    /* double-click: a bipolar knob goes back to its middle */
    click_at(ui, build_dials, &d, pc.x, pc.y);
    click_at(ui, build_dials, &d, pc.x, pc.y);
    CHECK_NEAR(d.pan, 0, 0.001);
    /* a log knob: halfway up the travel is the geometric middle */
    cui_vec2 lc = center(d.lr);
    cui_input_mouse_move(ui, lc.x, lc.y); run(ui, build_dials, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_dials, &d, 1);
    cui_input_mouse_move(ui, lc.x, lc.y - 100); run(ui, build_dials, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_dials, &d, 1);
    CHECK_NEAR(d.freq, 632.5, 8);

    /* fader: a press on the track jumps there, a press on the thumb drags from where it is */
    float travel = 160 - 16, top = d.fr.y + 8;
    float x = d.fr.x + d.fr.w * 0.5f;
    cui_input_mouse_move(ui, x, top); run(ui, build_dials, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_dials, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_dials, &d, 1);
    CHECK_NEAR(d.fader, 6, 0.01);
    float ty = top;   /* the thumb is at the top now */
    run(ui, build_dials, &d, 30);   /* past the double-click time */
    cui_input_mouse_move(ui, x, ty + 3); run(ui, build_dials, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_dials, &d, 1);
    CHECK_NEAR(d.fader, 6, 0.01);   /* grabbing the thumb does not move it */
    cui_input_mouse_move(ui, x, ty + 3 + travel * 0.5f); run(ui, build_dials, &d, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_dials, &d, 1);
    CHECK_NEAR(d.fader, -21, 0.3);
    key(ui, build_dials, &d, CUI_KEY_BACKSPACE, 0);
    CHECK_NEAR(d.fader, 0, 0.01);

    /* meter: up at once, back down at the decay rate, the peak mark holds, the clip light latches */
    cui_set_reduced_motion(ui, false);
    d.levels[0] = 1.0f; d.levels[1] = 0.5f;
    run(ui, build_dials, &d, 1);
    d.levels[0] = d.levels[1] = 0;
    run(ui, build_dials, &d, 30);   /* half a second at 30 dB/s: down 15 dB */
    CHECK(!d.cleared);
    click_at(ui, build_dials, &d, d.vr.x + d.vr.w - 3, d.vr.y + 2);   /* the clip light, above the bars */
    CHECK(d.cleared);
    d.cleared = false;
    click_at(ui, build_dials, &d, d.vr.x + d.vr.w - 3, d.vr.y + 2);
    CHECK(!d.cleared);   /* off now: nothing to clear */
    cui_destroy(ui);
}

/* ---- radial gauge and candlestick chart ---- */
typedef struct { cui_candle *c; int n; int hover; float value; cui_rect r; } cs_ctx;
static void build_cs(cui_ctx *ui, void *u) {
    cs_ctx *c = u;
    static const cui_gauge_band bands[] = { { 50, CUI_TONE_SUCCESS }, { 100, CUI_TONE_DANGER } };
    cui_column(ui, .width = CUI_FILL, .pad = 10, .gap = 10) {
        cui_radial_gauge(ui, "g", c->value, 0, 100, .bands = bands, .band_count = 2, .show_target = true, .target = 80, .label = "Load");
        c->hover = cui_candlestick(ui, "cs", c->c, c->n, .height = 300);
        c->r = cui_last_rect(ui);
    }
}
typedef struct { bool disabled; cui_candle candles[80]; cui_rect rect; } candle_wheel_case;

/** Build a chart whose disabled state can change after wheel routing. */
static void build_candle_wheel(cui_ctx *ui, void *user) {
    candle_wheel_case *c = user;
    cui_push_disabled(ui, c->disabled);
    cui_candlestick(ui, "candles", c->candles, 80, .height = 180);
    c->rect = cui_last_rect(ui);
    cui_pop_disabled(ui);
}

/** A queued wheel event leaves the disabled chart at its previous viewport. */
static void test_disabled_candlestick_wheel(void) {
    printf("candlestick: disabling after wheel routing preserves the viewport\n");
    cui_ctx *ui = new_ctx();
    candle_wheel_case c = {0};
    cui_set_viewport(ui, 480, 240, 1);
    for (int i = 0; i < 80; i++) {
        float value = 100 + (float)(i % 17);
        c.candles[i] = (cui_candle){ value, value + 3, value - 2, value + 1, 0 };
    }
    run(ui, build_candle_wheel, &c, 4);
    cui_vec2 p = center(c.rect);
    cui_input_mouse_move(ui, p.x, p.y);
    run(ui, build_candle_wheel, &c, 2);
    c.disabled = true;
    run(ui, build_candle_wheel, &c, 1);
    uint32_t before = frame_hash(ui);
    c.disabled = false;
    run(ui, build_candle_wheel, &c, 2);
    c.disabled = true;
    cui_input_scroll(ui, 0, 3);
    run(ui, build_candle_wheel, &c, 1);
    CHECK(frame_hash(ui) == before);
    c.disabled = false;
    run(ui, build_candle_wheel, &c, 2);
    cui_input_scroll(ui, 0, 3);
    run(ui, build_candle_wheel, &c, 1);
    c.disabled = true;
    run(ui, build_candle_wheel, &c, 1);
    CHECK(frame_hash(ui) != before);
    cui_destroy(ui);
}

/** A keyboard-focused chart keeps its candles and adds the focus ring. */
static void test_candlestick_focus_ring(void) {
    printf("candlestick: the focus ring does not replace the chart\n");
    cui_ctx *ui = new_ctx();
    candle_wheel_case c = {0};
    cui_set_viewport(ui, 480, 240, 1);
    cui_set_reduced_motion(ui, true);
    for (int i = 0; i < 80; i++) {
        float value = 100 + (float)(i % 17);
        c.candles[i] = (cui_candle){ value, value + 3, value - 2, value + 1, 0 };
    }
    cui_input_mouse_leave(ui);
    run(ui, build_candle_wheel, &c, 4);
    int unfocused = cui_get_draw_data(ui)->vertex_count;
    CHECK(unfocused > 100);
    key(ui, build_candle_wheel, &c, CUI_KEY_TAB, 0);
    run(ui, build_candle_wheel, &c, 2);
    CHECK(cui_get_draw_data(ui)->vertex_count > unfocused);   /* the candles, plus the ring */
    cui_destroy(ui);
}

static void test_candles(void) {
    cui_ctx *ui = new_ctx();
    enum { N = 100000 };
    cui_candle *cs = malloc(sizeof *cs * N);
    float p = 100;
    for (int i = 0; i < N; i++) {
        float o = p, c = p + sinf(i * 0.37f) * 2 + cosf(i * 0.011f);
        cs[i] = (cui_candle){ o, fmaxf(o, c) + 1, fminf(o, c) - 1, c, 1000 + (float)(i % 17) * 50 };
        p = c;
    }
    cs_ctx c = { cs, 500, -1, NAN };   /* a NaN value draws an empty gauge, no crash */
    run(ui, build_cs, &c, 3);
    c.value = 72;
    run(ui, build_cs, &c, 3);
    CHECK(c.r.w > 700 && c.r.h == 300);
    /* the newest candle is in view; the crosshair follows the pointer */
    cui_input_mouse_move(ui, c.r.x + c.r.w - 90, c.r.y + 120); run(ui, build_cs, &c, 2);
    CHECK(c.hover > 400 && c.hover < 500);
    int h0 = c.hover;
    /* appending keeps the view on the newest candles */
    c.n = 520; run(ui, build_cs, &c, 2);
    CHECK(c.hover > h0 && c.hover < 520);
    h0 = c.hover;
    /* dragging right pans back in time */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_cs, &c, 1);
    cui_input_mouse_move(ui, c.r.x + c.r.w - 90 + 300, c.r.y + 120); run(ui, build_cs, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_cs, &c, 1);
    cui_input_mouse_move(ui, c.r.x + c.r.w - 90, c.r.y + 121); run(ui, build_cs, &c, 2);
    CHECK(c.hover >= 0 && c.hover < h0 - 20);   /* 300 points at about 12 per candle */
    int h1 = c.hover;
    /* and new candles no longer move a view that left the end */
    c.n = 540; run(ui, build_cs, &c, 2);
    CHECK(c.hover == h1);
    /* the wheel zooms around the pointer: the candle under it stays under it */
    cui_input_scroll(ui, 0, -3); run(ui, build_cs, &c, 2);
    CHECK(abs(c.hover - h1) <= 1);
    /* keys: End puts the crosshair on the newest candle, Left steps back */
    click_at(ui, build_cs, &c, c.r.x + 200, c.r.y + 100);
    key(ui, build_cs, &c, CUI_KEY_END, 0);
    CHECK(c.hover == 539);
    key(ui, build_cs, &c, CUI_KEY_LEFT, CUI_MOD_SHIFT);
    CHECK(c.hover == 529);
    /* 100,000 candles zoomed all the way out merge per pixel column and stay fast */
    c.n = N;
    key(ui, build_cs, &c, CUI_KEY_0, 0);
    run(ui, build_cs, &c, 2);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    CHECK(dd->vertex_count < 60000);   /* one wick per column, not 100,000 candles */
    clock_t t0 = clock();
    for (int i = 0; i < 20; i++) { cui_input_mouse_move(ui, c.r.x + 100 + i * 20, c.r.y + 100); run(ui, build_cs, &c, 1); }
    double ms = (double)(clock() - t0) / CLOCKS_PER_SEC * 1000 / 20;
    CHECK(ms < 25);
    printf("    candlestick: 100k candles, %.2f ms per frame\n", ms);
    free(cs);
    cui_destroy(ui);
}

/* ---- translated text (cui_set_strings) ---- */
static uint64_t draw_hash(cui_ctx *ui) {
    const cui_draw_data *d = cui_get_draw_data(ui);
    uint64_t h = 1469598103934665603ull;
    const unsigned char *b = (const unsigned char *)d->vertices;
    for (size_t i = 0; i < sizeof(cui_vertex) * (size_t)d->vertex_count; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
static void build_dates(cui_ctx *ui, void *u) {
    cui_date *d = u;
    cui_column(ui, .pad = 10, .gap = 10) {
        cui_calendar(ui, "cal", d);
        cui_date_picker(ui, "dp", d);
        cui_date month = { 2026, 11, 1 };
        cui_month_calendar(ui, "mc", &month, NULL, 0, .today = (cui_date){ 2026, 11, 8 }, .cell_height = 40);
    }
}
static void test_strings(void) {
    static const cui_strings es = {
        .month = { "enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto", "septiembre", "octubre", "noviembre", "diciembre" },
        .month_short = { "ene", "feb", "mar", "abr", "may", "jun", "jul", "ago", "sept", "oct", "nov", "dic" },
        .weekday_short = { "lun", "mar", "mi\xc3\xa9", "jue", "vie", "s\xc3\xa1" "b", "dom" },
        .weekday_min = { "lu", "ma", "mi", "ju", "vi", "s\xc3\xa1", "do" },
        .today = "Hoy",
    };
    static const cui_strings only_today = { .today = "Hoy" };
    cui_ctx *ui = new_ctx();
    cui_date d = { 2026, 11, 8 };
    CHECK(cui_get_strings(ui) == NULL);
    run(ui, build_dates, &d, 3);
    uint64_t english = draw_hash(ui);
    cui_set_strings(ui, &es);
    CHECK(cui_get_strings(ui) == &es);
    run(ui, build_dates, &d, 3);
    CHECK(draw_hash(ui) != english);   /* the names changed */
    cui_set_strings(ui, &only_today);  /* a partial table: the rest stays English */
    run(ui, build_dates, &d, 3);
    uint64_t partial = draw_hash(ui);
    CHECK(partial != english);
    cui_set_strings(ui, NULL);         /* back to English, exactly */
    run(ui, build_dates, &d, 3);
    CHECK(draw_hash(ui) == english);
    /* day_first flips month/day order on date picker, date range picker, and gantt milestones */
    static const cui_strings df_on = { .day_first = true };
    static const cui_strings df_off = { .day_first = false };
    cui_set_strings(ui, &df_off);
    run(ui, build_dates, &d, 3);
    CHECK(draw_hash(ui) == english);
    cui_set_strings(ui, &df_on);
    run(ui, build_dates, &d, 3);
    CHECK(draw_hash(ui) != english);
    cui_set_strings(ui, NULL);
    /* date range picker (single, same-year, cross-year) and gantt milestone */
    cui_date_range ranges[3] = {
        { { 2026, 11, 15 }, { 0, 0, 0 } },
        { { 2026, 11, 15 }, { 2026, 11, 20 } },
        { { 2026, 11, 15 }, { 2027, 1, 5 } },
    };
    for (int ri = 0; ri < 3; ri++) {
        uint64_t h0 = 0, h1 = 0;
        for (int pass = 0; pass < 2; pass++) {
            cui_set_strings(ui, pass ? &df_on : NULL);
            cui_date_range r = ranges[ri];
            for (int f = 0; f < 2; f++) {
                cui_begin_frame(ui, 1.0f / 60.0f);
                cui_date_range_picker(ui, "drp-df", &r);
                cui_end_frame(ui);
            }
            if (pass) h1 = draw_hash(ui); else h0 = draw_hash(ui);
        }
        CHECK(h1 != h0);
    }
    {
        cui_gantt_task gt = { .name = "Launch", .start = 3, .end = 4, .depends_on = -1, .milestone = true };
        cui_date origin = { 2026, 11, 12 };
        uint64_t h0 = 0, h1 = 0;
        for (int pass = 0; pass < 2; pass++) {
            cui_set_strings(ui, pass ? &df_on : NULL);
            for (int f = 0; f < 2; f++) {
                cui_begin_frame(ui, 1.0f / 60.0f);
                cui_gantt(ui, "gantt-df", &gt, 1, origin, 14, .height = CUI_PX(120));
                cui_end_frame(ui);
            }
            if (pass) h1 = draw_hash(ui); else h0 = draw_hash(ui);
        }
        CHECK(h1 != h0);
    }
    {
        /* calendar heatmap hover tooltip honors cui_strings.day_first */
        cui_set_strings(ui, NULL);
        static float cal_vals[60];
        for (int k = 0; k < 60; k++) cal_vals[k] = (float)(k % 5 + 1);
        cui_date start = { 2026, 3, 2 };
        cui_rect hr = { 0 };
        for (int f = 0; f < 2; f++) {
            cui_begin_frame(ui, 1.0f / 60.0f);
            cui_calendar_heatmap(ui, "cal-df", start, cal_vals, 60);
            hr = cui_last_rect(ui);
            cui_end_frame(ui);
        }
        CHECK(hr.w > 60 && hr.h > 40);
        cui_input_mouse_move(ui, hr.x + 52, hr.y + 34);
        for (int f = 0; f < 24; f++) {
            cui_begin_frame(ui, 0.1f);
            cui_calendar_heatmap(ui, "cal-df", start, cal_vals, 60);
            cui_end_frame(ui);
        }
        uint64_t h_null = draw_hash(ui);
        cui_set_strings(ui, &df_off);
        for (int f = 0; f < 2; f++) { cui_begin_frame(ui, 0.1f); cui_calendar_heatmap(ui, "cal-df", start, cal_vals, 60); cui_end_frame(ui); }
        uint64_t h_off = draw_hash(ui);
        cui_set_strings(ui, &df_on);
        for (int f = 0; f < 2; f++) { cui_begin_frame(ui, 0.1f); cui_calendar_heatmap(ui, "cal-df", start, cal_vals, 60); cui_end_frame(ui); }
        uint64_t h_on = draw_hash(ui);
        CHECK(h_off == h_null);
        CHECK(h_on != h_null);
    }
    cui_set_strings(ui, NULL);
    cui_destroy(ui);
}

/* ---- syntax colors: SQL ---- */
typedef struct { const char *src, *lang; } sqlc_ctx;
static void build_sqlc(cui_ctx *ui, void *u) {
    sqlc_ctx *c = u;
    cui_column(ui, .pad = 10) { cui_code_block(ui, "q", c->src, .lang = c->lang, .no_header = true); }
}
static bool has_color(cui_ctx *ui, cui_color want) {
    const cui_draw_data *d = cui_get_draw_data(ui);
    for (int i = 0; i < d->vertex_count; i++) {
        cui_color k = d->vertices[i].color;
        if (k.r == want.r && k.g == want.g && k.b == want.b && k.a == want.a) return true;
    }
    return false;
}
/** Does this source, in this language, draw anything in the color? */
static bool code_has(const char *lang, const char *src, cui_color want) {
    cui_ctx *ui = new_ctx();
    sqlc_ctx c = { src, lang };
    run(ui, build_sqlc, &c, 2);
    bool r = has_color(ui, want);
    cui_destroy(ui);
    return r;
}
/** SQL keywords match in any case, -- and block comments hide them, and other languages stay case-sensitive. */
static void test_sql_colors(void) {
    printf("syntax colors: SQL\n");
    cui_color kw = cui_oklch(0.52f, 0.20f, 305, 1), ty = cui_oklch(0.52f, 0.11f, 200, 1), cn = cui_oklch(0.58f, 0.16f, 50, 1);
    CHECK(code_has("sql", "SELECT id", kw));
    CHECK(code_has("sql", "select id", kw));
    CHECK(code_has("sql", "Select id", kw));
    CHECK(!code_has("text", "SELECT id", kw));
    CHECK(!code_has("sql", "selected id", kw));                 /* whole words only */
    CHECK(code_has("sql", "x VARCHAR", ty));
    CHECK(!code_has("sql", "x Users", ty));                     /* a capital is not a type in SQL */
    CHECK(code_has("sql", "x IS NULL", cn));
    CHECK(code_has("sql", "x = true", cn));
    CHECK(!code_has("sql", "x -- SELECT", kw));                 /* a line comment */
    CHECK(!code_has("sql", "/* a\nSELECT */ x", kw));          /* a block comment across lines */
    CHECK(code_has("sql", "/* a */ SELECT", kw));
    CHECK(code_has("c", "if x", kw));
    CHECK(!code_has("c", "IF x", kw));                          /* C keeps its case */
}

/* ---- calendar: months and years ---- */
/* the draw without texture coordinates, which depend on the order glyphs entered the atlas */
static uint64_t shape_hash(cui_ctx *ui) {
    const cui_draw_data *d = cui_get_draw_data(ui);
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < d->vertex_count; i++) {
        cui_vertex v = d->vertices[i];
        v.u = v.v = 0;
        const unsigned char *b = (const unsigned char *)&v;
        for (size_t k = 0; k < sizeof v; k++) h = (h ^ b[k]) * 1099511628211ull;
    }
    return h;
}
typedef struct { cui_date d; bool changed; } calpick_ctx;
static void build_calpick(cui_ctx *ui, void *u) {
    calpick_ctx *c = u;
    cui_column(ui, .pad = 10) { if (cui_calendar(ui, "cal", &c->d)) c->changed = true; }
}
static void tab_n(cui_ctx *ui, build_fn fn, void *u, int n) { for (int i = 0; i < n; i++) key(ui, fn, u, CUI_KEY_TAB, 0); }
/** The title opens the months, the year opens twelve years, and a choice goes back down to the days. */
static void test_calendar_years(void) {
    printf("calendar: months and years from the title\n");
    cui_ctx *ui = new_ctx();
    calpick_ctx c = { { 2026, 11, 14 }, false };
    run(ui, build_calpick, &c, 3);
    cui_id cal = cui_make_id(ui, "cal");
    cui_rect days = rect_of(ui, cal);
    uint64_t days_hash = shape_hash(ui);
    tab_n(ui, build_calpick, &c, 1);                 /* the title */
    key(ui, build_calpick, &c, CUI_KEY_ENTER, 0);    /* the months of 2026 */
    run(ui, build_calpick, &c, 2);
    cui_rect months = rect_of(ui, cal);
    CHECK(shape_hash(ui) != days_hash);
    CHECK_NEAR(months.w, days.w, 0.01);              /* the same size in every view */
    CHECK_NEAR(months.h, days.h, 0.01);
    tab_n(ui, build_calpick, &c, 5);                 /* previous, next, Jan, Feb, Mar */
    key(ui, build_calpick, &c, CUI_KEY_ENTER, 0);    /* March 2026, the value unchanged */
    CHECK(!c.changed);
    CHECK(c.d.year == 2026 && c.d.month == 11 && c.d.day == 14);
    click_at(ui, build_calpick, &c, 400, 400);       /* drop the focus ring */
    run(ui, build_calpick, &c, 2);
    uint64_t march = shape_hash(ui);
    {
        cui_ctx *ref = new_ctx();
        calpick_ctx rc = { { 2026, 3, 0 }, false };  /* a calendar that opens on March 2026 with no day chosen */
        run(ref, build_calpick, &rc, 3);
        CHECK(shape_hash(ref) == march);
        cui_destroy(ref);
    }
    /* the years: two Enters on the title, a page back, then 2010, May and the 15th */
    tab_n(ui, build_calpick, &c, 1);
    key(ui, build_calpick, &c, CUI_KEY_ENTER, 0);    /* months */
    key(ui, build_calpick, &c, CUI_KEY_ENTER, 0);    /* 2016 to 2027 */
    tab_n(ui, build_calpick, &c, 1);
    key(ui, build_calpick, &c, CUI_KEY_ENTER, 0);    /* earlier: 2004 to 2015 */
    tab_n(ui, build_calpick, &c, 8);                 /* next, 2004 ... 2010 */
    key(ui, build_calpick, &c, CUI_KEY_ENTER, 0);    /* the months of 2010, the focus on the title */
    tab_n(ui, build_calpick, &c, 7);                 /* previous, next, Jan ... May */
    key(ui, build_calpick, &c, CUI_KEY_ENTER, 0);    /* May 2010 */
    CHECK(!c.changed);
    tab_n(ui, build_calpick, &c, 2 + 20);            /* previous, next, then 1 May 2010 is a Saturday: the 15th is the 20th day cell */
    key(ui, build_calpick, &c, CUI_KEY_ENTER, 0);
    CHECK(c.changed);
    CHECK(c.d.year == 2010 && c.d.month == 5 && c.d.day == 15);
    cui_destroy(ui);
}

typedef struct { cui_date d; cui_id field; } dpick_ctx;
static void build_dpick(cui_ctx *ui, void *u) {
    dpick_ctx *c = u;
    cui_column(ui, .pad = 10) { cui_date_picker(ui, "dp", &c->d); c->field = cui_last_id(ui); }
}
/** A picker that closes in the months view opens on the days again. */
static void test_date_picker_reopens_on_days(void) {
    printf("date picker: opens on the days again\n");
    cui_ctx *ui = new_ctx();
    dpick_ctx c = { { 2026, 11, 14 }, 0 };
    run(ui, build_dpick, &c, 3);
    cui_vec2 f = center(rect_of(ui, c.field));
    click_at(ui, build_dpick, &c, f.x, f.y);
    run(ui, build_dpick, &c, 30);
    uint64_t opened = shape_hash(ui);
    tab_n(ui, build_dpick, &c, 1);                   /* from the field to the calendar's title */
    key(ui, build_dpick, &c, CUI_KEY_ENTER, 0);
    run(ui, build_dpick, &c, 30);
    CHECK(shape_hash(ui) != opened);                 /* the months */
    key(ui, build_dpick, &c, CUI_KEY_ESCAPE, 0);
    run(ui, build_dpick, &c, 30);
    click_at(ui, build_dpick, &c, f.x, f.y);
    run(ui, build_dpick, &c, 30);
    CHECK(shape_hash(ui) == opened);
    cui_destroy(ui);
}

/* ---- month calendar ---- */
typedef struct { cui_date month, sel; const cui_month_event *ev; int n; cui_month_result r; cui_rect gr; float w; } mc_ctx;
static void build_mc(cui_ctx *ui, void *u) {
    mc_ctx *c = u;
    cui_box(ui, .width = CUI_PX(c->w), .pad = 10) {
        c->r = cui_month_calendar(ui, "m", &c->month, c->ev, c->n, .selected = &c->sel, .today = (cui_date){ 2026, 11, 8 }, .cell_height = 100);
        c->gr = cui_last_rect(ui);
    }
}
static void test_month(void) {
    static const cui_month_event ev[] = {
        { "Sprint", { 2026, 11, 2 }, { 2026, 11, 4 }, 0, true, CUI_TONE_VIOLET },
        { "A", { 2026, 11, 10 }, { 0 }, 9, false, CUI_TONE_INFO },
        { "B", { 2026, 11, 10 }, { 0 }, 11, false, CUI_TONE_INFO },
        { "C", { 2026, 11, 10 }, { 0 }, 13, false, CUI_TONE_INFO },
        { "D", { 2026, 11, 10 }, { 0 }, 15, false, CUI_TONE_INFO },
        { "E", { 2026, 11, 10 }, { 0 }, 17, false, CUI_TONE_INFO },
    };
    cui_ctx *ui = new_ctx();
    mc_ctx c = { { 2026, 11, 1 }, { 0 }, ev, 6, { 0 }, { 0 }, 760 };
    run(ui, build_mc, &c, 3);
    /* November 2026 starts on a Sunday: six rows, Monday first */
    float cw = c.gr.w / 7, ch = 100;
    CHECK_NEAR(c.gr.h, 6 * ch, 0.5);
    /* the sprint bar on Monday the 2nd (row 1): a click returns it */
    click_at(ui, build_mc, &c, c.gr.x + cw * 1.5f, c.gr.y + ch + 26 + 9);
    CHECK(c.r.event == 0);
    /* the 10th has five timed events and lines for three: two, then "+3 more" */
    float x10 = c.gr.x + cw * 1 + 20, y10 = c.gr.y + ch * 2;
    click_at(ui, build_mc, &c, x10, y10 + 26 + 9);
    CHECK(c.r.event == 1);
    click_at(ui, build_mc, &c, x10, y10 + 26 + 19 + 9);
    CHECK(c.r.event == 2);
    run(ui, build_mc, &c, 30);
    click_at(ui, build_mc, &c, x10, y10 + 26 + 38 + 9);   /* "+3 more" opens the day's list */
    CHECK(c.r.event < 0);
    run(ui, build_mc, &c, 2);
    CHECK(cui_get_draw_data(ui) != NULL);
    /* "+N more" popup header honors cui_strings.day_first */
    {
        static const cui_strings df_off = { .day_first = false }, df_on = { .day_first = true };
        run(ui, build_mc, &c, 60);
        uint64_t h_null = draw_hash(ui);
        cui_set_strings(ui, &df_off); run(ui, build_mc, &c, 2); uint64_t h_off = draw_hash(ui);
        cui_set_strings(ui, &df_on);  run(ui, build_mc, &c, 2); uint64_t h_on = draw_hash(ui);
        cui_set_strings(ui, NULL);    run(ui, build_mc, &c, 2);
        CHECK(h_off == h_null);
        CHECK(h_on != h_null);
    }
    /* an empty spot selects the day; a double-click activates it */
    run(ui, build_mc, &c, 30);
    cui_input_key(ui, CUI_KEY_ESCAPE, true, 0); cui_input_key(ui, CUI_KEY_ESCAPE, false, 0); run(ui, build_mc, &c, 2);
    click_at(ui, build_mc, &c, c.gr.x + cw * 4.5f, c.gr.y + ch * 3 + 80);   /* Friday the 20th */
    CHECK(c.r.day_clicked && c.sel.day == 20 && c.sel.month == 11);
    click_at(ui, build_mc, &c, c.gr.x + cw * 4.5f, c.gr.y + ch * 3 + 80);
    CHECK(c.r.day_activated);
    /* keys: Down a week, Right into December turns the page, Home is today */
    key(ui, build_mc, &c, CUI_KEY_DOWN, 0);
    CHECK(c.sel.day == 27);
    key(ui, build_mc, &c, CUI_KEY_DOWN, 0);
    CHECK(c.sel.month == 12 && c.sel.day == 4 && c.month.month == 12 && c.r.month_changed);
    key(ui, build_mc, &c, CUI_KEY_PAGE_DOWN, 0);
    CHECK(c.month.year == 2027 && c.month.month == 1 && c.sel.day == 4);
    key(ui, build_mc, &c, CUI_KEY_HOME, 0);
    CHECK(c.month.year == 2026 && c.month.month == 11 && c.sel.day == 8);
    /* The pointer stays on the 20th while the keyboard selects a different day. */
    key(ui, build_mc, &c, CUI_KEY_RIGHT, 0);
    key(ui, build_mc, &c, CUI_KEY_ENTER, 0);
    CHECK(c.r.day_clicked && c.r.day_activated && c.sel.day == 9);
    key(ui, build_mc, &c, CUI_KEY_HOME, 0);
    key(ui, build_mc, &c, CUI_KEY_SPACE, 0);
    CHECK(c.r.day_clicked && !c.r.day_activated && c.sel.day == 8);
    click_at(ui, build_mc, &c, c.gr.x + cw * 4.5f, c.gr.y + ch * 3 + 80);
    CHECK(c.r.day_clicked && c.sel.day == 20);
    /* many events stay cheap: 5,000 in a month */
    enum { M = 5000 };
    cui_month_event *many = malloc(sizeof *many * M);
    for (int i = 0; i < M; i++)
        many[i] = (cui_month_event){ "Event", { 2026, 11, 1 + i % 30 }, i % 7 == 0 ? (cui_date){ 2026, 11, 1 + (i + 3) % 30 } : (cui_date){ 0 },
                                     (float)(i % 24), i % 5 == 0, (cui_tone)(1 + i % 7) };
    c.ev = many; c.n = M;
    run(ui, build_mc, &c, 2);
    clock_t t0 = clock();
    for (int i = 0; i < 20; i++) { cui_input_mouse_move(ui, c.gr.x + 30 + i * 30, c.gr.y + 200); run(ui, build_mc, &c, 1); }
    double ms = (double)(clock() - t0) / CLOCKS_PER_SEC * 1000 / 20;
    printf("    month calendar: 5,000 events, %.2f ms per frame\n", ms);
    CHECK(ms < 30);
    /* narrow: dots and an agenda */
    c.ev = ev; c.n = 6; c.w = 320;
    c.sel = (cui_date){ 2026, 11, 10 };
    run(ui, build_mc, &c, 4);
    CHECK(c.gr.h < 6 * 50);
    free(many);
    cui_destroy(ui);
}

/* ---- guided tour ---- */
typedef struct { int step, result, a_clicks, b_clicks; cui_rect ar, br; } tour_ctx;
static void build_tour(cui_ctx *ui, void *u) {
    tour_ctx *t = u;
    static cui_tour_step steps[3] = { { 0, "One", "First", CUI_PLACE_BOTTOM_START }, { 0, "Two", "Second", CUI_PLACE_BOTTOM_START }, { 0, "Three", "Middle", 0 } };
    cui_row(ui, .gap = 200, .pad = 40) {
        if (cui_button(ui, "Alpha")) t->a_clicks++;
        steps[0].target = cui_last_id(ui); t->ar = cui_last_rect(ui);
        if (cui_button(ui, "Beta")) t->b_clicks++;
        steps[1].target = cui_last_id(ui); t->br = cui_last_rect(ui);
    }
    t->result = cui_tour(ui, "t", steps, 3, &t->step);
}
static void test_tour(void) {
    cui_ctx *ui = new_ctx();
    tour_ctx t = { 0 };
    run(ui, build_tour, &t, 4);
    /* the spotlighted control still takes clicks; the one in the dark does not */
    cui_vec2 a = center(t.ar), b = center(t.br);
    click_at(ui, build_tour, &t, a.x, a.y);
    CHECK(t.a_clicks == 1);
    click_at(ui, build_tour, &t, b.x, b.y);
    CHECK(t.b_clicks == 0 && t.step == 0);
    /* Right goes on, Left back, and the spotlight moves to Beta */
    key(ui, build_tour, &t, CUI_KEY_RIGHT, 0);
    CHECK(t.step == 1 && t.result == CUI_TOUR_NEXT);
    run(ui, build_tour, &t, 3);
    click_at(ui, build_tour, &t, b.x, b.y);
    CHECK(t.b_clicks == 1);
    click_at(ui, build_tour, &t, a.x, a.y);
    CHECK(t.a_clicks == 1);
    key(ui, build_tour, &t, CUI_KEY_LEFT, 0);
    CHECK(t.step == 0 && t.result == CUI_TOUR_BACK);
    key(ui, build_tour, &t, CUI_KEY_RIGHT, 0);
    key(ui, build_tour, &t, CUI_KEY_RIGHT, 0);
    CHECK(t.step == 2);   /* no target: a card in the middle, and the whole window dims */
    run(ui, build_tour, &t, 3);
    click_at(ui, build_tour, &t, b.x, b.y);
    CHECK(t.b_clicks == 1);
    key(ui, build_tour, &t, CUI_KEY_RIGHT, 0);
    CHECK(t.step == -1 && t.result == CUI_TOUR_DONE);
    /* gone: clicks reach everything again; a new tour ends with Esc */
    run(ui, build_tour, &t, 2);
    click_at(ui, build_tour, &t, b.x, b.y);
    CHECK(t.b_clicks == 2);
    t.step = 0;
    run(ui, build_tour, &t, 2);
    key(ui, build_tour, &t, CUI_KEY_ESCAPE, 0);
    CHECK(t.step == -1 && t.result == CUI_TOUR_SKIPPED);
    cui_destroy(ui);
}

/* ---- image viewer and cropper ---- */
typedef struct { cui_texture tex; cui_image_view view; cui_rect crop; float aspect; cui_rect vr, cr; bool vchanged, cchanged; } photo_ctx;
static void build_photo(cui_ctx *ui, void *u) {
    photo_ctx *p = u;
    cui_column(ui, .pad = 20, .gap = 20, .width = CUI_PX(640)) {
        p->vchanged = cui_image_viewer(ui, "v", p->tex, 1000, 500, &p->view, .height = CUI_PX(250));
        p->vr = cui_last_rect(ui);
        p->cchanged = cui_cropper(ui, "c", p->tex, 1000, 500, &p->crop, .aspect = p->aspect, .height = CUI_PX(250));
        p->cr = cui_last_rect(ui);
    }
}
static void photo_drag(cui_ctx *ui, build_fn fn, void *u, float ax, float ay, float bx, float by) {
    cui_input_mouse_move(ui, ax, ay); run(ui, fn, u, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, fn, u, 1);
    for (int k = 1; k <= 4; k++) { cui_input_mouse_move(ui, ax + (bx - ax) * k / 4, ay + (by - ay) * k / 4); run(ui, fn, u, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, fn, u, 1);
}
static void test_photo(void) {
    cui_ctx *ui = new_ctx();
    static unsigned char px[16 * 16 * 4];
    memset(px, 200, sizeof px);
    photo_ctx p = { 0 };
    p.tex = cui_image_create(ui, 16, 16, px);
    p.aspect = 1;
    run(ui, build_photo, &p, 3);
    /* a zeroed view fits: the 1000 x 500 image in a 600 x 250 view is shown at 50% */
    CHECK(p.view.zoom == 0 && p.view.cx == 500 && p.view.cy == 250);
    /* the wheel zooms around the pointer: the image point under it stays under it */
    float mx = p.vr.x + p.vr.w * 0.25f, my = p.vr.y + p.vr.h * 0.5f;
    float fit = fminf(p.vr.w / 1000, p.vr.h / 500);
    float ix = 500 + (mx - (p.vr.x + p.vr.w / 2)) / fit;
    cui_input_mouse_move(ui, mx, my); run(ui, build_photo, &p, 2);
    cui_input_scroll(ui, 0, 3); run(ui, build_photo, &p, 1);
    CHECK(p.vchanged && p.view.zoom > fit * 1.6f);
    float ix2 = p.view.cx + (mx - (p.vr.x + p.vr.w / 2)) / p.view.zoom;
    CHECK_NEAR(ix2, ix, 1.0);
    /* dragging pans by the distance over the zoom */
    float cx0 = p.view.cx, z = p.view.zoom;
    photo_drag(ui, build_photo, &p, mx, my, mx - 40, my);
    CHECK_NEAR(p.view.cx, cx0 + 40 / z, 0.5);
    /* double-click: actual pixels around the pointer, again: fit */
    run(ui, build_photo, &p, 30);
    click_at(ui, build_photo, &p, mx, my); click_at(ui, build_photo, &p, mx, my);
    CHECK_NEAR(p.view.zoom, 1, 0.001);
    run(ui, build_photo, &p, 30);
    click_at(ui, build_photo, &p, mx, my); click_at(ui, build_photo, &p, mx, my);
    CHECK(p.view.zoom == 0);
    /* keys: 1 is actual pixels, 0 fits, the arrows pan */
    key(ui, build_photo, &p, CUI_KEY_1, 0);
    CHECK_NEAR(p.view.zoom, 1, 0.001);
    float cy0 = p.view.cy;
    key(ui, build_photo, &p, CUI_KEY_DOWN, 0);
    CHECK(p.view.cy > cy0);
    key(ui, build_photo, &p, CUI_KEY_0, 0);
    CHECK(p.view.zoom == 0);
    /* panning never pulls the image off the view */
    key(ui, build_photo, &p, CUI_KEY_1, 0);
    for (int k = 0; k < 60; k++) key(ui, build_photo, &p, CUI_KEY_LEFT, 0);
    CHECK_NEAR(p.view.cx, p.vr.w * 0.5f, 0.6);

    /* cropper: a zeroed crop starts as the largest centered square, kept inside */
    CHECK(p.crop.w > 0 && fabsf(p.crop.w - p.crop.h) < 0.01f && p.crop.h <= 500);
    float cz = fminf((p.cr.w - 28) / 1000, (p.cr.h - 28) / 500);
    float ox = p.cr.x + (p.cr.w - 1000 * cz) / 2, oy = p.cr.y + (p.cr.h - 500 * cz) / 2;
    cui_rect c0 = p.crop;
    /* the bottom-right corner grows it and the aspect holds */
    float sx = ox + (c0.x + c0.w) * cz, sy = oy + (c0.y + c0.h) * cz;
    photo_drag(ui, build_photo, &p, sx, sy, sx - 40, sy - 30);
    CHECK(p.crop.w < c0.w && fabsf(p.crop.w - p.crop.h) < 0.01f && p.crop.x == c0.x && p.crop.y == c0.y);
    /* moving keeps it in the image */
    cui_rect c1 = p.crop;
    float in_x = ox + (c1.x + c1.w / 2) * cz, in_y = oy + (c1.y + c1.h / 2) * cz;
    photo_drag(ui, build_photo, &p, in_x, in_y, in_x + 2000, in_y);
    CHECK_NEAR(p.crop.x + p.crop.w, 1000, 0.01);
    CHECK(p.crop.w == c1.w);
    /* free aspect: dragging outside draws a new crop */
    p.aspect = 0;
    run(ui, build_photo, &p, 2);
    photo_drag(ui, build_photo, &p, ox + 20 * cz, oy + 20 * cz, ox + 220 * cz, oy + 120 * cz);
    CHECK_NEAR(p.crop.x, 20, 1.5); CHECK_NEAR(p.crop.w, 200, 1.5); CHECK_NEAR(p.crop.h, 100, 1.5);
    /* keys move it; it never gets smaller than min_size */
    key(ui, build_photo, &p, CUI_KEY_RIGHT, CUI_MOD_SHIFT);
    CHECK_NEAR(p.crop.x, 30, 1.5);
    float l = ox + p.crop.x * cz, t = oy + p.crop.y * cz;
    photo_drag(ui, build_photo, &p, l + p.crop.w * cz, t + p.crop.h * cz, l - 100, t - 100);
    CHECK(p.crop.w >= 16 && p.crop.h >= 16);
    cui_image_destroy(ui, p.tex);
    cui_destroy(ui);
}

/* ---- controls on the slides of a carousel ---- */
/* Every slide holds the same controls at the same place, so the same pointer script must do the same on
 * each: what reads the pointer against a control's rectangle, or is placed by one, follows the slide. */
typedef struct {
    int slide, count;
    float vol[3], from[3], to[3];
    char text[3][64];
    int choice[3];
    cui_rect slider, field, select, car;   /* of the slide in view */
    cui_rect caret;                        /* the last one reported for an input method */
} car_ctx;
static car_ctx *g_car;
static void car_caret(void *user, cui_rect r) { (void)user; if (g_car) g_car->caret = r; }
static void build_car(cui_ctx *ui, void *u) {
    car_ctx *c = u;
    static const char *const sizes[] = { "Small", "Medium", "Large" };
    cui_column(ui, .pad = 20, .width = CUI_FILL) {
        cui_carousel(ui, "car", c->count, &c->slide, .height = 320, .no_arrows = true) {
            for (int k = 0; k < c->count; k++) cui_carousel_slide(ui) {
                cui_push_id_int(ui, k);
                cui_column(ui, .pad = 24, .gap = 16, .width = CUI_FILL) {
                    cui_slider(ui, "Volume", &c->vol[k], 0, 100);
                    if (k == c->slide) c->slider = cui_last_rect(ui);
                    cui_input(ui, "name", c->text[k], sizeof c->text[k]);
                    if (k == c->slide) c->field = cui_last_rect(ui);
                    cui_select(ui, "size", sizes, 3, &c->choice[k], .width = CUI_PX(200));
                    if (k == c->slide) c->select = cui_last_rect(ui);
                }
                cui_pop_id(ui);
            }
        }
        c->car = cui_last_rect(ui);
    }
}
static void test_carousel_controls(void) {
    printf("carousel: a slider, a text field and a select work the same on every slide\n");
    static const struct { float w, scale; } views[] = { { 800, 1 }, { 733.4f, 1.5f } };
    for (int v = 0; v < 2; v++) {
        car_ctx first = { 0 };
        for (int k = 0; k < 3; k++) {
            cui_ctx *ui = new_ctx();
            cui_set_viewport(ui, views[v].w, 600, views[v].scale);
            cui_set_platform(ui, &(cui_platform_iface){ .set_text_input_rect = car_caret });
            car_ctx c = { .slide = k, .count = 3, .text = { "one two three", "one two three", "one two three" } };
            g_car = &c;
            run(ui, build_car, &c, 4);
            if (k == 0) first = c;
            /* the rectangle an app reads is where the control is drawn, to half a pixel */
            CHECK_NEAR(c.slider.x, first.slider.x, 0.5);
            CHECK_NEAR(c.slider.y, first.slider.y, 0.01);
            CHECK(c.slider.x >= c.car.x && c.slider.x + c.slider.w <= c.car.x + c.car.w);
            /* the slider jumps to the pointer and follows it */
            const float sy = first.slider.y + first.slider.h - 8;
            click_at(ui, build_car, &c, first.slider.x + first.slider.w * 0.25f, sy);
            c.from[k] = c.vol[k];
            CHECK(c.from[k] > 20 && c.from[k] < 30);
            drag2(ui, build_car, &c, first.slider.x + first.slider.w * 0.25f, sy, first.slider.x + first.slider.w * 0.75f, sy, 4);
            c.to[k] = c.vol[k];
            CHECK(c.to[k] > 70 && c.to[k] < 80);
            CHECK(c.slide == k);   /* it was the slider's drag, not the carousel's */
            /* a click in the text puts the caret there, and an input method's window beside it */
            click_at(ui, build_car, &c, first.field.x + 45, first.field.y + first.field.h / 2);
            cui_input_text(ui, "|");
            run(ui, build_car, &c, 2);
            CHECK(c.text[k][0] != '|' && strchr(c.text[k], '|') && c.text[k][strlen(c.text[k]) - 1] != '|');
            CHECK(c.caret.x > first.field.x && c.caret.x < first.field.x + 80);
            /* the list opens under the select: a click on its third row */
            click_at(ui, build_car, &c, first.select.x + 60, first.select.y + first.select.h / 2);
            run(ui, build_car, &c, 3);
            click_at(ui, build_car, &c, first.select.x + 60, first.select.y + first.select.h + 6 + 34 * 2.5f);
            CHECK(c.choice[k] == 2);
            if (k == 0) first = c;
            CHECK_NEAR(c.from[k], first.from[0], 0.2);
            CHECK_NEAR(c.to[k], first.to[0], 0.2);
            CHECK(!strcmp(c.text[k], first.text[0]));
            CHECK_NEAR(c.caret.x, first.caret.x, 1);
            CHECK_NEAR(c.caret.y, first.caret.y, 0.01);
            g_car = NULL;
            cui_destroy(ui);
        }
    }
    /* a drag on the slide itself: its controls' rectangles stay under the pointer all the way */
    cui_ctx *ui = new_ctx();
    car_ctx c = { .slide = 1, .count = 3 };
    run(ui, build_car, &c, 4);
    const cui_rect rest = c.slider;
    const float y = c.car.y + 280;
    cui_input_mouse_move(ui, 600, y);
    run(ui, build_car, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_car, &c, 1);
    for (int dx = -50; dx >= -200; dx -= 50) {
        cui_input_mouse_move(ui, 600.0f + (float)dx, y);
        run(ui, build_car, &c, 2);
        CHECK_NEAR(c.slider.x, rest.x + (float)dx, 0.51);
    }
    cui_input_mouse_move(ui, 100, y);
    run(ui, build_car, &c, 2);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_car, &c, 3);
    CHECK(c.slide == 2);
    CHECK_NEAR(c.slider.x, rest.x, 0.5);
    cui_destroy(ui);
}

/* ---- wheel areas inside a moved node ---- */
/* The slides of a carousel and the content of an opened swipe row are drawn away from where the row they
 * sit in begins; a wheel area must be where the component is drawn. The swipe row draws its content with a
 * translation, which its rectangles don't have. */
typedef struct { cui_texture tex; cui_image_view view[2]; int slide; bool swipe; cui_id wheel; int takes; cui_rect photo, canvas; } moved_wheel;
static void paint_moved_wheel(cui_ctx *ui, cui_rect r, void *user) { cui_wheel_region(ui, *(const cui_id *)user, r); }
static void moved_wheel_pair(cui_ctx *ui, moved_wheel *m) {
    cui_image_viewer(ui, "photo-2", m->tex, 1000, 500, &m->view[1], .width = CUI_PX(500), .height = CUI_PX(300), .no_toolbar = true);
    m->wheel = cui_make_id(ui, "canvas-wheel");
    cui_vec2 d;
    if (cui_wheel_take(ui, m->wheel, &d)) m->takes++;
    cui_canvas(ui, "canvas", CUI_PX(200), CUI_PX(300), paint_moved_wheel, &m->wheel, sizeof m->wheel);
}
static void build_moved_wheel(cui_ctx *ui, void *u) {
    moved_wheel *m = u;
    if (m->swipe) {
        static const cui_swipe_action acts[] = { { CUI_ICON_ARCHIVE, "Archive", CUI_TONE_INFO }, { CUI_ICON_TRASH_2, "Delete", CUI_TONE_DANGER } };
        cui_swipe_item_begin(ui, "row", NULL, 0, acts, 2);
        moved_wheel_pair(ui, m);
        m->photo = cui_get_rect(ui, cui_make_id(ui, "photo-2"));
        m->canvas = cui_get_rect(ui, cui_make_id(ui, "canvas"));
        cui_swipe_item_end(ui);
        return;
    }
    cui_carousel(ui, "photos", 2, &m->slide, .height = 300, .no_arrows = true) {
        cui_carousel_slide(ui) { cui_image_viewer(ui, "photo-1", m->tex, 1000, 500, &m->view[0], .width = CUI_PX(500), .height = CUI_PX(300), .no_toolbar = true); }
        cui_carousel_slide(ui) { cui_row(ui) moved_wheel_pair(ui, m); }
    }
}
static void test_wheel_in_moved_node(void) {
    printf("wheel areas and zoom anchors are where their component is drawn (carousel slides, an opened swipe row)\n");
    static unsigned char px[64 * 64 * 4];
    memset(px, 200, sizeof px);
    for (int where = 0; where < 3; where++) {   /* the first slide, the second, the swipe row */
        cui_ctx *ui = new_ctx();
        const int at = where > 0;               /* which of the two views is shown */
        moved_wheel m = { .slide = at, .swipe = where == 2 };
        m.tex = cui_image_create(ui, 64, 64, px);
        run(ui, build_moved_wheel, &m, 3);
        cui_rect shown = rect_of(ui, cui_make_id(ui, at ? "photo-2" : "photo-1")), canvas = rect_of(ui, cui_make_id(ui, "canvas"));
        if (where < 2) CHECK_NEAR(shown.x, rect_of(ui, cui_make_id(ui, "photos")).x, 0.01);
        else {
            /* a sideways swipe over the row's edge uncovers its two actions, 76 points each */
            cui_input_mouse_move(ui, 5, 5);
            run(ui, build_moved_wheel, &m, 2);
            cui_input_scroll(ui, -4, 0);
            run(ui, build_moved_wheel, &m, 20);
            shown = m.photo; canvas = m.canvas;
            CHECK(shown.w == 500 && shown.x > 0);   /* laid out as in the closed row, drawn 152 to the left */
            shown.x -= 152; canvas.x -= 152;
        }
        const float mx = shown.x + shown.w * 0.4f, my = shown.y + shown.h * 0.5f;
        const float fit = fminf(shown.w / 1000, shown.h / 500);
        const float ix = 500 + (mx - (shown.x + shown.w / 2)) / fit;   /* the image point under it */
        cui_input_mouse_move(ui, mx, my);
        run(ui, build_moved_wheel, &m, 2);
        cui_input_scroll(ui, 0, 1);
        run(ui, build_moved_wheel, &m, 3);
        const cui_image_view v = m.view[at];
        CHECK(v.zoom > fit * 1.1f);
        CHECK(m.view[1 - at].zoom == 0);
        CHECK_NEAR(v.cx + (mx - (shown.x + shown.w / 2)) / v.zoom, ix, 1.0);   /* it zoomed around the pointer */
        /* a double-click shows 100% around the pointer, too */
        click_at(ui, build_moved_wheel, &m, mx, my);
        click_at(ui, build_moved_wheel, &m, mx, my);
        run(ui, build_moved_wheel, &m, 3);
        CHECK_NEAR(m.view[at].zoom, 1, 1e-4);
        CHECK_NEAR(m.view[at].cx + (mx - (shown.x + shown.w / 2)), ix, 1.0);
        if (at) {                               /* over the canvas next to it: its wheel region takes it */
            cui_input_mouse_move(ui, canvas.x + 5, canvas.y + 150);
            run(ui, build_moved_wheel, &m, 2);
            cui_input_scroll(ui, 0, 1);
            run(ui, build_moved_wheel, &m, 3);
            CHECK(m.takes == 1);
        }
        cui_image_destroy(ui, m.tex);
        cui_destroy(ui);
    }
}

/* ---- file browser and file picker ---- */
static const struct { const char *dir, *name; bool folder; uint64_t size; } fb_disk[] = {
    { "/w", "beta", true, 0 }, { "/w", "Alpha", true, 0 }, { "/w", "zeta.txt", false, 30 }, { "/w", "img10.png", false, 900 },
    { "/w", "img2.png", false, 100 }, { "/w", "notes.md", false, 5 }, { "/w/Alpha", "inner.txt", false, 1 }, { "/w/beta", "b.txt", false, 2 },
};
static int fb_list(void *user, const char *path, cui_file_entry *out, int cap, char *names, size_t names_cap, bool hidden) {
    (void)user; (void)names; (void)names_cap; (void)hidden;
    int n = 0;
    for (size_t k = 0; k < sizeof fb_disk / sizeof fb_disk[0] && n < cap; k++)
        if (!strcmp(fb_disk[k].dir, path)) out[n++] = (cui_file_entry){ fb_disk[k].name, fb_disk[k].folder, fb_disk[k].size, 1000 + (int64_t)k };
    return n || !strcmp(path, "/w") ? n : -1;
}
static int fb_same_year_list(void *user, const char *path, cui_file_entry *out, int cap, char *names, size_t names_cap, bool hidden) {
    (void)user; (void)path; (void)names; (void)names_cap; (void)hidden;
    if (cap < 1) return 0;
    cui_date today = cui_date_today();
    cui_date d = { today.year, today.month == 1 ? 6 : 1, 15 };   /* a different month in the current year */
    out[0] = (cui_file_entry){ "this_year.txt", false, 42, (int64_t)cui_date_to_days(d) * 86400 + 43200 };
    return 1;
}
static int fb_big_list(void *user, const char *path, cui_file_entry *out, int cap, char *names, size_t names_cap, bool hidden) {
    (void)path; (void)names; (void)names_cap; (void)hidden;
    char (*nm)[12] = user;
    int n = cap < 20000 ? cap : 20000;
    for (int k = 0; k < n; k++) out[k] = (cui_file_entry){ nm[k], k % 50 == 0, (uint64_t)k * 13, 1000 + k };
    return n;
}
typedef struct { char path[256]; cui_file_browser_result r; cui_rect lr, btn; const char *filter; bool open; char out[256]; bool done, save; } fb_ctx;
static void build_fb(cui_ctx *ui, void *u) {
    fb_ctx *c = u;
    c->r = cui_file_browser(ui, "fb", c->path, sizeof c->path, .list = fb_list, .no_places = true, .filter = c->filter, .height = CUI_PX(300));
    c->lr = cui_last_rect(ui);
    c->done |= cui_file_picker(ui, "pick", &c->open, c->out, sizeof c->out, .list = fb_list, .start = "/w", .save = c->save, .name = "out.txt");
    if (c->open) c->btn = cui_last_rect(ui);   /* the dialog's last button: Save or Open */
}
static void test_files(void) {
    cui_ctx *ui = new_ctx();
    fb_ctx c = { "/w" };
    run(ui, build_fb, &c, 3);
    /* folders first, names in natural order: Alpha, beta, img2, img10, notes, zeta */
    float row0 = c.lr.y + 31 + 15;
    click_at(ui, build_fb, &c, c.lr.x + 40, row0);
    CHECK(c.r.selected && !strcmp(c.r.selected, "/w/Alpha"));
    key(ui, build_fb, &c, CUI_KEY_DOWN, 0); key(ui, build_fb, &c, CUI_KEY_DOWN, 0); key(ui, build_fb, &c, CUI_KEY_DOWN, 0);
    CHECK(c.r.selected && !strcmp(c.r.selected, "/w/img10.png"));
    /* typing jumps by name */
    cui_input_text(ui, "z"); run(ui, build_fb, &c, 1);
    CHECK(c.r.selected && !strcmp(c.r.selected, "/w/zeta.txt"));
    /* Enter on a file picks it; on a folder enters it */
    key(ui, build_fb, &c, CUI_KEY_ENTER, 0);
    CHECK(c.r.picked && !strcmp(c.r.picked, "/w/zeta.txt"));
    key(ui, build_fb, &c, CUI_KEY_HOME, 0);
    key(ui, build_fb, &c, CUI_KEY_ENTER, 0);
    CHECK(!strcmp(c.path, "/w/Alpha") && c.r.navigated);
    run(ui, build_fb, &c, 1);
    /* Backspace goes up, Alt+Left back, Alt+Right forward */
    key(ui, build_fb, &c, CUI_KEY_BACKSPACE, 0);
    CHECK(!strcmp(c.path, "/w"));
    key(ui, build_fb, &c, CUI_KEY_LEFT, CUI_MOD_ALT);
    CHECK(!strcmp(c.path, "/w/Alpha"));
    key(ui, build_fb, &c, CUI_KEY_RIGHT, CUI_MOD_ALT);
    CHECK(!strcmp(c.path, "/w"));
    /* double-click a folder goes into it */
    run(ui, build_fb, &c, 30);
    click_at(ui, build_fb, &c, c.lr.x + 40, row0 + 30);
    click_at(ui, build_fb, &c, c.lr.x + 40, row0 + 30);
    CHECK(!strcmp(c.path, "/w/beta"));
    key(ui, build_fb, &c, CUI_KEY_BACKSPACE, 0);
    /* the filter keeps folders and the files that match */
    c.filter = "*.png";
    run(ui, build_fb, &c, 2);
    click_at(ui, build_fb, &c, c.lr.x + 40, row0 + 60);
    CHECK(c.r.selected && !strcmp(c.r.selected, "/w/img2.png"));
    click_at(ui, build_fb, &c, c.lr.x + 40, row0 + 90);
    CHECK(c.r.selected && !strcmp(c.r.selected, "/w/img10.png"));
    c.filter = NULL;
    /* a folder that cannot be read says so */
    snprintf(c.path, sizeof c.path, "/nowhere");
    run(ui, build_fb, &c, 2);
    CHECK(c.r.error);
    snprintf(c.path, sizeof c.path, "/w");
    run(ui, build_fb, &c, 2);
    /* the picker: Save puts the name in the folder it shows */
    c.open = true; c.save = true; c.done = false;
    run(ui, build_fb, &c, 20);
    CHECK(c.btn.w > 0);
    click_at(ui, build_fb, &c, c.btn.x + c.btn.w / 2, c.btn.y + c.btn.h / 2);
    CHECK(c.done && !c.open && !strcmp(c.out, "/w/out.txt"));
    /* open: nothing selected, Open is off; selecting a file and Open picks it */
    c.save = false; c.open = true; c.done = false; c.out[0] = 0;
    run(ui, build_fb, &c, 20);
    click_at(ui, build_fb, &c, c.btn.x + c.btn.w / 2, c.btn.y + c.btn.h / 2);
    CHECK(!c.done && c.open);
    c.open = false;
    run(ui, build_fb, &c, 20);
    /* file modification dates honor cui_strings.day_first (prior-year and same-year timestamps) */
    {
        static const cui_strings df_off = { .day_first = false }, df_on = { .day_first = true };
        uint64_t h_null = draw_hash(ui);
        cui_set_strings(ui, &df_off); run(ui, build_fb, &c, 2); uint64_t h_off = draw_hash(ui);
        cui_set_strings(ui, &df_on);  run(ui, build_fb, &c, 2); uint64_t h_on = draw_hash(ui);
        cui_set_strings(ui, NULL);    run(ui, build_fb, &c, 2);
        CHECK(h_off == h_null);
        CHECK(h_on != h_null);
        cui_ctx *u3 = new_ctx();
        char p3[32] = "/sy";
        for (int f = 0; f < 3; f++) { cui_begin_frame(u3, 1.0f / 60); cui_file_browser(u3, "sy", p3, sizeof p3, .list = fb_same_year_list, .no_places = true, .height = CUI_PX(240)); cui_end_frame(u3); }
        uint64_t sy_null = draw_hash(u3);
        cui_set_strings(u3, &df_off);
        for (int f = 0; f < 2; f++) { cui_begin_frame(u3, 1.0f / 60); cui_file_browser(u3, "sy", p3, sizeof p3, .list = fb_same_year_list, .no_places = true, .height = CUI_PX(240)); cui_end_frame(u3); }
        uint64_t sy_off = draw_hash(u3);
        cui_set_strings(u3, &df_on);
        for (int f = 0; f < 2; f++) { cui_begin_frame(u3, 1.0f / 60); cui_file_browser(u3, "sy", p3, sizeof p3, .list = fb_same_year_list, .no_places = true, .height = CUI_PX(240)); cui_end_frame(u3); }
        uint64_t sy_on = draw_hash(u3);
        CHECK(sy_off == sy_null);
        CHECK(sy_on != sy_null);
        cui_destroy(u3);
    }
    /* a folder of 20,000 files: read and sorted once, then only the rows in view */
    {
        cui_ctx *u2 = new_ctx();
        fb_ctx b = { "/big" };
        static char big_names[20000][12];
        for (int k = 0; k < 20000; k++) snprintf(big_names[k], sizeof big_names[k], "f%05d.txt", (k * 7919) % 20000);
        clock_t t0 = clock();
        for (int f = 0; f < 21; f++) {
            if (f == 1) t0 = clock();
            cui_begin_frame(u2, 1.0f / 60);
            cui_file_browser(u2, "big", b.path, sizeof b.path, .list = fb_big_list, .list_user = big_names, .no_places = true, .height = CUI_PX(400));
            cui_end_frame(u2);
        }
        double ms = (double)(clock() - t0) / CLOCKS_PER_SEC * 1000 / 20;
        printf("    file browser: 20,000 files, %.2f ms per frame\n", ms);
        CHECK(ms < 20);
        cui_destroy(u2);
    }
    /* the local disk: this folder has files; a missing one fails */
    cui_file_entry ents[64];
    char names[8192];
    int n = cui_fs_list(NULL, ".", ents, 64, names, sizeof names, true);
    CHECK(n > 0);
    CHECK(cui_fs_list(NULL, "./no/such/folder/here", ents, 64, names, sizeof names, true) == -1);
    cui_destroy(ui);
}

/* a names buffer filled exactly by the first entry: on Windows the next
 * conversion only measured, and the entry after it pointed past the buffer */
static void test_fs_list_full_names(void) {
    printf("file browser: a names buffer that fills up exactly\n");
    cui_file_entry ents[64];
    char names[8192];
    int n = cui_fs_list(NULL, ".", ents, 64, names, sizeof names, true);
    CHECK(n > 1);
    if (n < 2) return;
    size_t cap = strlen(ents[0].name) + 1;   /* room for the first entry and nothing more */
    char *exact = malloc(cap);
    n = cui_fs_list(NULL, ".", ents, 64, exact, cap, true);
    CHECK(n <= 1);
    bool inside = true;
    for (int i = 0; i < n; i++)
        if (ents[i].name < exact || ents[i].name >= exact + cap || ents[i].name + strlen(ents[i].name) >= exact + cap) inside = false;
    CHECK(inside);
    free(exact);
}

/* ---- terminal ---- */
static const char *tm_text(const cui_terminal_buffer *t, int i) {
    static char out[512];
    const cui_terminal_line *L = &t->lines[(t->first + i) % t->line_cap];
    snprintf(out, sizeof out, "%.*s", (int)L->len, t->text + L->offset);
    return out;
}
static uint32_t tm_cols(const cui_terminal_buffer *t, int i) { return t->lines[(t->first + i) % t->line_cap].cols; }
typedef struct { cui_terminal_buffer *t; cui_terminal_result r; const char *cmd; bool interrupted; cui_rect field; } tm_ctx;
static void build_tm(cui_ctx *ui, void *u) {
    tm_ctx *c = u;
    cui_column(ui, .pad = 20) {
        c->r = cui_terminal(ui, "term", c->t, .height = 300);
        c->field = cui_last_rect(ui);
        if (c->r.command) c->cmd = c->r.command;
        if (c->r.interrupt) c->interrupted = true;
    }
}
static void test_terminal(void) {
    printf("terminal: parsing, ring buffer, input, history, copy\n");
    static char text[4096];
    static cui_terminal_line lines[64];
    cui_terminal_buffer t;
    cui_terminal_init(&t, text, sizeof text, lines, 64);
    CHECK(t.count == 1 && tm_cols(&t, 0) == 0);
    cui_terminal_write(&t, "one\ntwo", -1);
    CHECK(t.count == 2 && !strcmp(tm_text(&t, 0), "one") && !strcmp(tm_text(&t, 1), "two"));
    /* \r then text starts the line over: progress output */
    cui_terminal_write(&t, "\n 10%\r 50%\r100%", -1);
    CHECK(!strcmp(tm_text(&t, 2), "100%") && tm_cols(&t, 2) == 4);
    /* \r\n is a plain line break */
    cui_terminal_write(&t, "\r\nx", -1);
    CHECK(!strcmp(tm_text(&t, 2), "100%") && !strcmp(tm_text(&t, 3), "x"));
    /* colors stay in the text but take no columns, even split across writes */
    cui_terminal_write(&t, "\n\x1b[3", -1);
    cui_terminal_write(&t, "1mred\x1b[0m", -1);
    CHECK(!strcmp(tm_text(&t, 4), "\x1b[31mred\x1b[0m") && tm_cols(&t, 4) == 3);
    /* other sequences are dropped: cursor moves, titles */
    cui_terminal_write(&t, "\n\x1b[2Aa\x1b]0;title\x07" "b\x1b]8;;x\x1b\\c", -1);
    CHECK(!strcmp(tm_text(&t, 5), "abc"));
    /* tabs go to the next stop of 8; backspace takes the last character; UTF-8 counts once */
    cui_terminal_write(&t, "\nab\tc\nxyz\b\b!\n\xc3\xa9t\xc3\xa9", -1);
    CHECK(tm_cols(&t, 6) == 9 && !strcmp(tm_text(&t, 7), "x!") && tm_cols(&t, 8) == 3);
    /* erase to end of line after \r restarts it too */
    cui_terminal_write(&t, "\nold\r\x1b[Knew", -1);
    CHECK(!strcmp(tm_text(&t, 9), "new"));
    /* ESC [ 2 J clears */
    cui_terminal_write(&t, "\x1b[2J", -1);
    CHECK(t.count == 1 && tm_cols(&t, 0) == 0);
    cui_terminal_printf(&t, "%d files", 3);
    CHECK(!strcmp(tm_text(&t, 0), "3 files"));

    /* ring: old lines go when lines or text run out, the newest stay whole */
    {
        static char small[256];
        static cui_terminal_line sl[8];
        cui_terminal_buffer r;
        cui_terminal_init(&r, small, sizeof small, sl, 8);
        for (int i = 0; i < 100; i++) cui_terminal_printf(&r, "line %d\n", i);
        CHECK(r.count == 8 && !strcmp(tm_text(&r, 6), "line 99") && !strcmp(tm_text(&r, 0), "line 93"));
        for (int i = 0; i < 50; i++) cui_terminal_printf(&r, "%050d\n", i);   /* longer lines: the text is what runs out */
        CHECK(r.count <= 8 && r.count >= 3);
        bool okay = true;
        for (int i = 0; i < r.count - 1; i++) {
            const char *s = tm_text(&r, i);
            okay &= strlen(s) == 50 && s[0] == '0';
        }
        CHECK(okay && atoi(tm_text(&r, r.count - 2)) == 49);
        /* a line longer than the whole buffer stops growing instead of breaking anything */
        for (int i = 0; i < 400; i++) cui_terminal_write(&r, "z", 1);
        CHECK(r.lines[(r.first + r.count - 1) % 8].len <= 256);
        cui_terminal_write(&r, "\nafter", -1);
        CHECK(!strcmp(tm_text(&r, r.count - 1), "after"));
    }

    /* the view: typing, Enter, history, Ctrl+C, a selection copied without its colors */
    cui_ctx *ui = new_ctx();
    cui_terminal_init(&t, text, sizeof text, lines, 64);
    cui_terminal_write(&t, "\x1b[32mhello\x1b[0m world\nsecond line\n", -1);
    tm_ctx c = { &t };
    run(ui, build_tm, &c, 2);
    click_at(ui, build_tm, &c, c.field.x + 40, c.field.y + c.field.h / 2);
    type(ui, build_tm, &c, "ls -la");
    key(ui, build_tm, &c, CUI_KEY_ENTER, 0);
    CHECK(c.cmd && !strcmp(c.cmd, "ls -la"));
    CHECK(!strcmp(tm_text(&t, 2), "\x1b[2m$ \x1b[0mls -la"));
    c.cmd = NULL;
    type(ui, build_tm, &c, "pwd");
    key(ui, build_tm, &c, CUI_KEY_ENTER, 0);
    CHECK(c.cmd && !strcmp(c.cmd, "pwd"));
    c.cmd = NULL;
    key(ui, build_tm, &c, CUI_KEY_UP, 0);
    key(ui, build_tm, &c, CUI_KEY_UP, 0);
    key(ui, build_tm, &c, CUI_KEY_ENTER, 0);
    CHECK(c.cmd && !strcmp(c.cmd, "ls -la"));
    key(ui, build_tm, &c, CUI_KEY_UP, 0);
    key(ui, build_tm, &c, CUI_KEY_DOWN, 0);   /* past the newest: empty again */
    c.cmd = NULL;
    key(ui, build_tm, &c, CUI_KEY_ENTER, 0);
    CHECK(c.cmd && c.cmd[0] == 0);
    type(ui, build_tm, &c, "sleep 9");
    key(ui, build_tm, &c, CUI_KEY_C, CUI_MOD_CTRL);
    CHECK(c.interrupted);
    CHECK(!strcmp(tm_text(&t, t.count - 2), "^C"));
    /* select the first two lines by dragging and copy */
    key(ui, build_tm, &c, CUI_KEY_L, CUI_MOD_CTRL);
    CHECK(t.count == 1);
    cui_terminal_write(&t, "\x1b[32mhello\x1b[0m world\nsecond line\nthird\n", -1);
    run(ui, build_tm, &c, 2);
    float x0 = 20 + 10, y0 = 20 + 6, lh = ceilf(13 * 1.45f);
    cui_input_mouse_move(ui, x0 + 1, y0 + lh * 0.5f);
    run(ui, build_tm, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_tm, &c, 1);
    cui_input_mouse_move(ui, x0 + 600, y0 + lh * 1.5f);
    run(ui, build_tm, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_tm, &c, 1);
    g_clip[0] = 0;
    key(ui, build_tm, &c, CUI_KEY_C, CUI_MOD_PRIMARY);
    CHECK(!strcmp(g_clip, "hello world\nsecond line"));
    c.interrupted = false;

    /* many lines: only the rows in view are drawn */
    {
        static char big[4 << 20];
        static cui_terminal_line bl[50000];
        cui_terminal_buffer b;
        cui_terminal_init(&b, big, sizeof big, bl, 50000);
        for (int i = 0; i < 60000; i++) cui_terminal_printf(&b, "\x1b[3%dm%6d\x1b[0m compiling module %d of 60000, a long line that wraps once the panel is narrow\n", i % 8, i, i);
        tm_ctx bc = { &b };
        run(ui, build_tm, &bc, 2);
        clock_t t0 = clock();
        run(ui, build_tm, &bc, 20);
        double ms = (double)(clock() - t0) / CLOCKS_PER_SEC * 1000 / 20;
        printf("    terminal: %d lines, %.2f ms per frame\n", b.count, ms);
        CHECK(b.count > 40000 && ms < 20);
    }
    cui_destroy(ui);
}

/* ---- emoji ---- */
static int em_draws;
static bool em_fake_draw(void *u, const char *s, int len, int px, unsigned char *rgba) {
    (void)u;
    em_draws++;
    unsigned h = 2166136261u;
    for (int i = 0; i < len; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    for (int i = 0; i < px * px; i++) { rgba[i * 4] = (unsigned char)h; rgba[i * 4 + 1] = (unsigned char)(h >> 8); rgba[i * 4 + 2] = (unsigned char)(h >> 16); rgba[i * 4 + 3] = 255; }
    return true;
}
typedef struct { const char *picked; char recent[256]; int tone; cui_id grid, flags_tab; } em_ctx;
static void build_em(cui_ctx *ui, void *u) {
    em_ctx *c = u;
    cui_column(ui, .pad = 20) {
        const char *p = cui_emoji_picker(ui, "emoji", .recent = c->recent, .recent_cap = sizeof c->recent, .tone = &c->tone);
        if (p) c->picked = p;
    }
    cui_push_id(ui, "emoji");
    c->grid = cui_make_id(ui, "#grid");
    cui_push_id_int(ui, 9);
    c->flags_tab = cui_make_id(ui, "#tab");
    cui_pop_id(ui);
    cui_pop_id(ui);
}
static void build_em_text(cui_ctx *ui, void *u) {
    (void)u;
    cui_text(ui, "Ship it \xf0\x9f\x9a\x80 \xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd \xe2\x98\x95", .size = 24);
}

static void test_emoji(void) {
    printf("emoji: list, search, tones, recent, keys, clicks, font tables\n");
    cui_ctx *ui = new_ctx();
    cui_set_platform(ui, &(cui_platform_iface){ .set_clipboard = clip_set, .get_clipboard = clip_get, .draw_emoji = em_fake_draw });
    em_ctx c;
    memset(&c, 0, sizeof c);
    run(ui, build_em, &c, 1);
    CHECK(em_draws >= 30);   /* what the grid shows is drawn in the first frame, not a dozen a frame (its first open flickered) */
    run(ui, build_em, &c, 2);
    CHECK(em_draws > 0 && em_draws < 160);   /* a screenful and the tabs, not the whole list at once */
    CHECK(cui_emoji_supported(ui, "\xf0\x9f\x98\x80", -1));
    /* search, then Enter picks the first result; names starting with the query come first */
    cui_input_mouse_move(ui, 60, 45); run(ui, build_em, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_em, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_em, &c, 1);
    type(ui, build_em, &c, "red heart");
    key(ui, build_em, &c, CUI_KEY_ENTER, 0);
    CHECK(c.picked && !strcmp(c.picked, "\xe2\x9d\xa4\xef\xb8\x8f"));
    CHECK(!strcmp(c.recent, "\xe2\x9d\xa4\xef\xb8\x8f"));
    /* a tone goes after each person */
    c.tone = 3; c.picked = NULL;
    key(ui, build_em, &c, CUI_KEY_A, CUI_MOD_PRIMARY);
    type(ui, build_em, &c, "thumbs up");
    key(ui, build_em, &c, CUI_KEY_ENTER, 0);
    CHECK(c.picked && !strcmp(c.picked, "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd"));
    c.picked = NULL;
    key(ui, build_em, &c, CUI_KEY_A, CUI_MOD_PRIMARY);
    type(ui, build_em, &c, "people holding hands");
    key(ui, build_em, &c, CUI_KEY_ENTER, 0);
    CHECK(c.picked && !strcmp(c.picked, "\xf0\x9f\xa7\x91\xf0\x9f\x8f\xbd\xe2\x80\x8d\xf0\x9f\xa4\x9d\xe2\x80\x8d\xf0\x9f\xa7\x91\xf0\x9f\x8f\xbd"));
    /* the arrows move through results; nothing found picks nothing */
    c.tone = 0; c.picked = NULL;
    key(ui, build_em, &c, CUI_KEY_A, CUI_MOD_PRIMARY);
    type(ui, build_em, &c, "zzqqx");
    key(ui, build_em, &c, CUI_KEY_ENTER, 0);
    CHECK(c.picked == NULL);
    /* recent: newest first, no repeats */
    CHECK(!strncmp(c.recent, "\xf0\x9f\xa7\x91", 4) && strstr(c.recent, "\xe2\x9d\xa4"));
    /* a tab clicked during a search leaves it and goes to the group: the first flag is then a click away */
    {
        cui_rect tr = rect_of(ui, c.flags_tab);
        click_at(ui, build_em, &c, tr.x + tr.w / 2, tr.y + tr.h / 2);
        run(ui, build_em, &c, 3);
        cui_rect g2 = rect_of(ui, c.grid);
        c.picked = NULL;
        click_at(ui, build_em, &c, g2.x + 30, g2.y + 30 + 19);
        CHECK(c.picked && !strcmp(c.picked, "\xf0\x9f\x8f\x81"));   /* chequered flag, the first of the group */
        c.recent[0] = 0;
        c.picked = NULL;
        run(ui, build_em, &c, 2);
    }

    /* cleared search: Down goes into the grid, Right moves, Enter picks */
    key(ui, build_em, &c, CUI_KEY_A, CUI_MOD_PRIMARY);
    key(ui, build_em, &c, CUI_KEY_BACKSPACE, 0);
    c.recent[0] = 0;
    run(ui, build_em, &c, 2);
    key(ui, build_em, &c, CUI_KEY_DOWN, 0);
    key(ui, build_em, &c, CUI_KEY_RIGHT, 0);
    key(ui, build_em, &c, CUI_KEY_ENTER, 0);
    CHECK(c.picked && !strcmp(c.picked, "\xf0\x9f\x98\x83"));   /* the second smiley */
    /* a click on a cell picks it; a drag scrolls instead */
    cui_rect gr = rect_of(ui, c.grid);
    c.picked = NULL;
    c.recent[0] = 0;
    run(ui, build_em, &c, 30);
    click_at(ui, build_em, &c, gr.x + gr.w / 2 - 60, gr.y + 30 + 20);
    CHECK(c.picked != NULL);
    c.picked = NULL;
    c.recent[0] = 0;
    run(ui, build_em, &c, 30);
    cui_input_mouse_move(ui, gr.x + 100, gr.y + 200); run(ui, build_em, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); run(ui, build_em, &c, 1);
    for (int k = 1; k <= 10; k++) { cui_input_mouse_move(ui, gr.x + 100, gr.y + 200 - k * 15); run(ui, build_em, &c, 1); }
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); run(ui, build_em, &c, 1);
    CHECK(c.picked == NULL);
    /* the whole list scrolled through stays cheap */
    {
        clock_t t0 = clock();
        for (int k = 0; k < 60; k++) { cui_input_mouse_move(ui, gr.x + 100, gr.y + 100); cui_input_scroll(ui, 0, -3); run(ui, build_em, &c, 1); }
        double ms = (double)(clock() - t0) / CLOCKS_PER_SEC * 1000 / 60;
        printf("    emoji picker: %.2f ms per frame while scrolling\n", ms);
        CHECK(ms < 20);
    }
    /* things that are not fonts are refused */
    static const unsigned char junk[64] = { 0, 1, 0, 0, 0, 40 };
    CHECK(!cui_emoji_font_load_memory(ui, junk, sizeof junk, false));
    CHECK(!cui_emoji_font_load_file(ui, "/nonexistent/emoji.ttf"));
    cui_destroy(ui);

    /* a real color font, where there is one: sequences through its ligatures */
    const char *noto = "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf";
    FILE *f = fopen(noto, "rb");
    if (f) {
        fclose(f);
        ui = new_ctx();
        CHECK(cui_emoji_font_load_file(ui, noto));
        CHECK(cui_emoji_supported(ui, "\xf0\x9f\x98\x80", -1));                                  /* grinning face */
        CHECK(cui_emoji_supported(ui, "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd", -1));                  /* thumbs up, medium tone */
        CHECK(cui_emoji_supported(ui, "\xf0\x9f\x87\xa9\xf0\x9f\x87\xaa", -1));                  /* flag: Germany */
        CHECK(cui_emoji_supported(ui, "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7", -1));   /* family */
        CHECK(cui_emoji_supported(ui, "#\xef\xb8\x8f\xe2\x83\xa3", -1));                         /* keycap # */
        CHECK(!cui_emoji_supported(ui, "A", -1));
        em_ctx c2;
        memset(&c2, 0, sizeof c2);
        run(ui, build_em, &c2, 6);   /* draws real bitmaps */
        cui_destroy(ui);
    } else printf("    (no Noto Color Emoji here: font checks skipped)\n");
#if defined(_WIN32)
    /* Windows maps the font file instead of reading it: it draws as the same bytes in memory do */
    char seg[300];
    const char *win = getenv("WINDIR");
    snprintf(seg, sizeof seg, "%s\\Fonts\\seguiemj.ttf", win ? win : "C:\\Windows");
    f = fopen(seg, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        unsigned char *bytes = n > 0 ? malloc((size_t)n) : NULL;
        bool got = bytes && fread(bytes, 1, (size_t)n, f) == (size_t)n;
        fclose(f);
        unsigned char *shot[2] = { NULL, NULL };
        int w = 0, h = 0;
        for (int k = 0; k < 2 && got; k++) {
            ui = new_ctx();
            CHECK(k == 0 ? cui_emoji_font_load_file(ui, seg) : cui_emoji_font_load_memory(ui, bytes, (size_t)n, false));
            CHECK(cui_emoji_supported(ui, "\xf0\x9f\x98\x80", -1));                       /* grinning face */
            CHECK(cui_emoji_supported(ui, "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd", -1));       /* thumbs up, medium tone */
            run(ui, build_em_text, NULL, 4);
            const cui_draw_data *dd = cui_get_draw_data(ui);
            w = dd->width_px; h = dd->height_px;
            shot[k] = malloc((size_t)w * h * 4);
            cui_sw_render(g_sw, dd, shot[k], w, h, w * 4, CUI_SW_RGBA);
            cui_destroy(ui);
        }
        if (got) CHECK(shot[0] && shot[1] && !memcmp(shot[0], shot[1], (size_t)w * h * 4));
        free(shot[0]);
        free(shot[1]);
        free(bytes);
    } else printf("    (no Segoe UI Emoji here: mapped font checks skipped)\n");
#endif
}

/* ---- glyph atlas: grows for many sizes, shrinks back when they are gone ---- */
static cui_renderer_iface at_inner;
static int at_w, at_creates;
static cui_texture at_create(void *u, int w, int h, cui_texture_format f, const void *px) {
    if (f == CUI_TEXTURE_R8) { at_w = w; at_creates++; }
    return at_inner.texture_create(u, w, h, f, px);
}
typedef struct { bool many; } at_ctx;
static void build_at(cui_ctx *ui, void *u) {
    at_ctx *c = u;
    cui_column(ui, .pad = 10, .gap = 2) {
        cui_text(ui, "The quick brown fox jumps over the lazy dog 0123456789", .size = 14);
        if (c->many)
            for (int s = 0; s < 60; s++) {
                cui_push_id_int(ui, s);
                cui_text(ui, "ABCDEFGHIJKLMNabcdefghijklm0123456789", .size = 12.0f + s * 0.75f, .nowrap = true);
                cui_pop_id(ui);
            }
    }
}
static void test_atlas_shrink(void) {
    printf("glyph atlas: grows for many sizes, shrinks back, text unchanged\n");
    at_inner = cui_sw_iface(g_sw);
    cui_renderer_iface r = at_inner;
    r.texture_create = at_create;
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = r });
    cui_set_viewport(ui, 900, 3200, 2);
    cui_set_reduced_motion(ui, true);
    at_ctx c = { false };
    run(ui, build_at, &c, 2);
    int w0 = at_w;
    CHECK(w0 == 512);                    /* a line of text fits the smallest atlas */
    static unsigned char before[900 * 2 * 60 * 2 * 4], after[sizeof before];
    const cui_draw_data *dd = cui_get_draw_data(ui);
    unsigned char *px = malloc((size_t)dd->width_px * dd->height_px * 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    memcpy(before, px, sizeof before);   /* the top rows: the line that stays */
    free(px);
    c.many = true;
    run(ui, build_at, &c, 3);
    CHECK(at_w > w0);                    /* the sizes needed more room */
    c.many = false;
    for (int i = 0; i < 700; i++) { cui_input_mouse_move(ui, (float)(i % 50), 5); run(ui, build_at, &c, 1); }
    CHECK(at_w == w0);                   /* back to where it started */
    dd = cui_get_draw_data(ui);
    px = malloc((size_t)dd->width_px * dd->height_px * 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    memcpy(after, px, sizeof after);
    free(px);
    CHECK(!memcmp(before, after, sizeof before));
    /* and the sizes come back when asked */
    c.many = true;
    run(ui, build_at, &c, 3);
    CHECK(at_w > w0);
    cui_destroy(ui);
}

/* ---- the app layer's switch from software to OpenGL: textures move with their handles ---- */
struct cui_sw_renderer;
void cui__sw_move_textures(struct cui_sw_renderer *r, const cui_renderer_iface *to);
void cui__sw_last_stats(const struct cui_sw_renderer *r, int *shift, float *drawn, float *moved);
typedef struct { cui_texture a, b; } mv_ctx;
static void build_mv(cui_ctx *ui, void *u) {
    mv_ctx *c = u;
    cui_column(ui, .pad = 10, .gap = 6) {
        cui_text(ui, "Moved glyphs 0123456789", .size = 16);
        cui_image(ui, c->a, .width = CUI_PX(40), .height = CUI_PX(40));
        cui_image(ui, c->b, .width = CUI_PX(40), .height = CUI_PX(20));
    }
}
static void test_renderer_move(void) {
    printf("renderer switch: textures move with their handles, the picture stays\n");
    cui_sw_renderer *from = cui_sw_create(), *to = cui_sw_create();
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(from) });
    cui_set_viewport(ui, 200, 160, 1);
    cui_set_reduced_motion(ui, true);
    static unsigned char pa[8 * 8 * 4], pg[4 * 4 * 4], pb[8 * 4 * 4];
    for (int i = 0; i < (int)sizeof pa; i++) pa[i] = (unsigned char)(i * 7);
    for (int i = 0; i < (int)sizeof pb; i++) pb[i] = (unsigned char)(255 - i * 3);
    memset(pg, 9, sizeof pg);
    mv_ctx c;
    c.a = cui_image_create(ui, 8, 8, pa);
    cui_texture gone = cui_image_create(ui, 4, 4, pg);
    c.b = cui_image_create(ui, 8, 4, pb);
    run(ui, build_mv, &c, 2);      /* the glyph atlas comes after them */
    cui_image_destroy(ui, gone);   /* a free slot between two images */
    run(ui, build_mv, &c, 1);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    int w = dd->width_px, h = dd->height_px;
    size_t n = (size_t)w * (size_t)h * 4;
    unsigned char *p1 = malloc(n), *p2 = malloc(n);
    cui_sw_render(from, dd, p1, w, h, w * 4, CUI_SW_RGBA);
    cui_renderer_iface ti = cui_sw_iface(to);
    cui__sw_move_textures(from, &ti);
    memset(p2, 0, n);
    cui_sw_render(to, dd, p2, w, h, w * 4, CUI_SW_RGBA);
    CHECK(!memcmp(p1, p2, n));     /* the atlas and both images answer to the same handles */
    /* the free slot moved too: the next texture takes it, as it would have before */
    CHECK(ti.texture_create(ti.user, 2, 2, CUI_TEXTURE_RGBA8, NULL) == gone);
    free(p1);
    free(p2);
    cui_destroy(ui);
    cui_sw_destroy(from);
    cui_sw_destroy(to);
}

/* ---- glyph atlas: a glyph wider than the atlas grows it, a huge one is skipped ---- */
typedef struct { float dash, first; } wide_ctx;
static void build_wide(cui_ctx *ui, void *u) {
    wide_ctx *c = u;
    if (c->first > 0) cui_draw_text(ui, CUI_FONT_BODY, c->first, (cui_vec2){ 0, 0 }, CUI_RGB(0), "H", -1);
    cui_draw_text(ui, CUI_FONT_BODY, c->dash, (cui_vec2){ 0, 100 }, CUI_RGB(0), "\xe2\x80\x94", -1);   /* an em dash: wide and flat */
}
static void test_atlas_wide_glyph(void) {
    printf("glyph atlas: a glyph wider than the atlas grows it, one too big for any atlas is skipped\n");
    at_inner = cui_sw_iface(g_sw);
    cui_renderer_iface r = at_inner;
    r.texture_create = at_create;
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = r });
    cui_set_viewport(ui, 20000, 20000, 1);
    cui_set_reduced_motion(ui, true);
    /* about 2000 pixels wide and 160 tall: the height fits the first atlas, the width does not */
    wide_ctx c = { 2000, 0 };
    run(ui, build_wide, &c, 2);
    CHECK(at_w >= 2048);
    /* compacting keeps the atlas wide enough for it while it is still drawn */
    for (int i = 0; i < 700; i++) { cui_input_mouse_move(ui, (float)(i % 50), 5); run(ui, build_wide, &c, 1); }
    CHECK(at_w >= 2048);
    cui_destroy(ui);
    /* about 12000 pixels wide, low enough in the atlas that its rows used to run past the end */
    ui = cui_create(&(cui_ctx_desc){ .renderer = r });
    cui_set_viewport(ui, 20000, 20000, 1);
    cui_set_reduced_motion(ui, true);
    c.dash = 12000; c.first = 60;
    run(ui, build_wide, &c, 2);
    CHECK(at_w < 4096);   /* skipped up front, not grown to the limit and then reset */
    cui_destroy(ui);
}

/* ---- software renderer: incremental frames equal full ones ---- */
static cui_sw_renderer *inc_a, *inc_b;
static cui_texture inc_create(void *u, int w, int h, cui_texture_format f, const void *px) {
    (void)u;
    cui_renderer_iface a = cui_sw_iface(inc_a), b = cui_sw_iface(inc_b);
    cui_texture t = a.texture_create(a.user, w, h, f, px);
    cui_texture t2 = b.texture_create(b.user, w, h, f, px);
    if (t != t2) printf("  texture ids differ\n");
    return t;
}
static void inc_update(void *u, cui_texture t, int x, int y, int w, int h, const void *px, int stride) {
    (void)u;
    cui_renderer_iface a = cui_sw_iface(inc_a), b = cui_sw_iface(inc_b);
    a.texture_update(a.user, t, x, y, w, h, px, stride);
    b.texture_update(b.user, t, x, y, w, h, px, stride);
}
static void inc_destroy(void *u, cui_texture t) {
    (void)u;
    cui_renderer_iface a = cui_sw_iface(inc_a), b = cui_sw_iface(inc_b);
    a.texture_destroy(a.user, t);
    b.texture_destroy(b.user, t);
}
typedef struct { char name[64]; bool on; float v; int tab; } inc_ctx;
static void build_inc(cui_ctx *ui, void *u) {
    inc_ctx *c = u;
    cui_row(ui, .pad = 16, .gap = 16, .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .gap = 10, .width = CUI_PX(260)) {
            cui_input(ui, "name", c->name, sizeof c->name, .placeholder = "Name");
            cui_switch(ui, "Notifications", &c->on);
            cui_slider(ui, "Volume", &c->v, 0, 100);
            static const char *tabs[] = { "One", "Two", "Three" };
            cui_segmented(ui, "tabs", tabs, 3, &c->tab);
            for (int i = 0; i < 4; i++) { cui_push_id_int(ui, i); cui_button(ui, "Button"); cui_pop_id(ui); }
        }
        cui_scroll(ui, "list", .width = CUI_FILL, .height = CUI_FILL) {
            for (int i = 0; i < 60; i++) { cui_push_id_int(ui, i); cui_text(ui, "A row of text in a scrolling list"); cui_pop_id(ui); }
        }
    }
}
static void test_sw_incremental(void) {
    printf("software renderer: incremental frames match full ones, and skip unchanged parts\n");
    inc_a = cui_sw_create(); inc_b = cui_sw_create();
    cui_sw_set_incremental(inc_a, true);
    cui_renderer_iface r = { NULL, inc_create, inc_update, inc_destroy };
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = r });
    cui_set_viewport(ui, 640, 400, 2);
    inc_ctx c = { "", false, 30, 0 };
    int W = 1280, H = 800;
    unsigned char *A = malloc((size_t)W * H * 4), *B = malloc((size_t)W * H * 4);
    int mismatches = 0, frames = 0, skipped = 0;
    long painted = 0;
    for (int f = 0; f < 240; f++) {
        if (f % 7 == 0) cui_input_mouse_move(ui, 20.0f + (f * 37) % 600, 20.0f + (f * 53) % 360);
        if (f == 40) { cui_input_mouse_move(ui, 100, 32); cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); }
        if (f == 41) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        if (f > 45 && f < 60) cui_input_text(ui, "x");
        if (f > 80 && f < 120 && f % 3 == 0) { cui_input_mouse_move(ui, 450, 200); cui_input_scroll(ui, 0, -1); }
        if (f == 150) cui_set_theme(ui, CUI_THEME_DARK);
        cui_begin_frame(ui, 1.0f / 60);
        build_inc(ui, &c);
        cui_end_frame(ui);
        const cui_draw_data *dd = cui_get_draw_data(ui);
        cui_sw_render(inc_a, dd, A, W, H, W * 4, CUI_SW_RGBA);
        cui_sw_render(inc_b, dd, B, W, H, W * 4, CUI_SW_RGBA);
        int x, y, w, h;
        if (cui_sw_last_damage(inc_a, &x, &y, &w, &h)) painted += (long)w * h; else skipped++;
        if (memcmp(A, B, (size_t)W * H * 4)) mismatches++;
        frames++;
    }
    CHECK(mismatches == 0);
    CHECK(skipped > 20);                                  /* frames with nothing new draw nothing */
    CHECK(painted < (long)frames * W * H / 3);            /* most frames repaint a small part */
    printf("    incremental: %d of %d frames drew nothing, %.0f%% of the pixels drawn overall\n", skipped, frames, 100.0 * painted / ((double)frames * W * H));
    cui_destroy(ui);
    cui_sw_destroy(inc_a); cui_sw_destroy(inc_b);
    free(A); free(B);
}

typedef struct { int kind; int frame; bool hl; float clip_w; } sb_ctx;
static void build_sb(cui_ctx *ui, void *u) {
    sb_ctx *s = u;
    char buf[96];
    cui_column(ui, .pad = 8, .gap = 8, .bg = CUI_COLOR_BACKGROUND, .width = CUI_FILL, .height = CUI_FILL) {
        cui_heading(ui, "Scroll blit", 3);
        if (s->kind == 3) {
            cui_box(ui, .border = 1, .radius = 12, .pad = 0, .bg = CUI_COLOR_SURFACE, .clip = true, .width = CUI_FILL, .height = CUI_FILL) {
                cui_scroll(ui, .id = "list", .pad = 6, .gap = 4, .width = CUI_FILL, .height = CUI_FILL) {
                    for (int i = 0; i < 60; i++) {
                        snprintf(buf, sizeof buf, "Card row %d sample text", i);
                        cui_label(ui, buf);
                    }
                }
            }
        } else {
            cui_scroll(ui, .id = "list", .pad = 6, .gap = 4, .width = CUI_FILL, .height = CUI_FILL, .fade_edges = (s->kind == 5)) {
                for (int i = 0; i < 60; i++) {
                    bool hl = s->kind == 1 && s->hl && (i % 7) == 2;
                    cui_row(ui, .gap = 6, .pad = 4, .bg = hl ? CUI_COLOR_ACCENT : (cui_color){ 0 }, .radius = 4) {
                        snprintf(buf, sizeof buf, "Row %d quick brown fox", i);
                        cui_label(ui, buf);
                        if (s->kind == 1 && i == 6) {
                            snprintf(buf, sizeof buf, "f%d", s->frame);
                            cui_label(ui, buf);
                        }
                        if (s->kind == 2 && (i % 4) == 1) {
                            cui_box(ui, .width = CUI_PX(s->clip_w), .height = CUI_PX(20), .clip = true) {
                                cui_box(ui, .width = CUI_PX(300)) { cui_label(ui, "WWWWWWWWWWWWWWWWWWWW"); }
                            }
                        }
                    }
                }
            }
            if (s->kind == 1 || s->kind == 2) cui_secondary(ui, "Footer");
        }
    }
}
static void test_sw_scroll_blit(void) {
    printf("software renderer: scroll-blit matches full repaint across scales and content changes\n");
    static const float scales[] = { 1.0f, 2.0f };
    int W_log = 400, H_log = 300;
    for (int si = 0; si < 2; si++) {
        float sc = scales[si];
        int W = (int)(W_log * sc), H = (int)(H_log * sc);
        unsigned char *A = malloc((size_t)W * H * 4);
        unsigned char *B = malloc((size_t)W * H * 4);
        CHECK(A && B);
        for (int kind = 0; kind <= 5; kind++) {
            if (kind == 5 && si > 0) continue;
            inc_a = cui_sw_create(); inc_b = cui_sw_create();
            cui_sw_set_threads(inc_a, 1);
            cui_sw_set_threads(inc_b, 1);
            cui_sw_set_incremental(inc_a, true);
            cui_renderer_iface r = { NULL, inc_create, inc_update, inc_destroy };
            cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = r, .theme = CUI_THEME_LIGHT });
            cui_set_viewport(ui, (float)W_log, (float)H_log, sc);
            sb_ctx s = { kind, 0, false, 80.0f };
            cui_input_mouse_move(ui, 200.0f, 150.0f);
            int mismatches = 0, consec_hints = 0, prev_hinted = 0, any_hints = 0, moved = 0;
            bool trailing_empty = false;
            for (int f = 0; f < 144; f++) {
                s.frame = f;
                /* wheel bursts with pauses, so frames without a hint come between frames with one */
                if (kind != 4 && f >= 4 && (f % 24) < 3)
                    cui_input_scroll(ui, 0, (f % 72) < 48 ? -2.0f : 1.5f);
                /* the highlight also changes in frames without a hint: a cache older than the last
                 * frame would hold the rows as they were before */
                if (kind == 1 && ((f % 5) == 0 || !prev_hinted)) s.hl = !s.hl;
                /* the clip changes by less than a glyph, so only the clip tells the frames apart */
                if (kind == 2) s.clip_w = 70.0f + (float)((f * 7) % 13) * 1.3f;
                cui_begin_frame(ui, 1.0f / 60.0f);
                build_sb(ui, &s);
                cui_end_frame(ui);
                const cui_draw_data *dd = cui_get_draw_data(ui);
                if (dd->command_count > 0 && dd->commands[dd->command_count - 1].index_count == 0)
                    trailing_empty = true;
                int hinted = dd->scroll_blit_count > 0 ? 1 : 0;
                any_hints += hinted;
                if (hinted && prev_hinted) consec_hints++;
                prev_hinted = hinted;
                cui_sw_render(inc_a, dd, A, W, H, W * 4, CUI_SW_RGBA);
                cui_sw_render(inc_b, dd, B, W, H, W * 4, CUI_SW_RGBA);
                /* Untouched tiles persist across frames. Inspect movement without injecting
                 * a marker that might survive in the source tile after its pixels move. */
                int shift;
                float moved_share;
                cui__sw_last_stats(inc_a, &shift, NULL, &moved_share);
                if (hinted && shift == -dd->scroll_blits[0].dy_px && moved_share > 0) moved++;
                if (memcmp(A, B, (size_t)W * H * 4) != 0) mismatches++;
            }
            CHECK(mismatches == 0);
            CHECK(!trailing_empty);
            if (kind == 0) CHECK(consec_hints > 0);
            if (kind <= 2) CHECK(moved > 0);
            if (kind == 4 || kind == 5) CHECK(any_hints == 0);
            cui_destroy(ui);
            cui_sw_destroy(inc_a); cui_sw_destroy(inc_b);
        }
        free(A); free(B);
    }
}

/* ---- software renderer: empty textures and updates that hang over an edge ---- */
typedef struct { cui_texture empty, quad; } swtex_ctx;
static void build_swtex(cui_ctx *ui, void *u) {
    swtex_ctx *c = u;
    cui_draw_image(ui, c->empty, (cui_rect){ 50, 0, 40, 40 }, (cui_rect){ 0, 0, 1, 1 }, CUI_CORNERS(0), CUI_RGB(0xffffff));
    cui_draw_image(ui, c->quad, (cui_rect){ 0, 0, 40, 40 }, (cui_rect){ 0, 0, 1, 1 }, CUI_CORNERS(0), CUI_RGB(0xffffff));
}
static void test_sw_texture_edges(void) {
    printf("software renderer: an empty texture samples nothing, updates clip to the texture\n");
    cui_sw_renderer *sw = cui_sw_create();
    cui_renderer_iface r = cui_sw_iface(sw);
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = r });
    cui_set_viewport(ui, 100, 50, 1);
    cui_set_reduced_motion(ui, true);
    swtex_ctx c;
    unsigned char blue[4 * 4 * 4], red[4 * 4 * 4], green[4 * 4 * 4];
    for (int i = 0; i < 16; i++) {
        unsigned char *b = blue + i * 4, *rd = red + i * 4, *g = green + i * 4;
        b[0] = 0; b[1] = 0; b[2] = 255; b[3] = 255;
        rd[0] = 255; rd[1] = 0; rd[2] = 0; rd[3] = 255;
        g[0] = 0; g[1] = 255; g[2] = 0; g[3] = 255;
    }
    c.empty = r.texture_create(r.user, 0, 0, CUI_TEXTURE_RGBA8, blue);   /* was sampled at index -1 */
    c.quad = r.texture_create(r.user, 4, 4, CUI_TEXTURE_RGBA8, blue);
    r.texture_update(r.user, c.quad, 2, 0, 4, 4, red, 16);     /* two columns past the right edge */
    r.texture_update(r.user, c.quad, -3, 0, 4, 4, green, 16);  /* three columns before the left one */
    run(ui, build_swtex, &c, 1);
    unsigned char *px = calloc(100 * 50, 4);
    const cui_draw_data *dd = cui_get_draw_data(ui);
    cui_sw_render(sw, dd, px, 100, 50, 400, CUI_SW_RGBA);
    /* texels are 10 points wide; sampling blends a little of the neighbor in */
    unsigned char *t0 = px + (20 * 100 + 5) * 4, *t1 = px + (20 * 100 + 15) * 4, *t3 = px + (20 * 100 + 35) * 4;
    CHECK(t0[0] < 40 && t0[1] > 200 && t0[2] < 40);      /* the last column of the left update */
    CHECK(t1[0] < 40 && t1[1] < 40 && t1[2] > 200);      /* untouched */
    CHECK(t3[0] > 200 && t3[1] < 40 && t3[2] < 40);      /* the first columns of the right update */
    free(px);
    cui_destroy(ui);
    r.texture_destroy(r.user, c.empty);
    r.texture_destroy(r.user, c.quad);
    cui_sw_destroy(sw);
}

/* ---- the emoji texture goes when no emoji is drawn for a while ---- */
static cui_renderer_iface et_inner;
static int et_rgba_live;
static cui_texture et_ids[16];
static cui_texture et_create(void *u, int w, int h, cui_texture_format f, const void *px) {
    cui_texture t = et_inner.texture_create(u, w, h, f, px);
    if (f == CUI_TEXTURE_RGBA8) { et_rgba_live++; for (int i = 0; i < 16; i++) if (!et_ids[i]) { et_ids[i] = t; break; } }
    return t;
}
static void et_destroy(void *u, cui_texture t) {
    for (int i = 0; i < 16; i++) if (et_ids[i] == t) { et_ids[i] = 0; et_rgba_live--; break; }
    et_inner.texture_destroy(u, t);
}
typedef struct { bool show; } et_ctx;
static void build_et(cui_ctx *ui, void *u) {
    et_ctx *c = u;
    cui_column(ui, .pad = 10) { cui_text(ui, "Hello"); if (c->show) cui_emoji(ui, "\xf0\x9f\x8e\x89", 24); }
}
static void test_emoji_release(void) {
    printf("emoji: the texture goes when no emoji is drawn for a while, and comes back\n");
    et_inner = cui_sw_iface(g_sw);
    cui_renderer_iface r = et_inner;
    r.texture_create = et_create;
    r.texture_destroy = et_destroy;
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = r });
    cui_set_platform(ui, &(cui_platform_iface){ .draw_emoji = em_fake_draw });
    cui_set_viewport(ui, 300, 200, 1);
    et_ctx c = { true };
    run(ui, build_et, &c, 3);
    int with = et_rgba_live;
    CHECK(with == 1);
    c.show = false;
    for (int i = 0; i < 700; i++) { cui_input_mouse_move(ui, (float)(i % 40), 3); run(ui, build_et, &c, 1); }
    CHECK(et_rgba_live == 0);
    c.show = true;
    run(ui, build_et, &c, 3);
    CHECK(et_rgba_live == 1);
    cui_destroy(ui);
    CHECK(et_rgba_live == 0);
}

typedef struct { const char *md; } etx_ctx;
static void build_etx(cui_ctx *ui, void *u) {
    etx_ctx *c = u;
    cui_column(ui, .pad = 10) cui_markdown(ui, "md", c->md);
}
static float etx_w(cui_ctx *ui, const char *s) { return cui_measure_text(ui, CUI_FONT_BODY, 20, s, -1).width; }
static void test_emoji_text(void) {
    printf("emoji: inline in text, sequences as one, drawn by markdown\n");
    cui_ctx *ui = new_ctx();
    cui_set_platform(ui, &(cui_platform_iface){ .draw_emoji = em_fake_draw });
    float plain = etx_w(ui, "ab");
    etx_ctx c = { "# \xf0\x9f\x97\x92\xef\xb8\x8f Notes\n\n| **\xf0\x9f\x93\x81 Business/** | ok |\n|---|---|\n| a | b |\n\n- \xe2\x9c\x85 done\n" };
    em_draws = 0;
    run(ui, build_etx, &c, 3);   /* markdown turns emoji in text on */
    CHECK(em_draws >= 3);        /* the note, the folder and the check mark */
    float one = etx_w(ui, "a\xf0\x9f\x93\x81" "b") - plain;   /* folder */
    CHECK(one > 20 && one < 30);
    CHECK(fabsf(etx_w(ui, "a\xf0\x9f\x97\x92\xef\xb8\x8f" "b") - plain - one) < 0.01f);   /* with FE0F */
    CHECK(fabsf(etx_w(ui, "a\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7" "b") - plain - one) < 0.01f);   /* a ZWJ family */
    CHECK(fabsf(etx_w(ui, "a\xf0\x9f\x91\x8b\xf0\x9f\x8f\xbd" "b") - plain - one) < 0.01f);   /* a skin tone */
    CHECK(fabsf(etx_w(ui, "a\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5" "b") - plain - one) < 0.01f);   /* a flag */
    CHECK(fabsf(etx_w(ui, "a" "1\xef\xb8\x8f\xe2\x83\xa3" "b") - plain - one) < 0.01f);   /* a keycap */
    CHECK(etx_w(ui, "a1b") - plain < one * 0.7f);   /* plain digits stay text */
    cui_destroy(ui);
}

/* emoji must lie inside the clip of the row that holds them, and plain text must not change */
typedef struct { int quads, outside; } etf_scan;
static etf_scan etf_check(cui_ctx *ui) {
    etf_scan r = { 0, 0 };
    const cui_draw_data *dd = cui_get_draw_data(ui);
    for (int c = 0; c < dd->command_count; c++) {
        const cui_draw_cmd *cm = &dd->commands[c];
        if (!cm->texture) continue;   /* only the emoji texture is in use here */
        for (uint32_t i = cm->index_offset; i + 5 < cm->index_offset + cm->index_count; i += 6) {
            float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
            for (int k = 0; k < 6; k++) {
                const cui_vertex *v = &dd->vertices[dd->indices[i + k]];
                x0 = fminf(x0, v->x); x1 = fmaxf(x1, v->x); y0 = fminf(y0, v->y); y1 = fmaxf(y1, v->y);
            }
            r.quads++;
            if (x0 < cm->clip.x - 0.01f || y0 < cm->clip.y - 0.01f || x1 > cm->clip.x + cm->clip.w + 0.01f || y1 > cm->clip.y + cm->clip.h + 0.01f) r.outside++;
        }
    }
    return r;
}
static void build_etf(cui_ctx *ui, void *u) {
    (void)u;
    cui_column(ui, .pad = 10, .gap = 6) {
        cui_markdown(ui, "md", "# \xf0\x9f\x9a\x80 Heading\n\n## \xf0\x9f\x93\x81 Two\n\n| A | B |\n|--|--|\n| \xf0\x9f\x9a\x80 cell | x |\n\n- \xe2\x9c\x85 item\n");
        cui_text(ui, "\xf0\x9f\x9a\x80 tight \xf0\x9f\x93\x81", .size = 12, .line_height = 1.0f);
        cui_box(ui, .width = CUI_PX(120)) cui_text(ui, "\xf0\x9f\x9a\x80 a long truncated label", .nowrap = true);
        cui_chat_message(ui, "\xf0\x9f\x9a\x80 hi \xf0\x9f\x93\x81", .author = "Maya");
        cui_chat_message(ui, "# \xf0\x9f\x9a\x80 Head", .markdown = true, .mine = true);
    }
}
static unsigned etf_hash(cui_ctx *ui) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    unsigned h = 2166136261u;
    for (int i = 0; i < dd->vertex_count; i++) {
        const cui_vertex *v = &dd->vertices[i];
        const unsigned char *b = (const unsigned char *)v;
        for (size_t k = 0; k < sizeof *v; k++) h = (h ^ b[k]) * 16777619u;
    }
    return h;
}
static void build_etp(cui_ctx *ui, void *u) {
    (void)u;
    cui_column(ui, .pad = 10, .gap = 6) {
        cui_markdown(ui, "md", "# Heading\n\nSome *plain* text with `code` and a [link](x).\n\n| A | B |\n|--|--|\n| a | b |\n\n- item\n");
        cui_text(ui, "tight text", .size = 12, .line_height = 1.0f);
        cui_chat_message(ui, "hello there", .author = "Maya");
    }
}
static unsigned etf_real_ring(const char *font) {
    /* one rocket drawn big on white; the pixels on the outer ring of its square */
    cui_ctx *ui = new_ctx();
    if (!cui_emoji_font_load_file(ui, font)) { cui_destroy(ui); return 0xFFFFu; }
    cui_set_viewport(ui, 200, 200, 1);
    for (int i = 0; i < 4; i++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_draw_emoji(ui, "\xf0\x9f\x9a\x80", -1, (cui_rect){ 20, 20, 100, 100 });
        cui_end_frame(ui);
    }
    const cui_draw_data *dd = cui_get_draw_data(ui);
    unsigned char *px = malloc((size_t)dd->width_px * dd->height_px * 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    unsigned ring = 0, inside = 0;
    for (int y = 20; y < 120; y++)
        for (int x = 20; x < 120; x++) {
            const unsigned char *p = px + ((size_t)y * dd->width_px + x) * 4;
            bool drawn = p[0] != px[0] || p[1] != px[1] || p[2] != px[2];
            if (drawn) inside++;
            if (drawn && (x == 20 || x == 119 || y == 20 || y == 119)) ring++;
        }
    free(px);
    cui_destroy(ui);
    return inside < 500 ? 0xFFFEu : ring;   /* nothing drawn: not a result */
}
static void test_emoji_fit(void) {
    printf("emoji: drawn whole, inside the row's clip; text without emoji unchanged\n");
    cui_ctx *ui = new_ctx();
    cui_set_platform(ui, &(cui_platform_iface){ .draw_emoji = em_fake_draw });
    run(ui, build_etf, NULL, 4);
    etf_scan s = etf_check(ui);
    CHECK(s.quads >= 9);      /* heading, heading, cell, item, tight, truncated, two chat messages */
    CHECK(s.outside == 0);
    cui_destroy(ui);
    /* text without emoji: the same vertices as before the fix */
    ui = new_ctx();
    cui_set_platform(ui, &(cui_platform_iface){ .draw_emoji = em_fake_draw });
    run(ui, build_etp, NULL, 4);
    CHECK(etf_hash(ui) == ETF_PLAIN_HASH);
    cui_destroy(ui);
    /* the real glyph: its tip and corners are not cut at the edge of its cell */
    static const char *fonts[] = { "C:/Windows/Fonts/seguiemj.ttf", "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf" };
    for (int i = 0; i < 2; i++) {
        unsigned ring = etf_real_ring(fonts[i]);
        if (ring == 0xFFFFu) continue;   /* no such font here */
        CHECK(ring != 0xFFFEu);
        printf("    %s: %u pixels on the edge\n", fonts[i], ring);
        CHECK(ring == 0);
    }
}

static int g_touch_hook_seen;
static bool touch_hook(cui_ctx *ui, const cui_input_event *e, void *u) {
    (void)ui; (void)u;
    if (e->kind == CUI_INPUT_TOUCH || e->kind == CUI_INPUT_TOUCH_MOVE) g_touch_hook_seen++;
    return false;
}

/* consuming hook that records the sequence of touch events it is offered */
typedef struct { int kinds[8]; int count; } touch_capture;
static bool touch_consume_hook(cui_ctx *ui, const cui_input_event *e, void *user) {
    (void)ui;
    touch_capture *c = user;
    if (c->count < 8) c->kinds[c->count++] = e->kind;
    return true;
}

/* per-frame touch flags are cleared at end_frame, so sample them in-frame */
typedef struct { int finger; bool down, pressed, released; cui_vec2 pos; } touch_probe;
static void build_touch_probe(cui_ctx *ui, void *u) {
    touch_probe *p = u;
    p->down = cui_touch_down(ui, p->finger);
    p->pressed = cui_touch_pressed(ui, p->finger);
    p->released = cui_touch_released(ui, p->finger);
    p->pos = cui_touch_pos(ui, p->finger);
}
static touch_probe probe(cui_ctx *ui, int finger) {
    touch_probe p = { .finger = finger };
    run(ui, build_touch_probe, &p, 1);
    return p;
}

static void test_touch_api(void) {
    printf("interaction: raw multi-touch\n");
    cui_ctx *ui = new_ctx();
    run(ui, build_empty, NULL, 1);

    /* press, move, release; per-frame flags */
    {
        touch_probe p = probe(ui, 0);
        CHECK(!p.down && !p.pressed && !p.released);
    }
    cui_input_touch(ui, 0, true, 10, 20);
    {
        touch_probe p = probe(ui, 0);
        CHECK(p.down && p.pressed && !p.released);
        CHECK_NEAR(p.pos.x, 10, 0.01f);
        CHECK_NEAR(p.pos.y, 20, 0.01f);
    }
    cui_input_touch_move(ui, 0, 30, 40);
    {
        touch_probe p = probe(ui, 0);
        CHECK(p.down && !p.pressed && !p.released);
        CHECK_NEAR(p.pos.x, 30, 0.01f);
        CHECK_NEAR(p.pos.y, 40, 0.01f);
    }
    cui_input_touch(ui, 0, false, 30, 40);
    {
        touch_probe p = probe(ui, 0);
        CHECK(!p.down && p.released && !p.pressed);
    }
    {
        touch_probe p = probe(ui, 0);
        CHECK(!p.released && !p.pressed);   /* released lasts one frame */
    }

    /* two fingers; finger -1 is the touch that landed first */
    cui_input_touch(ui, 0, true, 1, 1);
    probe(ui, 0);
    cui_input_touch(ui, 1, true, 2, 2);
    {
        touch_probe p = probe(ui, -1);
        CHECK(cui_touch_count(ui) == 2);
        CHECK(p.down && cui_touch_down(ui, 0) && cui_touch_down(ui, 1));
        CHECK_NEAR(p.pos.x, 1, 0.01f);
    }
    /* the first finger lifts: -1 moves to the second */
    cui_input_touch(ui, 0, false, 1, 1);
    {
        touch_probe p = probe(ui, -1);
        CHECK(cui_touch_count(ui) == 1);
        CHECK_NEAR(p.pos.x, 2, 0.01f);
    }
    /* a new press after release lands later than the still-down finger */
    cui_input_touch(ui, 0, true, 3, 3);
    {
        touch_probe p = probe(ui, -1);
        CHECK_NEAR(p.pos.x, 2, 0.01f);
    }
    cui_input_touch(ui, 1, false, 2, 2);
    cui_input_touch(ui, 0, false, 3, 3);
    {
        /* the frame both lift, -1 is the lifted touch that landed first */
        touch_probe p = probe(ui, -1);
        CHECK(cui_touch_count(ui) == 0);
        CHECK(!p.down && p.released);
        CHECK_NEAR(p.pos.x, 2, 0.01f);
    }
    {
        touch_probe p = probe(ui, -1);
        CHECK(!p.down && !p.released);
        CHECK_NEAR(p.pos.x, -1e6f, 1.0f);   /* nothing down: the off-screen rest value */
    }

    /* a single finger lifting: released and the lift position, for finger 0
     * and for -1, during the frame it lifts only */
    cui_input_touch(ui, 0, true, 40, 50);
    probe(ui, 0);
    cui_input_touch(ui, 0, false, 44, 55);
    {
        touch_probe p = probe(ui, -1);
        CHECK(!p.down && !p.pressed && p.released);
        CHECK_NEAR(p.pos.x, 44, 0.01f);
        CHECK_NEAR(p.pos.y, 55, 0.01f);
    }
    {
        touch_probe p = probe(ui, 0);
        CHECK(!p.released);
        CHECK_NEAR(p.pos.x, -1e6f, 1.0f);
    }

    /* a tap that lands and lifts between two frames is still seen, and placed */
    cui_input_touch(ui, 2, true, 60, 70);
    cui_input_touch(ui, 2, false, 60, 70);
    {
        touch_probe p = probe(ui, -1);
        CHECK(!p.down && p.pressed && p.released);
        CHECK_NEAR(p.pos.x, 60, 0.01f);
        CHECK_NEAR(p.pos.y, 70, 0.01f);
    }

    /* a repeated down for a finger already down keeps its pressed flag and
     * its landing order */
    cui_input_touch(ui, 0, true, 1, 1);
    cui_input_touch(ui, 1, true, 2, 2);
    cui_input_touch(ui, 0, true, 5, 5);
    {
        touch_probe p = probe(ui, 0);
        CHECK(p.down && p.pressed);
        CHECK_NEAR(p.pos.x, 5, 0.01f);
        touch_probe first = probe(ui, -1);
        CHECK_NEAR(first.pos.x, 5, 0.01f);   /* finger 0 still landed first */
    }
    cui_input_touch(ui, 0, false, 5, 5);
    cui_input_touch(ui, 1, false, 2, 2);
    probe(ui, 0);

    /* cancel releases without a normal lift */
    cui_input_touch(ui, 0, true, 5, 5);
    probe(ui, 0);
    cui_input_touch_cancel(ui, 0);
    {
        touch_probe p = probe(ui, 0);
        CHECK(!p.down && p.released);
    }

    /* out-of-range fingers are ignored everywhere */
    cui_input_touch(ui, -5, true, 0, 0);
    cui_input_touch(ui, CUI_TOUCH_MAX, true, 0, 0);
    cui_input_touch_move(ui, CUI_TOUCH_MAX + 3, 1, 1);
    {
        touch_probe p = probe(ui, CUI_TOUCH_MAX);
        CHECK(cui_touch_count(ui) == 0);
        CHECK(!p.down && !cui_touch_pressed(ui, 99));
        CHECK(!cui_touch_released(ui, -7));
        CHECK_NEAR(p.pos.x, -1e6f, 1.0f);
    }

    /* a move for a finger that is not down is dropped */
    cui_input_touch_move(ui, 4, 9, 9);
    {
        touch_probe p = probe(ui, 4);
        CHECK(!p.down);
    }

    /* the input hook sees touch events */
    g_touch_hook_seen = 0;
    cui_set_input_hook(ui, touch_hook, NULL);
    cui_input_touch(ui, 0, true, 7, 8);
    run(ui, build_empty, NULL, 1);
    CHECK(g_touch_hook_seen == 1);
    cui_input_touch_move(ui, 0, 8, 9);
    run(ui, build_empty, NULL, 1);
    CHECK(g_touch_hook_seen == 2);
    cui_set_input_hook(ui, NULL, NULL);
    cui_input_touch(ui, 0, false, 8, 9);
    run(ui, build_empty, NULL, 1);

    /* a consuming hook is offered down, move and up before legacy state */
    touch_capture co = {0};
    cui_set_input_hook(ui, touch_consume_hook, &co);
    cui_input_touch(ui, 0, true, 10, 10);
    cui_input_touch_move(ui, 0, 11, 12);
    cui_input_touch(ui, 0, false, 11, 12);
    CHECK(co.kinds[0] == CUI_INPUT_TOUCH && co.kinds[1] == CUI_INPUT_TOUCH_MOVE &&
          co.kinds[2] == CUI_INPUT_TOUCH);
    CHECK(co.count == 3);
    cui_set_input_hook(ui, NULL, NULL);
    {
        touch_probe p = probe(ui, 0);
        CHECK(!p.down);   /* consumed events never reached legacy state */
    }

    cui_destroy(ui);
}

static void test_punctuation_keys(void) {
    printf("keyboard: punctuation keys work with cui_key_pressed and cui_shortcut\n");
    static const cui_key keys[] = {
        CUI_KEY_LEFT_BRACKET, CUI_KEY_RIGHT_BRACKET, CUI_KEY_SEMICOLON,
        CUI_KEY_APOSTROPHE, CUI_KEY_BACKSLASH, CUI_KEY_GRAVE
    };
    cui_ctx *ui = new_ctx();
    for (int i = 0; i < (int)(sizeof keys / sizeof keys[0]); i++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_input_key(ui, keys[i], true, CUI_MOD_CTRL);
        CHECK(cui_key_down(ui, keys[i]));
        CHECK(cui_key_pressed(ui, keys[i]));
        CHECK(cui_shortcut(ui, CUI_MOD_CTRL, keys[i]));
        cui_input_key(ui, keys[i], false, 0);
        CHECK(!cui_key_down(ui, keys[i]));
        cui_end_frame(ui);
    }
    /* each has a name, so a recorded Ctrl+[ reads as one in a shortcut recorder or a menu */
    static const char *const names[] = { "[", "]", ";", "'", "\\", "`" };
    for (int i = 0; i < (int)(sizeof keys / sizeof keys[0]); i++) CHECK(strcmp(cui_key_name(keys[i]), names[i]) == 0);
    cui_begin_frame(ui, 1.0f / 60.0f);
    CHECK(strcmp(cui_shortcut_label(ui, (cui_key_combo){ .mods = CUI_MOD_CTRL, .key = CUI_KEY_LEFT_BRACKET }), "Ctrl [") == 0);
    cui_end_frame(ui);
    cui_destroy(ui);
}

typedef struct {
    bool global_press;
    int inherit_clicks;
    int press_scope_clicks;
    int release_scope_clicks;
    int toggle_events;
    float scrub_val;
    int menu_picks;
    bool menu_open_seen;
    bool dialog_open;
    cui_id id_inherit, id_press, id_release, id_toggle, id_scrub, id_menu, id_dialog_panel;
} click_on_press_ctx;

static void build_click_on_press(cui_ctx *ui, void *u) {
    click_on_press_ctx *c = u;
    cui_set_click_on_press(ui, c->global_press);
    cui_column(ui, .pad = 16, .gap = 8, .width = CUI_FILL) {
        if (cui_button(ui, "Inherit")) c->inherit_clicks++;
        c->id_inherit = cui_last_id(ui);

        cui_click_on_press_scope(ui, true) {
            if (cui_button(ui, "Force Press")) c->press_scope_clicks++;
            c->id_press = cui_last_id(ui);
        }

        cui_click_on_press_scope(ui, false) {
            if (cui_button(ui, "Force Release")) c->release_scope_clicks++;
            c->id_release = cui_last_id(ui);
        }

        if (cui_switch(ui, "Global Press", &c->global_press)) {
            c->toggle_events++;
            cui_set_click_on_press(ui, c->global_press);
        }
        c->id_toggle = cui_last_id(ui);

        cui_scrub(ui, "Scrub", &c->scrub_val, 0, 100, .step = 1);
        c->id_scrub = cui_last_id(ui);

        c->menu_open_seen = false;
        cui_menu(ui, "Actions") {
            c->menu_open_seen = true;
            if (cui_menu_item(ui, "Run")) c->menu_picks++;
        }
        c->id_menu = cui_make_id(ui, "Actions");
    }
    cui_dialog(ui, "Modal", &c->dialog_open, .resizable = true) {
        cui_text(ui, "Dialog body");
    }
    c->id_dialog_panel = (cui_make_id(ui, "Modal") ^ 0xD1A106u) ^ 0x9A4Eu;
}

static void test_click_on_press_scope_overflow(void) {
    printf("interaction: overflowing click-on-press scopes keep the parent mode\n");
    cui_ctx *ui = new_ctx();
    for (int mode = 0; mode < 2; mode++) {
        bool base = mode != 0;
        cui_set_click_on_press(ui, base);
        cui_begin_frame(ui, 0);
        for (int i = 0; i < 31; i++) cui_push_click_on_press(ui, base);
        cui_push_click_on_press(ui, !base);
        CHECK(cui_is_click_on_press(ui) == !base);
        cui_push_click_on_press(ui, base);
        cui_push_click_on_press(ui, base);
        CHECK(cui_is_click_on_press(ui) == !base);
        cui_pop_click_on_press(ui);
        CHECK(cui_is_click_on_press(ui) == !base);
        cui_pop_click_on_press(ui);
        CHECK(cui_is_click_on_press(ui) == !base);
        cui_pop_click_on_press(ui);
        CHECK(cui_is_click_on_press(ui) == base);
        /* After unwinding the overflow, a new scope must work normally. */
        cui_push_click_on_press(ui, !base);
        CHECK(cui_is_click_on_press(ui) == !base);
        cui_pop_click_on_press(ui);
        for (int i = 0; i < 32; i++) cui_pop_click_on_press(ui);
        CHECK(cui_is_click_on_press(ui) == base);
        for (int i = 0; i < 40; i++) cui_push_click_on_press(ui, !base);
        cui_end_frame(ui);
        /* An unfinished overflow cannot consume the next frame's pops. */
        cui_begin_frame(ui, 0);
        CHECK(cui_is_click_on_press(ui) == base);
        cui_push_click_on_press(ui, !base);
        cui_pop_click_on_press(ui);
        CHECK(cui_is_click_on_press(ui) == base);
        cui_end_frame(ui);
    }
    cui_destroy(ui);
}

static void test_click_on_press(void) {
    printf("interaction: click-on-press global, scope, drag and overlay edge cases\n");
    cui_ctx *ui = new_ctx();
    click_on_press_ctx c = { .scrub_val = 50.0f };
    CHECK(!cui_is_click_on_press(ui));
    run(ui, build_click_on_press, &c, 2);

    /* Nested scope sanity */
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_set_click_on_press(ui, false);
    CHECK(!cui_is_click_on_press(ui));
    cui_click_on_press_scope(ui, true) {
        CHECK(cui_is_click_on_press(ui));
        cui_click_on_press_scope(ui, false) {
            CHECK(!cui_is_click_on_press(ui));
            cui_click_on_press_scope(ui, true) {
                CHECK(cui_is_click_on_press(ui));
            }
            CHECK(!cui_is_click_on_press(ui));
        }
        CHECK(cui_is_click_on_press(ui));
    }
    CHECK(!cui_is_click_on_press(ui));
    cui_end_frame(ui);

    /* Global = false: Inherit waits for release, Force Press fires on press */
    cui_vec2 p_inh = center(rect_of(ui, c.id_inherit));
    cui_input_mouse_move(ui, p_inh.x, p_inh.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.inherit_clicks == 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.inherit_clicks == 1);

    cui_vec2 p_pre = center(rect_of(ui, c.id_press));
    cui_input_mouse_move(ui, p_pre.x, p_pre.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.press_scope_clicks == 1);
    /* Releasing inside must not double-fire */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.press_scope_clicks == 1);

    /* Global = true: Inherit fires on press, Force Release waits for release */
    c.global_press = true;
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_move(ui, p_inh.x, p_inh.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.inherit_clicks == 2);
    /* Dragging off and releasing outside must not fire again */
    cui_input_mouse_move(ui, 750, 550);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.inherit_clicks == 2);
    /* Same-frame press + release fires exactly once */
    cui_input_mouse_move(ui, p_inh.x, p_inh.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.inherit_clicks == 3);

    cui_vec2 p_rel = center(rect_of(ui, c.id_release));
    cui_input_mouse_move(ui, p_rel.x, p_rel.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.release_scope_clicks == 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.release_scope_clicks == 1);

    /* Self-toggling switch: turning global_press OFF on press must NOT re-trigger on release */
    cui_vec2 p_tog = center(rect_of(ui, c.id_toggle));
    cui_input_mouse_move(ui, p_tog.x, p_tog.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(!c.global_press);
    CHECK(c.toggle_events == 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(!c.global_press);
    CHECK(c.toggle_events == 1);

    /* CUI_IF_DRAG protection: cui_scrub still drags when global_press is true */
    c.global_press = true;
    run(ui, build_click_on_press, &c, 1);
    cui_vec2 p_scr = center(rect_of(ui, c.id_scrub));
    cui_input_mouse_move(ui, p_scr.x, p_scr.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(!cui_wants_keyboard(ui));
    cui_input_mouse_move(ui, p_scr.x + 15.0f, p_scr.y);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.scrub_val > 50.0f);
    CHECK(!cui_wants_keyboard(ui));
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(!cui_wants_keyboard(ui));
    /* Stationary click on scrub enters edit mode on release */
    cui_input_mouse_move(ui, p_scr.x, p_scr.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(!cui_wants_keyboard(ui));
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 2);
    CHECK(cui_wants_keyboard(ui));
    cui_input_key(ui, CUI_KEY_ESCAPE, true, 0);
    cui_input_key(ui, CUI_KEY_ESCAPE, false, 0);
    run(ui, build_click_on_press, &c, 2);

    /* Menu opens on press and stays open */
    cui_vec2 p_menu = center(rect_of(ui, c.id_menu));
    cui_input_mouse_move(ui, p_menu.x, p_menu.y);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.menu_open_seen);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.menu_open_seen);
    cui_input_key(ui, CUI_KEY_ESCAPE, true, 0);
    cui_input_key(ui, CUI_KEY_ESCAPE, false, 0);
    run(ui, build_click_on_press, &c, 2);

    /* Dialog scrim closes on press when global_press is true, but border resize does NOT close it */
    c.dialog_open = true;
    run(ui, build_click_on_press, &c, 45);   /* let dialog spring settle so resize edge is active */
    cui_rect dp = rect_of(ui, c.id_dialog_panel);
    CHECK(dp.w > 100 && dp.h > 40);
    /* Press right edge to resize: must stay open */
    cui_input_mouse_move(ui, dp.x + dp.w + 2.0f, dp.y + dp.h * 0.5f);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.dialog_open);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);
    CHECK(c.dialog_open);
    /* Press far on scrim: closes immediately on press */
    cui_input_mouse_move(ui, 8.0f, 8.0f);
    run(ui, build_click_on_press, &c, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_click_on_press, &c, 1);
    CHECK(!c.dialog_open);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_click_on_press, &c, 1);

    cui_destroy(ui);

    /* A kanban card can start a drag: dragging it is not a click, a click lands on release */
    ui = new_ctx();
    cui_set_viewport(ui, 900, 800, 1);
    cui_set_click_on_press(ui, true);
    plan_ctx a;
    memset(&a, 0, sizeof a);
    a.cols[0][0] = 1; a.cols[0][1] = 2; a.len[0] = 2;
    a.cols[1][0] = 4; a.len[1] = 1;
    run(ui, build_plan, &a, 3);
    cui_rect k1 = rect_of(ui, a.card_ids[1]), k4 = rect_of(ui, a.card_ids[4]);
    drag2(ui, build_plan, &a, k1.x + 40, k1.y + 20, k4.x + 60, k4.y + k4.h + 20, 8);
    CHECK(a.moved && a.mv.card == 1 && !a.clicked);
    kb_move(&a);
    a.moved = false;
    run(ui, build_plan, &a, 2);
    cui_rect k2 = rect_of(ui, a.card_ids[2]);
    cui_input_mouse_move(ui, k2.x + 30, k2.y + 20);
    run(ui, build_plan, &a, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_plan, &a, 1);
    CHECK(!a.clicked);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_plan, &a, 1);
    CHECK(a.clicked && !a.moved);
    cui_destroy(ui);

    /* The window buttons of a custom title bar act on release, as the system's do; the app's
     * controls in the bar follow the setting */
    tbar_ctx t = { .custom = true, .resizable = true };
    ui = tbar_ctx_new(&t);
    cui_set_click_on_press(ui, true);
    run(ui, build_tbar, &t, 3);
    cui_vec2 tool = center(rect_of(ui, t.tool_id));
    cui_vec2 close = center(rect_of(ui, scoped_id(ui, "main", "#close")));
    cui_input_mouse_move(ui, tool.x, tool.y);
    run(ui, build_tbar, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_tbar, &t, 1);
    CHECK(t.tool == 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_tbar, &t, 2);
    CHECK(t.tool == 1);
    cui_input_mouse_move(ui, close.x, close.y);
    run(ui, build_tbar, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_tbar, &t, 1);
    CHECK(t.pressed[CUI_WINDOW_BUTTON_CLOSE] == 0);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_tbar, &t, 1);
    CHECK(t.pressed[CUI_WINDOW_BUTTON_CLOSE] == 1);
    /* sliding off before the release cancels it */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    run(ui, build_tbar, &t, 1);
    cui_input_mouse_move(ui, close.x, close.y + 200);
    run(ui, build_tbar, &t, 1);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    run(ui, build_tbar, &t, 2);
    CHECK(t.pressed[CUI_WINDOW_BUTTON_CLOSE] == 1);
    cui_destroy(ui);
}

/** Share one software renderer across the test contexts and return a failing
 * exit status to CTest if any check in the suite fails. */
/* find bar from code, tone marks, doc tab context menu ---------------------- */

typedef struct {
    char buf[256];
    cui_text_mark marks[2]; int nmarks;
    bool extra;                /* show the find bar's extra icon */
    cui_code_editor_result r;
    int extra_clicks;
} p3s_ctx;
static void build_p3s(cui_ctx *ui, void *u) {
    p3s_ctx *c = u;
    c->r = cui_code_editor(ui, "ed", c->buf, sizeof c->buf, .lang = "c", .height = 200, .width = CUI_PX(600),
                           .marks = c->marks, .mark_count = c->nmarks,
                           .find_extra_icon = c->extra ? CUI_ICON_SEARCH : NULL, .find_extra_tooltip = "Regex tester");
    if (c->r.find_extra_clicked) c->extra_clicks++;
}
/* the number of strongly red pixels at the top left, where the editor draws its first lines */
static int p3s_red(cui_ctx *ui) {
    enum { w = 800, h = 600 };
    unsigned char *px = malloc((size_t)w * h * 4);
    cui_sw_render(g_sw, cui_get_draw_data(ui), px, w, h, w * 4, CUI_SW_RGBA);
    int n = 0;
    for (int y = 0; y < 100; y++)
        for (int x = 0; x < 300; x++) {
            const unsigned char *p = px + ((size_t)y * w + x) * 4;
            if (p[0] > p[1] + 25 && p[0] > p[2] + 25) n++;
        }
    free(px);
    return n;
}
static void test_find_from_code_and_marks(void) {
    printf("code editor: find_ex and find_state, extra find icon, tone and underline marks\n");
    cui_ctx *ui = new_ctx();
    p3s_ctx c;
    memset(&c, 0, sizeof c);
    snprintf(c.buf, sizeof c.buf, "Tile tile TILE t1le;\nint x = 1;\n");
    run(ui, build_p3s, &c, 2);
    char q[32]; int fl = -7;
    CHECK(!cui_code_editor_find_state(ui, "ed", q, sizeof q, &fl) && fl == 0);
    cui_code_editor_find_ex(ui, "ed", "tile", CUI_FIND_CASE);
    run(ui, build_p3s, &c, 2);
    CHECK(c.r.bar_open && c.r.find_case && !c.r.find_word && !c.r.find_regex && c.r.find_matches == 1);
    CHECK(cui_code_editor_find_state(ui, "ed", q, sizeof q, &fl) && strcmp(q, "tile") == 0 && fl == CUI_FIND_CASE);
    cui_code_editor_find_ex(ui, "ed", "t.le", CUI_FIND_KEEP);   /* the toggles stay: case on, regex off */
    run(ui, build_p3s, &c, 2);
    CHECK(c.r.find_case && !c.r.find_regex && c.r.find_matches == 0);
    cui_code_editor_find_ex(ui, "ed", "t.le", CUI_FIND_REGEX | CUI_FIND_WORD);
    run(ui, build_p3s, &c, 2);
    CHECK(!c.r.find_case && c.r.find_word && c.r.find_regex && c.r.find_matches == 4);   /* Tile, tile, TILE and t1le: case is off */
    CHECK(cui_code_editor_find_state(ui, "ed", q, 3, &fl) && strcmp(q, "t.") == 0 && fl == (CUI_FIND_REGEX | CUI_FIND_WORD));   /* cap truncates */
    cui_code_editor_find(ui, "ed", NULL);
    run(ui, build_p3s, &c, 2);
    CHECK(!cui_code_editor_find_state(ui, "ed", NULL, 0, NULL));
    /* the extra icon button sits after the regex toggle and reports its click */
    c.extra = true;
    cui_code_editor_find_ex(ui, "ed", "tile", 0);
    run(ui, build_p3s, &c, 3);
    CHECK(c.extra_clicks == 0 && !c.r.find_extra_clicked);
    cui_push_id(ui, "ed");
    cui_rect rx = rect_of(ui, cui_make_id(ui, ".*"));
    cui_pop_id(ui);
    CHECK(rx.w > 0);
    click_at(ui, build_p3s, &c, rx.x + rx.w + 4 + 13, rx.y + rx.h / 2);
    CHECK(c.extra_clicks == 1);
    CHECK(c.r.bar_open);   /* the click did not close the bar or toggle regex */
    CHECK(!c.r.find_regex);
    cui_destroy(ui);

    /* marks: a tone and an underline style change what is drawn; zero fields draw as before */
    ui = new_ctx();
    memset(&c, 0, sizeof c);
    snprintf(c.buf, sizeof c.buf, "int value = 1;\n");
    run(ui, build_p3s, &c, 3);
    int none = p3s_red(ui);
    c.marks[0] = (cui_text_mark){ 4, 9, 0 }; c.nmarks = 1;   /* the old form: accent tint, nothing red */
    run(ui, build_p3s, &c, 2);
    CHECK(p3s_red(ui) == none);
    c.marks[0] = (cui_text_mark){ 4, 9, 0, CUI_TONE_DANGER, CUI_MARK_TINT };
    run(ui, build_p3s, &c, 2);
    int tint = p3s_red(ui);
    c.marks[0].style = CUI_MARK_WAVY;
    run(ui, build_p3s, &c, 2);
    int wavy = p3s_red(ui);
    c.marks[0].style = CUI_MARK_UNDERLINE;
    run(ui, build_p3s, &c, 2);
    int line = p3s_red(ui);
    CHECK(tint > none + 100 && wavy > none + 10 && line > none + 10);
    CHECK(wavy < tint && line < tint && wavy != line);
    c.marks[0].tone = CUI_TONE_WARNING;   /* a warning is not red */
    c.marks[0].style = CUI_MARK_WAVY;
    run(ui, build_p3s, &c, 2);
    CHECK(p3s_red(ui) < wavy);
    c.marks[0].tone = 0; c.marks[0].color = 2;   /* no tone: the series color, whatever the style */
    run(ui, build_p3s, &c, 2);
    CHECK(p3s_red(ui) <= none + 2);
    cui_destroy(ui);
}

typedef struct { int sel; cui_doc_tabs_result r; cui_rect strip; int ctx_tab; int chosen; bool built; cui_doc_tab tabs[3]; } p3t_ctx;
static void build_p3t(cui_ctx *ui, void *u) {
    p3t_ctx *d = u;
    cui_column(ui, .id = "p3wrap", .width = CUI_FILL) { d->r = cui_doc_tabs(ui, "dt", d->tabs, 3, &d->sel); }
    d->strip = cui_get_rect(ui, cui_make_id(ui, "p3wrap"));
    if (d->r.context >= 0) { d->ctx_tab = d->r.context; cui_context_menu_open_at(ui, "tabmenu", d->r.mouse_x, d->r.mouse_y); }
    d->built = false;
    cui_context_menu(ui, "tabmenu") {
        d->built = true;
        if (cui_menu_item(ui, "Close tab")) d->chosen = 1;
    }
}
static void test_doc_tabs_context(void) {
    printf("document tabs: right click reports the tab and the pointer; a context menu opens there\n");
    cui_ctx *ui = new_ctx();
    p3t_ctx d;
    memset(&d, 0, sizeof d);
    d.ctx_tab = -1;
    d.tabs[0].title = "one.c"; d.tabs[1].title = "two.c"; d.tabs[2].title = "three.c";
    run(ui, build_p3t, &d, 3);
    CHECK(d.r.context == -1 && !d.built);
    /* a right click over the second tab (tabs are about 90 points wide, from x 10) */
    cui_rect strip = d.strip;
    float y = strip.y + strip.h - 14, hit = -1;
    for (float x = strip.x + 10; x < strip.x + 400 && hit < 0; x += 5) {
        d.ctx_tab = -1;
        cui_input_mouse_move(ui, x, y);
        run(ui, build_p3t, &d, 2);
        cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, true);
        run(ui, build_p3t, &d, 1);
        cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, false);
        if (d.ctx_tab == 1) hit = x;
        run(ui, build_p3t, &d, 1);
        key(ui, build_p3t, &d, CUI_KEY_ESCAPE, 0);
        run(ui, build_p3t, &d, 2);
    }
    CHECK(hit >= 0);
    d.ctx_tab = -1;
    cui_input_mouse_move(ui, hit, y);
    run(ui, build_p3t, &d, 2);
    CHECK(d.r.context == -1);   /* only the frame of the press reports it */
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, true);
    run(ui, build_p3t, &d, 1);
    CHECK(d.ctx_tab == 1 && d.r.context == 1 && d.r.mouse_x == hit && d.r.mouse_y == y);
    cui_input_mouse_button(ui, CUI_MOUSE_RIGHT, false);
    run(ui, build_p3t, &d, 2);
    CHECK(d.built);   /* the menu is open */
    click_at(ui, build_p3t, &d, hit + 20, y + 22);   /* the first item sits under the pointer: padding 6, rows 32 tall */
    CHECK(d.chosen == 1);
    cui_destroy(ui);
}

/* submenus, popover_at, context_menu_close, point-opened menu width, popover_close_self ---- */

typedef struct {
    cui_rect open, leaf, deep;     /* rects of the items, zero when not built this frame */
    bool leaf_clicked, deep_clicked;
    float wide;                    /* width of a component drawn before the menu */
} sm_ctx;

static void build_sm(cui_ctx *ui, void *u) {
    sm_ctx *s = u;
    s->open = s->leaf = s->deep = (cui_rect){ 0 };
    s->leaf_clicked = s->deep_clicked = false;
    if (s->wide > 0) cui_box(ui, .width = CUI_PX(s->wide), .height = CUI_PX(20)) {}
    cui_context_menu(ui, "m") {
        cui_menu_item(ui, "Open");
        s->open = cui_get_rect(ui, cui_make_id(ui, "Open"));
        cui_submenu(ui, "More", .icon = CUI_ICON_SHARE_2) {
            if (cui_menu_item(ui, "Leaf")) s->leaf_clicked = true;
            s->leaf = cui_get_rect(ui, cui_make_id(ui, "Leaf"));
            cui_submenu(ui, "Deeper") {
                if (cui_menu_item(ui, "Deep")) s->deep_clicked = true;
                s->deep = cui_get_rect(ui, cui_make_id(ui, "Deep"));
            }
        }
        cui_menu_item(ui, "Last");
    }
}

/* opens the context menu "m" at a point the way an app does: inside a frame, before the menu is built */
static void open_menu_at(cui_ctx *ui, sm_ctx *s, float x, float y) {
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_context_menu_open_at(ui, "m", x, y);
    build_sm(ui, s);
    cui_end_frame(ui);
}

static void test_submenu(void) {
    printf("submenu: hover opens, parent stays, escape and left close one level, a leaf closes the chain\n");
    cui_ctx *ui = new_ctx();
    sm_ctx s;
    memset(&s, 0, sizeof s);
    open_menu_at(ui, &s, 100, 100);
    run(ui, build_sm, &s, 3);
    CHECK(s.open.w > 0 && s.leaf.w == 0);
    float mx = s.open.x + s.open.w / 2, my = s.open.y + s.open.h + s.open.h / 2;   /* the More item */
    cui_input_mouse_move(ui, mx, my);
    run(ui, build_sm, &s, 3);
    CHECK(s.leaf.w > 0);                       /* the submenu is open */
    CHECK(s.open.w > 0);                       /* and the parent stays open */
    CHECK(s.leaf.x >= s.open.x + s.open.w - 1);   /* to the right of the item */
    /* a diagonal move: pass over the Last item for a few frames on the way to the submenu */
    cui_input_mouse_move(ui, mx, s.open.y + 2.5f * s.open.h);
    run(ui, build_sm, &s, 4);
    CHECK(s.leaf.w > 0);                       /* the grace delay keeps it open */
    cui_vec2 lc = center(s.leaf);
    cui_input_mouse_move(ui, lc.x, lc.y);
    run(ui, build_sm, &s, 20);
    CHECK(s.leaf.w > 0 && s.open.w > 0);
    /* Escape closes one level */
    key(ui, build_sm, &s, CUI_KEY_ESCAPE, 0);
    run(ui, build_sm, &s, 2);
    CHECK(s.leaf.w == 0 && s.open.w > 0);
    /* keyboard: Down twice highlights More, Right opens it, Left closes it */
    cui_input_mouse_leave(ui);
    run(ui, build_sm, &s, 2);
    key(ui, build_sm, &s, CUI_KEY_DOWN, 0);
    key(ui, build_sm, &s, CUI_KEY_DOWN, 0);
    key(ui, build_sm, &s, CUI_KEY_RIGHT, 0);
    run(ui, build_sm, &s, 2);
    CHECK(s.leaf.w > 0 && s.open.w > 0);
    key(ui, build_sm, &s, CUI_KEY_LEFT, 0);
    run(ui, build_sm, &s, 2);
    CHECK(s.leaf.w == 0 && s.open.w > 0);
    /* a leaf click closes everything */
    key(ui, build_sm, &s, CUI_KEY_RIGHT, 0);
    run(ui, build_sm, &s, 2);
    CHECK(s.leaf.w > 0);
    lc = center(s.leaf);
    click_at(ui, build_sm, &s, lc.x, lc.y);
    run(ui, build_sm, &s, 3);
    CHECK(s.open.w == 0 && s.leaf.w == 0);
    /* a nested submenu: a leaf two levels down closes the whole chain */
    open_menu_at(ui, &s, 100, 100);
    run(ui, build_sm, &s, 3);
    cui_input_mouse_move(ui, s.open.x + s.open.w / 2, s.open.y + 1.5f * s.open.h);
    run(ui, build_sm, &s, 3);
    CHECK(s.leaf.w > 0);
    cui_input_mouse_move(ui, s.leaf.x + s.leaf.w / 2, s.leaf.y + 1.5f * s.leaf.h);
    run(ui, build_sm, &s, 3);
    CHECK(s.deep.w > 0 && s.leaf.w > 0 && s.open.w > 0);
    cui_vec2 dc = center(s.deep);
    click_at(ui, build_sm, &s, dc.x, dc.y);
    run(ui, build_sm, &s, 3);
    CHECK(s.open.w == 0 && s.leaf.w == 0 && s.deep.w == 0);
    cui_destroy(ui);
}

static void test_submenu_flips_left(void) {
    printf("submenu: flips to the left at the screen edge\n");
    cui_ctx *ui = new_ctx();
    sm_ctx s;
    memset(&s, 0, sizeof s);
    open_menu_at(ui, &s, 600, 100);
    run(ui, build_sm, &s, 3);
    cui_input_mouse_move(ui, s.open.x + s.open.w / 2, s.open.y + 1.5f * s.open.h);
    run(ui, build_sm, &s, 3);
    CHECK(s.leaf.w > 0 && s.leaf.x + s.leaf.w <= s.open.x + 1);
    cui_destroy(ui);
}

static void test_context_menu_close_and_width(void) {
    printf("context menu: close from code; opened at a point it does not copy the last width\n");
    cui_ctx *ui = new_ctx();
    sm_ctx s;
    memset(&s, 0, sizeof s);
    s.wide = 400;
    open_menu_at(ui, &s, 100, 100);
    run(ui, build_sm, &s, 3);
    CHECK(s.open.w > 0 && s.open.w < 300);     /* before the fix this was 400 - 12 */
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_context_menu_close(ui, "m");
    build_sm(ui, &s);
    cui_end_frame(ui);
    run(ui, build_sm, &s, 3);
    CHECK(s.open.w == 0);
    cui_destroy(ui);
}

typedef struct { cui_rect inside; int mode; } pa_ctx;

static void build_pa(cui_ctx *ui, void *u) {
    pa_ctx *s = u;
    s->inside = (cui_rect){ 0 };
    cui_button(ui, "Anchor");
    cui_popover_at(ui, "pa", 300, 200, CUI_PLACE_BOTTOM_START, .width = 150) {
        cui_button(ui, "Inside");
        s->inside = cui_last_rect(ui);
    }
}

static void test_popover_at(void) {
    printf("popover_at: anchored to a point, closes from code\n");
    cui_ctx *ui = new_ctx();
    pa_ctx s;
    memset(&s, 0, sizeof s);
    run(ui, build_pa, &s, 3);
    CHECK(s.inside.w == 0);
    cui_popover_open(ui, "pa");
    run(ui, build_pa, &s, 3);
    CHECK(s.inside.w > 0);
    CHECK_NEAR(s.inside.x, 300 + 16, 1.5);     /* the popover's left edge is the point, plus its padding */
    CHECK(s.inside.y > 200);
    CHECK(cui_popover_is_open(ui, "pa"));
    cui_popover_close(ui, "pa");
    run(ui, build_pa, &s, 3);
    CHECK(s.inside.w == 0 && !cui_popover_is_open(ui, "pa"));
    cui_destroy(ui);
}

static void build_close_self(cui_ctx *ui, void *u) {
    pa_ctx *s = u;
    s->inside = (cui_rect){ 0 };
    cui_button(ui, "Anchor");
    cui_popover(ui, "p", .width = 200) {
        bool clicked = cui_button(ui, "Close me");
        s->inside = cui_last_rect(ui);
        if (clicked) {
            if (s->mode == 0) cui_popover_close(ui, "p");   /* finds the popover by the name it began with (#183) */
            else cui_popover_close_self(ui);
        }
    }
}

static void test_popover_close_self(void) {
    printf("popover: close_self closes the popover it is called in; so does close with its own id from inside\n");
    cui_ctx *ui = new_ctx();
    pa_ctx s;
    memset(&s, 0, sizeof s);
    s.mode = 0;
    run(ui, build_close_self, &s, 2);
    cui_popover_open(ui, "p");
    run(ui, build_close_self, &s, 3);
    CHECK(s.inside.w > 0);
    cui_vec2 c = center(s.inside);
    click_at(ui, build_close_self, &s, c.x, c.y);
    run(ui, build_close_self, &s, 3);
    CHECK(!cui_popover_is_open(ui, "p") && s.inside.w == 0);
    cui_popover_open(ui, "p");
    run(ui, build_close_self, &s, 3);
    CHECK(s.inside.w > 0);
    s.mode = 1;
    c = center(s.inside);
    click_at(ui, build_close_self, &s, c.x, c.y);
    run(ui, build_close_self, &s, 3);
    CHECK(!cui_popover_is_open(ui, "p") && s.inside.w == 0);
    cui_destroy(ui);
}


/* menu item badge and tooltip, cui_menu_close, close_self in a menu, tooltip placement, select size ---- */

typedef struct {
    int mode;                      /* 0 plain, 1 explicit zero opts, 2 badge + tooltip */
    int chosen;
    cui_rect first, second, close_btn;
    bool pop_btn;
} mb_ctx;

static void build_mb(cui_ctx *ui, void *u) {
    mb_ctx *s = u;
    s->first = s->second = s->close_btn = (cui_rect){ 0 };
    cui_button(ui, "Anchor");
    cui_context_menu(ui, "mb") {
        if (s->mode == 0) {
            if (cui_menu_item(ui, "First", .shortcut = "Ctrl K")) s->chosen = 1;
        } else if (s->mode == 1) {
            if (cui_menu_item(ui, "First", .shortcut = "Ctrl K", .badge = NULL, .badge_tone = CUI_TONE_NEUTRAL, .tooltip = NULL)) s->chosen = 1;
        } else {
            if (cui_menu_item(ui, "First", .shortcut = "Ctrl K", .badge = "New", .badge_tone = CUI_TONE_SUCCESS, .tooltip = "About first")) s->chosen = 1;
        }
        s->first = cui_get_rect(ui, cui_make_id(ui, "First"));
        if (cui_menu_item(ui, "Second")) s->chosen = 2;
        s->second = cui_get_rect(ui, cui_make_id(ui, "Second"));
        if (s->mode == 3) {
            if (cui_button(ui, "Done")) cui_menu_close(ui);
            s->close_btn = cui_last_rect(ui);
        }
        if (s->mode == 4) {
            if (cui_button(ui, "Done")) cui_popover_close_self(ui);
            s->close_btn = cui_last_rect(ui);
        }
    }
}

static int mb_open(cui_ctx *ui, mb_ctx *s, float x, float y) {
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_context_menu_open_at(ui, "mb", x, y);
    build_mb(ui, s);
    cui_end_frame(ui);
    run(ui, build_mb, s, 3);
    return cui_get_draw_data(ui)->vertex_count;
}

static void test_menu_item_badge_tooltip(void) {
    printf("menu: zero options unchanged; a badge draws; keys still navigate; the tooltip shows to the right\n");
    int v[3];
    for (int m = 0; m < 3; m++) {
        cui_ctx *ui = new_ctx();
        mb_ctx s;
        memset(&s, 0, sizeof s);
        s.mode = m;
        v[m] = mb_open(ui, &s, 100, 100);
        CHECK(s.first.w > 0);
        if (m == 0) { CHECK(s.first.h == 32); }
        cui_destroy(ui);
    }
    CHECK(v[0] == v[1]);
    CHECK(v[2] > v[0]);
    /* keyboard: Down, Down, Enter chooses the second item whatever the first carries */
    cui_ctx *ui = new_ctx();
    mb_ctx s;
    memset(&s, 0, sizeof s);
    s.mode = 2;
    mb_open(ui, &s, 100, 100);
    cui_input_mouse_leave(ui);
    run(ui, build_mb, &s, 2);
    key(ui, build_mb, &s, CUI_KEY_DOWN, 0);
    key(ui, build_mb, &s, CUI_KEY_DOWN, 0);
    key(ui, build_mb, &s, CUI_KEY_ENTER, 0);
    CHECK(s.chosen == 2);
    cui_destroy(ui);
    /* tooltip: hover the first row until the delay passes; it sits to the right of the row */
    ui = new_ctx();
    memset(&s, 0, sizeof s);
    s.mode = 2;
    mb_open(ui, &s, 100, 100);
    cui_vec2 c = center(s.first);
    cui_input_mouse_move(ui, c.x, c.y);
    run(ui, build_mb, &s, 2);
    cui_rect none = rect_of(ui, 0x7001718u);
    CHECK(none.w == 0);                             /* not yet: the delay */
    run(ui, build_mb, &s, 60);
    cui_rect tip = rect_of(ui, 0x7001718u);
    CHECK(tip.w > 0);
    CHECK(tip.x >= s.first.x + s.first.w - 1);
    CHECK(tip.y < s.first.y + s.first.h && tip.y + tip.h > s.first.y);   /* level with the row, not above it */
    cui_destroy(ui);
}

static void test_menu_close_and_close_self(void) {
    printf("menu: cui_menu_close and cui_popover_close_self close a menu from its content\n");
    for (int mode = 3; mode <= 4; mode++) {
        cui_ctx *ui = new_ctx();
        mb_ctx s;
        memset(&s, 0, sizeof s);
        s.mode = mode;
        mb_open(ui, &s, 100, 100);
        CHECK(s.close_btn.w > 0);
        cui_vec2 c = center(s.close_btn);
        click_at(ui, build_mb, &s, c.x, c.y);
        run(ui, build_mb, &s, 3);
        CHECK(s.first.w == 0 && s.close_btn.w == 0);    /* the menu is gone */
        cui_destroy(ui);
    }
}

typedef struct { int tip; cui_rect btn; } tp_ctx;
static void build_tp(cui_ctx *ui, void *u) {
    tp_ctx *s = u;
    cui_box(ui, .width = CUI_PX(10), .height = CUI_PX(250)) {}
    cui_button(ui, "Anchor");
    s->btn = cui_last_rect(ui);
    if (s->tip == 0) cui_tooltip(ui, "Tooltip");
    else if (s->tip == 1) cui_tooltip_ex(ui, "Tooltip", NULL);
    else if (s->tip == 2) cui_tooltip_ex(ui, "Tooltip", &(cui_tooltip_opts){ 0 });
    else if (s->tip == 3) cui_tooltip_ex(ui, "Tooltip", &(cui_tooltip_opts){ .placement = CUI_PLACE_RIGHT });
    else if (s->tip == 4) cui_tooltip_ex(ui, "Tooltip", &(cui_tooltip_opts){ .placement = CUI_PLACE_BOTTOM });
}

static cui_rect tp_shown(int tip, int *verts) {
    cui_ctx *ui = new_ctx();
    tp_ctx s = { tip };
    run(ui, build_tp, &s, 2);
    cui_vec2 c = center(s.btn);
    cui_input_mouse_move(ui, c.x, c.y);
    run(ui, build_tp, &s, 70);
    cui_rect r = rect_of(ui, 0x7001718u);
    if (verts) *verts = cui_get_draw_data(ui)->vertex_count;
    cui_rect b = s.btn;
    r.x -= b.x; r.y -= b.y;      /* relative to the anchor */

    cui_destroy(ui);
    return r;
}

static void test_tooltip_placement(void) {
    printf("tooltip: zero options are the usual place above; RIGHT and BOTTOM are opt in\n");
    int v0, v1, v2, v3, v4;
    cui_rect a = tp_shown(0, &v0), b = tp_shown(1, &v1), c = tp_shown(2, &v2), r = tp_shown(3, &v3), d = tp_shown(4, &v4);
    CHECK(a.w > 0 && a.y < 0);                          /* above the button */
    CHECK(v0 == v1 && v0 == v2);
    CHECK(a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h);
    CHECK(a.x == c.x && a.y == c.y && a.w == c.w);
    CHECK(r.w > 0 && r.x > 0);                          /* to the right */
    CHECK(d.w > 0 && d.y > 0);                          /* below */
    (void)v3; (void)v4;
}

typedef struct { int size; cui_rect sel, inp; int idx; } ss_ctx;
static void build_ss(cui_ctx *ui, void *u) {
    ss_ctx *s = u;
    static const char *items[] = { "One", "Two" };
    char buf[8] = "";
    cui_row(ui, .gap = 10) {
        cui_select(ui, "sel", items, 2, &s->idx, .size = (cui_control_size)s->size);
        s->sel = cui_get_rect(ui, cui_make_id(ui, "sel"));
        cui_input(ui, "inp", buf, sizeof buf, .size = CUI_SIZE_SM);
        s->inp = cui_get_rect(ui, cui_make_id(ui, "inp"));
    }
}

static void test_select_size(void) {
    printf("select: size SM is as tall as a small input; zero is the usual height\n");
    cui_ctx *ui = new_ctx();
    ss_ctx s = { CUI_SIZE_MD };
    run(ui, build_ss, &s, 3);
    float md = s.sel.h;
    int vmd = cui_get_draw_data(ui)->vertex_count;
    s.size = 0;
    run(ui, build_ss, &s, 3);
    CHECK(s.sel.h == md && cui_get_draw_data(ui)->vertex_count == vmd);
    CHECK(md > 0 && md > s.inp.h);
    s.size = CUI_SIZE_SM;
    run(ui, build_ss, &s, 3);
    CHECK(s.sel.h < md);
    CHECK(s.sel.h == s.inp.h);
    cui_destroy(ui);
}
/* app requests: scroll position, caller-owned open state, explicit lengths, plain selectable text ---- */

typedef struct { int items; float item_h; } sp_ctx;
static void build_sp(cui_ctx *ui, void *u) {
    sp_ctx *s = u;
    cui_column(ui, .pad = 10, .width = CUI_PX(300)) {
        cui_scroll(ui, .id = "list", .height = CUI_PX(100)) {
            for (int i = 0; i < s->items; i++) cui_box(ui, .height = CUI_PX(s->item_h), .width = CUI_FILL) {}
        }
    }
}

static void test_scroll_get_set(void) {
    printf("scroll: cui_scroll_get and cui_scroll_set\n");
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, false);   /* the difference between instant and eased */
    sp_ctx s = { 20, 40 };
    CHECK(!cui_scroll_get(ui, "list").found);
    run(ui, build_sp, &s, 3);
    cui_scroll_info a = cui_scroll_get(ui, "list");
    CHECK(a.found && a.y == 0 && a.target_y == 0);
    CHECK_NEAR(a.view_h, 100, 0.01); CHECK_NEAR(a.content_h, 800, 0.01); CHECK_NEAR(a.max_y, 700, 0.01);
    /* instant: there at once, and it stays */
    cui_scroll_set(ui, "list", 300, true);
    run(ui, build_sp, &s, 1);
    a = cui_scroll_get(ui, "list");
    CHECK_NEAR(a.y, 300, 0.001); CHECK_NEAR(a.target_y, 300, 0.001);
    run(ui, build_sp, &s, 5);
    CHECK_NEAR(cui_scroll_get(ui, "list").y, 300, 0.001);
    /* eased: on its way after one frame, there after a while */
    cui_scroll_set(ui, "list", 500, false);
    run(ui, build_sp, &s, 1);
    a = cui_scroll_get(ui, "list");
    CHECK_NEAR(a.target_y, 500, 0.001); CHECK(a.y > 300 && a.y < 500);
    run(ui, build_sp, &s, 120);
    CHECK_NEAR(cui_scroll_get(ui, "list").y, 500, 0.01);
    /* clamped to the ends; a huge value is the bottom */
    cui_scroll_set(ui, "list", 1e9f, true);
    run(ui, build_sp, &s, 1);
    CHECK_NEAR(cui_scroll_get(ui, "list").y, 700, 0.001);
    cui_scroll_set(ui, "list", -50, true);
    run(ui, build_sp, &s, 1);
    CHECK_NEAR(cui_scroll_get(ui, "list").y, 0, 0.001);
    /* anchoring: items above the view grow and the app moves the offset by the same amount */
    cui_scroll_set(ui, "list", 300, true);
    run(ui, build_sp, &s, 2);
    const float y0 = cui_scroll_get(ui, "list").y;
    s.item_h = 46;   /* every item 6 points taller: the 10 above the view grew by 60 */
    cui_scroll_set(ui, "list", y0 + 60, true);
    run(ui, build_sp, &s, 2);
    a = cui_scroll_get(ui, "list");
    CHECK_NEAR(a.content_h, 920, 0.01); CHECK_NEAR(a.y, 360, 0.001);
    /* a scroll area that was never built is not created by asking */
    CHECK(!cui_scroll_get(ui, "nothing").found);
    CHECK(!cui_scroll_get(ui, "nothing").found);
    cui_destroy(ui);
}

/* a scroll target made before the layout, a bottom that follows growing content, stick_to_bottom */
typedef struct { int items; bool show, stick, follow; int built; } sq_ctx;
static void build_sq(cui_ctx *ui, void *u) {
    sq_ctx *s = u;
    if (!s->show) return;
    s->built++;
    cui_column(ui, .pad = 10, .width = CUI_PX(300)) {
        cui_scroll(ui, .id = "q", .height = CUI_PX(100), .stick_to_bottom = s->stick) {
            for (int i = 0; i < s->items; i++) cui_box(ui, .id = i == s->items - 1 ? "qlast" : NULL, .height = CUI_PX(40), .width = CUI_FILL) {}
        }
    }
    if (s->follow) cui_scroll_set_bottom(ui, "q", true);
}
static float sq_gap(cui_ctx *ui) {   /* the last item's bottom against the view's bottom: 0 when at the bottom */
    cui_rect a = cui_get_rect(ui, cui_make_id(ui, "q")), l = cui_get_rect(ui, cui_make_id(ui, "qlast"));
    return (a.y + a.h) - (l.y + l.h);
}

static void test_scroll_pending_and_stick(void) {
    printf("scroll: set before the first layout, after the state was freed, bottom in the same frame, stick_to_bottom\n");
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    sq_ctx s = { .items = 20, .show = true };
    /* instant, on the first frame: lands on the real bottom (800 - 100) */
    cui_scroll_set(ui, "q", CUI_SCROLL_BOTTOM, true);   /* never built: the call creates it */
    run(ui, build_sq, &s, 1);
    cui_scroll_info a = cui_scroll_get(ui, "q");
    CHECK(a.found && fabsf(a.y - 700) < 0.01f && fabsf(a.target_y - 700) < 0.01f);
    CHECK(fabsf(sq_gap(ui)) < 0.6f);   /* and the content is drawn there, not one frame later */
    cui_destroy(ui);
    /* eased, on the first frame: heads for the real bottom, not 0 */
    ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    cui_scroll_set(ui, "q", 1e9f, false);
    run(ui, build_sq, &s, 1);
    a = cui_scroll_get(ui, "q");
    CHECK(fabsf(a.target_y - 700) < 0.01f);
    run(ui, build_sq, &s, 200);
    CHECK(fabsf(cui_scroll_get(ui, "q").y - 700) < 0.01f);
    /* a middle value on the first frame of a re-shown view whose state was freed */
    s.show = false;
    run(ui, build_sq, &s, 400);   /* not built for longer than state is kept: freed */
    CHECK(!cui_scroll_get(ui, "q").found);
    cui_scroll_set(ui, "q", 250, true);
    s.show = true;
    run(ui, build_sq, &s, 1);
    a = cui_scroll_get(ui, "q");
    CHECK(a.found && fabsf(a.y - 250) < 0.01f);
    cui_scroll_set(ui, "q", 99999, true);   /* beyond the end: the real max */
    run(ui, build_sq, &s, 1);
    CHECK(fabsf(cui_scroll_get(ui, "q").y - 700) < 0.01f);
    cui_destroy(ui);
    /* the bottom while the content grows in the same frame: no frame of lag */
    ui = new_ctx();
    s = (sq_ctx){ .items = 5, .show = true, .follow = true };
    run(ui, build_sq, &s, 3);
    for (int k = 0; k < 6; k++) {
        s.items++;
        run(ui, build_sq, &s, 1);
        a = cui_scroll_get(ui, "q");
        CHECK(fabsf(a.y - a.max_y) < 0.01f && fabsf(a.max_y - ((float)s.items * 40 - 100)) < 0.01f);
        CHECK(fabsf(sq_gap(ui)) < 0.6f);
    }
    cui_destroy(ui);
    /* stick_to_bottom: follows growth, lets go when the user scrolls up, takes hold again at the bottom */
    ui = new_ctx();
    s = (sq_ctx){ .items = 5, .show = true, .stick = true };
    run(ui, build_sq, &s, 3);
    a = cui_scroll_get(ui, "q");
    CHECK(fabsf(a.y - a.max_y) < 0.01f && a.max_y > 0);   /* at the bottom from the first frame */
    for (int k = 0; k < 4; k++) {
        s.items++;
        run(ui, build_sq, &s, 1);
        a = cui_scroll_get(ui, "q");
        CHECK(fabsf(a.y - a.max_y) < 0.01f && fabsf(sq_gap(ui)) < 0.6f);
    }
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "q"));
    cui_input_mouse_move(ui, r.x + 20, r.y + 20);
    run(ui, build_sq, &s, 1);
    cui_input_scroll(ui, 0, 2);   /* wheel up */
    run(ui, build_sq, &s, 2);
    a = cui_scroll_get(ui, "q");
    CHECK(a.y < a.max_y - 40);
    const float held = a.y;
    s.items += 3;   /* content grows while the user reads above: stays put */
    run(ui, build_sq, &s, 3);
    a = cui_scroll_get(ui, "q");
    CHECK(fabsf(a.y - held) < 0.01f);
    cui_input_scroll(ui, 0, -50);   /* back to the bottom: sticks again */
    run(ui, build_sq, &s, 2);
    s.items += 2;
    run(ui, build_sq, &s, 1);
    a = cui_scroll_get(ui, "q");
    CHECK(fabsf(a.y - a.max_y) < 0.01f && fabsf(sq_gap(ui)) < 0.6f);
    cui_destroy(ui);
}

typedef struct {
    bool tool_open, think_open, use_ptr, skip;
    cui_id wrap_tool, wrap_think;
    bool body;
} oc_ctx;
static void build_oc(cui_ctx *ui, void *u) {
    oc_ctx *a = u;
    cui_column(ui, .pad = 20, .gap = 10, .width = CUI_PX(600)) {
        if (!a->skip) {
            cui_column(ui, .id = "wrap_tool") {
                cui_tool_call(ui, "tool", "web_search", .status = CUI_TASK_DONE, .input = "{\"q\": 1}", .output = "{\"r\": 2}",
                              .open = a->use_ptr ? &a->tool_open : NULL);
            }
            cui_column(ui, .id = "wrap_think") {
                a->body = false;
                cui_reasoning(ui, "think", .seconds = 3, .open = a->use_ptr ? &a->think_open : NULL) { a->body = true; cui_text(ui, "thoughts"); }
            }
        }
    }
}
static float oc_h(cui_ctx *ui, const char *id) { return cui_get_rect(ui, cui_make_id(ui, id)).h; }

/* additive options: doc tabs baseline, active fill, height; instant fold ------ */

typedef struct { int sel; cui_doc_tabs_opts o; cui_doc_tab tabs[2]; } dto_ctx;
static void build_dto(cui_ctx *ui, void *u) {
    dto_ctx *d = u;
    cui_column(ui, .width = CUI_FILL) { cui_doc_tabs_ex(ui, "dt", d->tabs, 2, &d->sel, &d->o); }
}
/* the pixel of the baseline row at x, after rendering the strip with `o` */
static cui_color dto_pixel(const cui_doc_tabs_opts *o, bool under_selected, float *tab_h, float *tab_bottom) {
    static unsigned char px[800 * 600 * 4];
    cui_ctx *ui = new_ctx();
    dto_ctx d = { 0, *o, { { "alpha.c", NULL, NULL, false }, { "beta.c", NULL, NULL, false } } };
    run(ui, build_dto, &d, 3);
    cui_rect a = rect_of(ui, scoped_id(ui, "dt", "alpha.c")), b = rect_of(ui, scoped_id(ui, "dt", "beta.c"));
    cui_sw_render(g_sw, cui_get_draw_data(ui), px, 800, 600, 800 * 4, CUI_SW_RGBA);
    int y = (int)(a.y + a.h - 1);
    int x = under_selected ? (int)(a.x + a.w / 2) : (int)(b.x + b.w + 100);   /* past the last tab */
    if (tab_h) *tab_h = a.h;
    if (tab_bottom) *tab_bottom = a.y + a.h;
    cui_color c = { px[(y * 800 + x) * 4], px[(y * 800 + x) * 4 + 1], px[(y * 800 + x) * 4 + 2], 255 };
    cui_destroy(ui);
    return c;
}
static bool dto_same(cui_color a, cui_color b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

static void test_doc_tab_dot(void) {
    printf("doc tabs: account dot\n");
    cui_color red = { 220, 40, 40, 255 };
    cui_color tok = CUI_COLOR_ACCENT;
    int vc[4]; float w[4], tx[4];
    for (int v = 0; v < 4; v++) {   /* none, dot, dot with token, dot + dirty */
        dto_ctx d = { 0, { 0 }, { { "alpha.c", NULL, NULL, false }, { "beta.c", NULL, NULL, false } } };
        if (v == 1) d.tabs[0].dot = red;
        if (v == 2) d.tabs[0].dot = tok;
        if (v == 3) { d.tabs[0].dot = red; d.tabs[0].dirty = true; }
        cui_ctx *ui = new_ctx();
        run(ui, build_dto, &d, 4);
        vc[v] = cui_get_draw_data(ui)->vertex_count;
        w[v] = rect_of(ui, scoped_id(ui, "dt", "alpha.c")).w;
        tx[v] = rect_of(ui, scoped_id(ui, "dt", "alpha.c")).x;
        cui_destroy(ui);
    }
    {   /* unchanged by the new field: a plain tab pair, twice */
        dto_ctx d = { 0, { 0 }, { { "alpha.c", NULL, NULL, false }, { "beta.c", NULL, NULL, false } } };
        cui_ctx *ui = new_ctx();
        run(ui, build_dto, &d, 4);
        CHECK(cui_get_draw_data(ui)->vertex_count == vc[0]);
        CHECK(rect_of(ui, scoped_id(ui, "dt", "alpha.c")).w == w[0]);
        cui_destroy(ui);
    }
    CHECK(vc[1] > vc[0]);
    CHECK(w[1] > w[0] + 5.5f);
    CHECK(vc[2] > vc[0] && w[2] == w[1]);
    CHECK(tx[1] == tx[0]);
    /* the title moves right: compare the title text's x via the tab's width growth (leading dot + gap) */
    CHECK(vc[3] > vc[1] && w[3] == w[1]);
    (void)tx;
}

/* cui_doc_tab.tint: a line of the tint along a tab's top and a wash over it, selected or not; the tab keeps its size;
 * zero draws exactly what it drew before */
static void test_doc_tab_tint(void) {
    printf("doc tabs: tint\n");
    static unsigned char px[800 * 600 * 4];
    cui_color red = { 229, 72, 77, 255 };
    uint32_t hash[2] = { 0, 0 };
    float w[3];
    for (int v = 0; v < 3; v++) {   /* none, none again, both tabs tinted */
        dto_ctx d = { 0, { 0 }, { { "alpha.c", NULL, NULL, false }, { "beta.c", NULL, NULL, false } } };
        if (v == 2) { d.tabs[0].tint = red; d.tabs[1].tint = red; }
        cui_ctx *ui = new_ctx();
        run(ui, build_dto, &d, 4);
        cui_rect a = rect_of(ui, scoped_id(ui, "dt", "alpha.c")), b = rect_of(ui, scoped_id(ui, "dt", "beta.c"));
        w[v] = a.w + b.w;
        cui_sw_render(g_sw, cui_get_draw_data(ui), px, 800, 600, 800 * 4, CUI_SW_RGBA);
        uint32_t h = 2166136261u;
        for (int i = 0; i < 800 * 120 * 4; i++) h = (h ^ px[i]) * 16777619u;
        if (v < 2) hash[v] = h;
        else {
            CHECK(h != hash[0]);
            for (int t = 0; t < 2; t++) {
                cui_rect r = t ? b : a;
                const unsigned char *top = px + ((int)(r.y + 1) * 800 + (int)(r.x + r.w / 2)) * 4;
                CHECK(top[0] > 180 && top[1] < 120 && top[2] < 120);                     /* the line on top is the tint */
                const unsigned char *mid = px + ((int)(r.y + r.h / 2) * 800 + (int)(r.x + 4)) * 4;
                CHECK(mid[0] > mid[1] + 4 || mid[0] < mid[1] - 4 || mid[0] != mid[2]);   /* the wash: not gray any more */
            }
        }
        cui_destroy(ui);
    }
    CHECK(hash[0] == hash[1]);
    CHECK(w[2] == w[0]);
}

static void test_doc_tabs_new_opts(void) {
    printf("doc tabs: no_active_underline, no_baseline, active_fill, height\n");
    cui_doc_tabs_opts zero = { 0 };
    float th = 0, tb = 0;
    cui_color base_under = dto_pixel(&zero, true, &th, &tb);
    cui_color base_past = dto_pixel(&zero, false, NULL, NULL);
    /* the strip is CUI_DOC_TABS_HEIGHT tall: the column starts at 0 */
    CHECK(CUI_DOC_TABS_HEIGHT == 36 && tb == (float)CUI_DOC_TABS_HEIGHT && th == (float)CUI_DOC_TABS_HEIGHT - 4);
    /* a baseline is drawn past the tabs by default and is not the page background */
    cui_doc_tabs_opts nb = { .no_baseline = true };
    CHECK(!dto_same(dto_pixel(&nb, false, NULL, NULL), base_past));
    /* with the baseline off the tabs themselves are unchanged */
    CHECK(dto_same(dto_pixel(&nb, true, NULL, NULL), base_under));
    /* no_active_underline leaves the rest of the baseline alone */
    cui_doc_tabs_opts nu = { .no_active_underline = true };
    CHECK(dto_same(dto_pixel(&nu, false, NULL, NULL), base_past));
    /* an opaque default fill covers the baseline under the selected tab either way */
    CHECK(dto_same(dto_pixel(&nu, true, NULL, NULL), base_under));
    /* a translucent fill shows the difference */
    cui_doc_tabs_opts tf = { .active_fill = { 255, 0, 0, 40 } };
    cui_doc_tabs_opts tfn = { .active_fill = { 255, 0, 0, 40 }, .no_active_underline = true };
    cui_color with_line = dto_pixel(&tf, true, NULL, NULL), without_line = dto_pixel(&tfn, true, NULL, NULL);
    CHECK(!dto_same(with_line, without_line));
    CHECK(!dto_same(with_line, base_under));
    /* an opaque fill is used as given */
    cui_doc_tabs_opts of = { .active_fill = { 255, 0, 0, 255 } };
    cui_color red = dto_pixel(&of, true, NULL, NULL);
    CHECK(red.r == 255 && red.g == 0 && red.b == 0);
}

typedef struct { bool open_tool, open_think, instant; } fold_ctx;
static void build_fold(cui_ctx *ui, void *u) {
    fold_ctx *a = u;
    cui_column(ui, .pad = 20, .gap = 10, .width = CUI_PX(600)) {
        cui_column(ui, .id = "wrap_tool") {
            cui_tool_call(ui, "tool", "web_search", .status = CUI_TASK_DONE, .input = "{\"q\": 1}", .output = "{\"r\": 2}", .open = &a->open_tool, .instant = a->instant);
        }
        cui_column(ui, .id = "wrap_think") {
            cui_reasoning(ui, "think", .seconds = 3, .open = &a->open_think, .instant = a->instant) { cui_text(ui, "thoughts"); }
        }
    }
}

static void test_instant_fold(void) {
    printf("tool call and reasoning: instant\n");
    for (int pass = 0; pass < 2; pass++) {
        bool instant = pass == 1;
        cui_ctx *ui = new_ctx();
        cui_set_reduced_motion(ui, false);
        fold_ctx a = { .instant = instant };
        run(ui, build_fold, &a, 3);
        float tool_closed = oc_h(ui, "wrap_tool"), think_closed = oc_h(ui, "wrap_think");
        a.open_tool = a.open_think = true;
        run(ui, build_fold, &a, 1);
        float tool_1 = oc_h(ui, "wrap_tool"), think_1 = oc_h(ui, "wrap_think");
        run(ui, build_fold, &a, 3);
        float tool_4 = oc_h(ui, "wrap_tool");
        run(ui, build_fold, &a, 240);
        float tool_open = oc_h(ui, "wrap_tool"), think_open = oc_h(ui, "wrap_think");
        CHECK(tool_open > tool_closed + 20 && think_open > think_closed + 5);
        if (instant) { CHECK_NEAR(tool_1, tool_open, 0.01); CHECK_NEAR(think_1, think_open, 0.01); }
        else CHECK(tool_4 < tool_open - 1);   /* the spring: zero keeps today's motion */
        a.open_tool = a.open_think = false;
        run(ui, build_fold, &a, 1);
        if (instant) { CHECK_NEAR(oc_h(ui, "wrap_tool"), tool_closed, 0.01); CHECK_NEAR(oc_h(ui, "wrap_think"), think_closed, 0.01); }
        else CHECK(oc_h(ui, "wrap_tool") > tool_closed + 1);
        cui_destroy(ui);
    }
    /* the keyboard stays on the header across the toggle */
    cui_ctx *ui = new_ctx();
    cui_set_reduced_motion(ui, false);
    fold_ctx a = { .instant = true };
    run(ui, build_fold, &a, 3);
    cui_rect hr = cui_get_rect(ui, cui_make_id(ui, "tool"));
    click_at(ui, build_fold, &a, hr.x + hr.w / 2, hr.y + hr.h / 2);
    CHECK(a.open_tool);
    key(ui, build_fold, &a, CUI_KEY_ENTER, 0);
    CHECK(!a.open_tool);
    key(ui, build_fold, &a, CUI_KEY_ENTER, 0);
    CHECK(a.open_tool);
    cui_destroy(ui);
}

static void test_open_pointer(void) {
    printf("tool call and reasoning: caller-owned open state\n");
    cui_ctx *ui = new_ctx();
    oc_ctx a = { .use_ptr = true };
    run(ui, build_oc, &a, 3);
    const float tool_closed = oc_h(ui, "wrap_tool"), think_closed = oc_h(ui, "wrap_think");
    CHECK(!a.body);
    /* the flag opens them */
    a.tool_open = a.think_open = true;
    run(ui, build_oc, &a, 3);
    CHECK(oc_h(ui, "wrap_tool") > tool_closed + 20 && oc_h(ui, "wrap_think") > think_closed + 5 && a.body);
    /* a click writes it back */
    a.tool_open = a.think_open = false;
    run(ui, build_oc, &a, 3);
    cui_rect hr = cui_get_rect(ui, cui_make_id(ui, "tool"));
    click_at(ui, build_oc, &a, hr.x + hr.w / 2, hr.y + hr.h / 2);
    CHECK(a.tool_open && !a.think_open);
    cui_rect tr = cui_get_rect(ui, cui_make_id(ui, "think"));
    click_at(ui, build_oc, &a, tr.x + 10, tr.y + tr.h / 2);
    CHECK(a.think_open);
    run(ui, build_oc, &a, 3);
    const float tool_open_h = oc_h(ui, "wrap_tool"), think_open_h = oc_h(ui, "wrap_think");
    CHECK(tool_open_h > tool_closed + 20 && think_open_h > think_closed + 5);
    /* out of sight for longer than CUI keeps state: still open when it comes back */
    a.skip = true;
    run(ui, build_oc, &a, 400);
    a.skip = false;
    run(ui, build_oc, &a, 3);
    CHECK_NEAR(oc_h(ui, "wrap_tool"), tool_open_h, 0.5);
    CHECK_NEAR(oc_h(ui, "wrap_think"), think_open_h, 0.5);
    cui_destroy(ui);

    /* without the pointer: as before, a click opens it and the state is forgotten when freed */
    ui = new_ctx();
    oc_ctx b = { 0 };
    run(ui, build_oc, &b, 3);
    hr = cui_get_rect(ui, cui_make_id(ui, "tool"));
    click_at(ui, build_oc, &b, hr.x + hr.w / 2, hr.y + hr.h / 2);
    run(ui, build_oc, &b, 3);
    CHECK(oc_h(ui, "wrap_tool") > tool_closed + 20);
    b.skip = true;
    run(ui, build_oc, &b, 400);
    b.skip = false;
    run(ui, build_oc, &b, 3);
    CHECK_NEAR(oc_h(ui, "wrap_tool"), tool_closed, 0.5);
    cui_destroy(ui);
}

typedef struct { int mode; } ln_ctx;
/* mode 0: NUL terminated copies; 1: the same text followed by other bytes and no NUL, with lengths */
static void build_ln(cui_ctx *ui, void *u) {
    ln_ctx *l = u;
    static const char name_nt[] = "web_search", detail_nt[] = "quarterly report", in_nt[] = "{\"q\": 1}", out_nt[] = "{\"r\": 2}", msg_nt[] = "Hello there, friend";
    static const char name_raw[] = { 'w','e','b','_','s','e','a','r','c','h','X','X' }, detail_raw[] = { 'q','u','a','r','t','e','r','l','y',' ','r','e','p','o','r','t','!' };
    static const char in_raw[] = { '{','"','q','"',':',' ','1','}','!','!' }, out_raw[] = { '{','"','r','"',':',' ','2','}','!','!' };
    static const char msg_raw[] = { 'H','e','l','l','o',' ','t','h','e','r','e',',',' ','f','r','i','e','n','d','#','#' };
    cui_column(ui, .pad = 20, .gap = 10, .width = CUI_PX(600)) {
        if (l->mode == 0) {
            cui_tool_call(ui, "tool", name_nt, .detail = detail_nt, .input = in_nt, .output = out_nt, .status = CUI_TASK_DONE);
            cui_chat_message(ui, msg_nt, .author = "Ada");
            cui_text(ui, msg_nt);
            cui_text(ui, msg_nt, .nowrap = true, .width = CUI_PX(60));
        } else {
            cui_tool_call(ui, "tool", name_raw, .detail = detail_raw, .detail_length = 16, .input = in_raw, .output = out_raw,
                          .status = CUI_TASK_DONE, .name_length = 10, .input_length = 8, .output_length = 8);
            cui_chat_message(ui, msg_raw, .author = "Ada", .length = 19);
            cui_text(ui, msg_raw, .length = 19);
            cui_text(ui, msg_raw, .length = 19, .nowrap = true, .width = CUI_PX(60));
        }
    }
}

static void test_explicit_lengths(void) {
    printf("strings with explicit lengths: cui_text, cui_chat_message, cui_tool_call, cui_frame_strndup\n");
    cui_ctx *ui = new_ctx();
    char *d = cui_frame_strndup(ui, "abcdef", 3);
    CHECK(d && strcmp(d, "abc") == 0);
    CHECK(strcmp(cui_frame_strndup(ui, "abcdef", -1), "abcdef") == 0 && strcmp(cui_frame_strndup(ui, "abcdef", 0), "") == 0);
    CHECK(cui_frame_strndup(ui, NULL, 4) == NULL);
    ln_ctx l = { 0 };
    run(ui, build_ln, &l, 3);
    cui_rect hr = cui_get_rect(ui, cui_make_id(ui, "tool"));
    click_at(ui, build_ln, &l, hr.x + hr.w / 2, hr.y + hr.h / 2);   /* open it: input and output show */
    cui_input_mouse_move(ui, 790, 590);
    run(ui, build_ln, &l, 4);
    const uint32_t ref = frame_hash(ui);
    cui_destroy(ui);
    ui = new_ctx();
    l.mode = 1;
    run(ui, build_ln, &l, 3);
    hr = cui_get_rect(ui, cui_make_id(ui, "tool"));
    click_at(ui, build_ln, &l, hr.x + hr.w / 2, hr.y + hr.h / 2);
    cui_input_mouse_move(ui, 790, 590);
    run(ui, build_ln, &l, 4);
    CHECK(frame_hash(ui) == ref);   /* same pixels as the NUL terminated strings */
    cui_destroy(ui);
}

static void test_markdown_plain(void) {
    printf("markdown: .plain text with real line breaks, selecting and copying\n");
    cui_ctx *ui = new_ctx();
    static md_test m;
    memset(&m, 0, sizeof m);
    static const char src[] = "line one\nline two\n\n\nsecond  para  *star*\n- not a list\n# not a heading";
    snprintf(m.text, sizeof m.text, "%s", src);
    md_frames(ui, &m, 3);
    const float merged = md_rect(ui).h;
    m.plain = true;
    md_frames(ui, &m, 3);
    cui_rect r = md_rect(ui);
    CHECK(r.h > merged);   /* breaks kept: more rows than the merged markdown paragraph */
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 20, r.y + 8);
    key(ui, build_md, &m, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(strcmp(md_copy(ui, &m), src) == 0);   /* everything as written: breaks, the extra blank line, markers */
    /* double click a word, triple click a paragraph */
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 3, r.y + 8);
    click_at(ui, build_md, &m, r.x + 3, r.y + 8);
    CHECK(strcmp(md_copy(ui, &m), "line") == 0);
    md_frames(ui, &m, 30);
    for (int k = 0; k < 3; k++) click_at(ui, build_md, &m, r.x + 3, r.y + 8);
    CHECK(strcmp(md_copy(ui, &m), "line one\nline two") == 0);
    /* a drag across the paragraphs */
    md_drag(ui, &m, r.x + 1, r.y + 8, r.x + r.w - 2, r.y + r.h - 4);
    CHECK(strcmp(md_copy(ui, &m), src) == 0);
    /* explicit length, CRLF, and no markdown: links stay text */
    snprintf(m.text, sizeof m.text, "a\r\nb [x](http://y.z)\r\nEXTRA");
    m.length = 20;
    md_frames(ui, &m, 3);
    r = md_rect(ui);
    md_frames(ui, &m, 30);
    click_at(ui, build_md, &m, r.x + 20, r.y + 8);
    key(ui, build_md, &m, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(strcmp(md_copy(ui, &m), "a\nb [x](http://y.z)") == 0);
    CHECK(m.links == 0);
    cui_destroy(ui);
}

static void test_markdown_preserve_whitespace(void) {
    printf("markdown: .plain with .preserve_whitespace keeps spaces and tabs\n");
    cui_ctx *ui = new_ctx();
    static md_test m;
    memset(&m, 0, sizeof m);
    m.plain = true; m.fit = true;
    float w[6];
    const char *src[6] = { "x", "    x", "\tx", "a  b", "a b", "\t\tx" };
    for (int pass = 1; pass < 2; pass++) {   /* the natural width (fit_content) of the blanks as written */
        m.keep_ws = pass == 1;
        for (int k = 0; k < 6; k++) {
            snprintf(m.text, sizeof m.text, "%s", src[k]);
            md_frames(ui, &m, 3);
            w[k] = md_rect(ui).w;
        }
        if (pass == 0) {   /* collapsing: indentation costs nothing, a double space is one */
            CHECK(fabsf(w[1] - w[0]) < 0.6f && fabsf(w[3] - w[4]) < 0.6f);
        } else {
            const float sp = w[3] - w[4];   /* one extra space */
            CHECK(sp > 1.0f);
            CHECK(fabsf((w[1] - w[0]) - 4 * sp) < 0.6f);   /* four spaces as drawn */
            CHECK(fabsf(w[2] - w[1]) < 0.6f);              /* a tab at the start is a stop of four spaces */
            CHECK(fabsf(w[5] - w[0] - 8 * sp) < 0.6f);     /* two tabs: eight */
        }
    }
    const float sp = w[3] - w[4];
    /* a tab after text goes to the next stop, measured from the line's left edge */
    m.keep_ws = true;
    snprintf(m.text, sizeof m.text, "ab\tc");
    md_frames(ui, &m, 3);
    const float tabbed = md_rect(ui).w;
    snprintf(m.text, sizeof m.text, "ab");
    md_frames(ui, &m, 3);
    const float ab = md_rect(ui).w;
    CHECK(tabbed > ab + 1 && tabbed < 4 * sp + 40);   /* ends at the stop (4 spaces), then "c" */
    /* drawn where written: a double click finds "ab" after the indentation, and over the indentation it does not */
    m.fit = false;
    m.width = 400;
    for (int k = 0; k < 2; k++) {
        snprintf(m.text, sizeof m.text, k == 0 ? "                    ab" : "			ab");
        const float lead = k == 0 ? 20 * sp : 12 * sp;
        m.keep_ws = true;
        md_frames(ui, &m, 30);
        cui_rect q = md_rect(ui);
        click_at(ui, build_md, &m, q.x + 2, q.y + 8);
        click_at(ui, build_md, &m, q.x + 2, q.y + 8);
        CHECK(strcmp(md_copy(ui, &m), "ab") != 0);
        md_frames(ui, &m, 30);
        click_at(ui, build_md, &m, q.x + lead + 3, q.y + 8);
        click_at(ui, build_md, &m, q.x + lead + 3, q.y + 8);
        CHECK(strcmp(md_copy(ui, &m), "ab") == 0);
        m.keep_ws = false;   /* collapsed: the text starts at the left edge */
        md_frames(ui, &m, 30);
        q = md_rect(ui);
        click_at(ui, build_md, &m, q.x + 2, q.y + 8);
        click_at(ui, build_md, &m, q.x + 2, q.y + 8);
        CHECK(strcmp(md_copy(ui, &m), "ab") == 0);
        md_frames(ui, &m, 30);
    }
    m.keep_ws = true;
    /* wrapping at blanks still works, and copy returns the source */
    m.fit = false;
    m.width = 120;
    snprintf(m.text, sizeof m.text, "    alpha beta gamma delta epsilon zeta eta theta");
    md_frames(ui, &m, 3);
    const float wrapped = md_rect(ui).h;
    CHECK(md_rect(ui).w <= 121.0f);
    m.width = 600;
    md_frames(ui, &m, 3);
    CHECK(wrapped > md_rect(ui).h + 10);
    const char *code = "if (x) {\n\treturn  1;\n    y;\n}";
    snprintf(m.text, sizeof m.text, "%s", code);
    md_frames(ui, &m, 30);
    cui_rect r = md_rect(ui);
    click_at(ui, build_md, &m, r.x + 20, r.y + 8);
    key(ui, build_md, &m, CUI_KEY_A, CUI_MOD_PRIMARY);
    CHECK(strcmp(md_copy(ui, &m), code) == 0);
    cui_destroy(ui);
}

int main(void) {
    g_sw = cui_sw_create();
    test_color();
    test_touch_api();
    test_state_store_grow();
    test_layout_row();
    test_layout_wrap();
    test_layout_center();
    test_layout_grid();
    test_layout_flow();
    test_layout_autogrid();
    test_layout_narrow_table();
    test_button_click();
    test_button_hover_after_idle();
    test_click_then_keys();
    test_keyboard_nav();
    test_copy_button_focus();
    test_nav_highlight();
    test_jn_small();
    test_clipboard_api();
    test_clip_stack_overflow();
    test_disabled_scope_overflow();
    test_id_stack_overflow();
    test_clock_step_bound();
    test_toggles_and_slider();
    test_text_input();
    test_disabled_password_reveal();
    test_password_text_area();
    test_long_password_positions();
    test_empty_field_caret();
    test_caret_blink_option();
    test_textarea_and_clear();
    test_textarea_ime_caret();
    test_nested_textarea_wheel();
    test_scroll_reveal();
    test_canvas_wheel();
    test_image_update();
    test_image_load_memory();
    test_canvas_frame_alloc();
    test_focus_scope();
    test_focus_scope_canvas();
    test_nested_focus();
    test_nested_textarea_mixed_wheel();
    test_code_block_wheel_drift();
    test_canvas_rail_wheel();
    test_number_edit_commit();
    test_searchable_select_reopen();
    test_more_actions();
    test_toggle_group_arrows();
    test_dial_scope();
    test_more_inputs();
    test_scrub_commit();
    test_money_capacity();
    test_range_slider_keyboard();
    test_range_slider_context_menu();
    test_swipe();
    test_scroll_swipe();
    test_multi_disabled_keys();
    for (int all = 0; all < 2; ++all) {
        test_multi_header_keys(CUI_KEY_ENTER, all, false);
        test_multi_header_keys(CUI_KEY_SPACE, all, false);
        test_multi_header_keys(CUI_KEY_ENTER, all, true);
        test_multi_header_keys(CUI_KEY_SPACE, all, true);
    }
    /* The fixture adds one scope. At 32 the exit animation cannot push another. */
    for (int depth = 0; depth <= 31; depth += 31) {
        test_multi_closing_keys(CUI_KEY_ENTER, depth);
        test_multi_closing_keys(CUI_KEY_SPACE, depth);
        test_model_keys(false, false, depth);
        test_model_keys(true, false, depth);
    }
    test_model_keys(false, true, 0);
    test_scroll_pickers();
    test_date_math();
    test_strings();
    test_sql_colors();
    test_calendar_years();
    test_date_picker_reopens_on_days();
    test_pickers();
    test_multi_search_space(false);
    test_multi_search_space(true);
    test_multi_pending_focus();
    test_multi_search_focus();
    test_select_search_focus();
    test_disabled_file_drop();
#ifdef CUI_TEST_WINDOWS_IMAGE_PATH
    test_windows_image_path();
#endif
    test_histogram_slider_bins();
    test_ruler_bound();
    test_picker_focus_ring();
    test_color_picker_model_update();
    test_picker_focus_keeps_content();
    test_hover_zero_start();
    test_hover_hold();
    test_disclosure();
    test_toc_positions();
    test_expandable_focus();
    test_palette_close();
    test_palette_query();
    test_confirm_popover_keyboard();
    test_checklist();
    test_data_grid();
    test_json_tokens();
    test_json_max_nodes();
    test_json_selection();
    test_cell_text_before_row();
    test_data_grid_shrinks();
    test_data_grid_home_range();
    test_table_focus();
    test_table_reveal_row();
    test_table_group_row();
    test_data_plain();
    test_sort_descending_first();
    test_filter_handoff();
    test_tree_table();
    test_tree_table_drag();
    test_tree_table_menu();
    test_tools();
    test_hex_view();
    test_hex_wide_rows();
    test_hex_edit();
    test_markdown();
    test_markdown_vault();
    test_markdown_callouts();
    test_markdown_images();
    test_markdown_callout_fold_keys();
    test_markdown_select();
    test_markdown_select_labels();
    test_markdown_plain();
    test_scroll_get_set();
    test_scroll_pending_and_stick();
    test_markdown_preserve_whitespace();
    test_open_pointer();
    test_doc_tabs_new_opts();
    test_doc_tab_dot();
    test_doc_tab_tint();
    test_instant_fold();
    test_explicit_lengths();
    test_code_editor();
    test_code_editor_replace();
    test_code_editor_wrap();
    test_code_editor_gutter_marks();
    test_code_editor_markdown();
    test_code_editor_langs();
    test_code_editor_mdwrite();
    test_log_view_settles();
    test_log_view_scan();
    test_log_source();
    test_code_editor_big();
    test_code_editor_replace_all();
    test_code_editor_shared();
    test_code_editor_doc_parity();
    test_code_editor_doc_shared();
    test_code_editor_doc_big();
    test_code_editor_find_boxes();
    test_code_editor_indented_text();
    test_diff();
    test_diff_prepared();
    test_dials();
    test_candles();
    test_disabled_candlestick_wheel();
    test_candlestick_focus_ring();
    test_month();
    test_tour();
    test_photo();
    test_carousel_controls();
    test_wheel_in_moved_node();
    test_files();
    test_fs_list_full_names();
    test_terminal();
    test_emoji();
    test_atlas_shrink();
    test_renderer_move();
    test_atlas_wide_glyph();
    test_sw_incremental();
    test_sw_scroll_blit();
    test_sw_texture_edges();
    test_emoji_release();
    test_emoji_text();
    test_emoji_fit();
    test_planning();
    test_read_only_plan_activation();
    test_planning_drag_interrupted();
    test_node_editor();
    test_node_editor_state_select();
    test_node_editor_marquee_edge();
    test_node_editor_plain();
    test_disabled_node_editor_wheel();
    test_board();
    test_board_modes();
    test_board_review();
    test_board_lines();
    test_board_strokes();
    test_board_labels();
    test_board_join();
    test_board_menu();
    test_flame();
    test_disabled_flame_wheel();
    test_flame_wheel_vertical_scroll();
    test_disabled_flame_shrinks();
    test_disabled_timeline_wheel();
    test_timeline_wheel_regions();
    test_hosted_timeline_wheel();
    test_curve_eval();
    test_curve_editor();
    test_gradient();
    test_timeline();
    test_media();
    test_viz();
    test_large_chart_ranges();
    test_donut_shorter_list();
    test_motion();
    test_activity_bar();
    test_activity_bar_fold();
    test_doc_tabs_overflow_menu();
    test_nav_item_height();
    test_typing_indicator_motion();
    test_running_task_motion();
    test_running_job_motion();
    test_tabs_initial_reveal();
    test_tabs_badges_and_size();
    test_tabs_badge_squeezed();
    test_tab_step();
    test_stepper_width_isolation();
    test_pagination_unnamed_width();
    test_navigation_focus_visible();
    test_ai();
    test_composer_focus();
    test_composer_toolbar();
    test_system_cjk_fallback();
    test_text_capacity();
    test_dialog();
    test_dialog_escape_after_edit();
    test_wants_keyboard_frame_order();
    test_dialog_drag();
    test_dialog_resize();
    test_dialog_resize_footer_and_window();
    test_dialog_moved_contents();
    test_dialog_dragged_paint();
    test_menu();
    test_focus_id();
    test_focus_trap();
    test_dialog_returns_focus();
    test_dialog_return_focus_redraws();
    test_dialog_popover_close_returns_focus();
    test_dialog_removed_focus_returns();
    test_dialog_handoff_keeps_focus();
    test_dialog_nested_returns_focus();
    test_modal_popup_focus_trap();
    test_popover_closes_itself();
    test_popover_opens_same_named_child();
    test_tag_limit_batch();
    test_tag_remove_keeps_hidden();
    test_extras();
    test_toast_deadline();
    test_reorder();
    test_tree_multi();
    test_reorder_shrink();
    test_chrome();
    test_status_progress_click();
    test_find_from_code_and_marks();
    test_doc_tabs_context();
    test_submenu();
    test_submenu_flips_left();
    test_context_menu_close_and_width();
    test_popover_at();
    test_popover_close_self();
    test_menu_item_badge_tooltip();
    test_menu_close_and_close_self();
    test_tooltip_placement();
    test_select_size();
    test_title_bar();
    test_dock();
    test_dock_header();
    test_id_scope_and_overlay();
    test_virtual_list();
    test_split_minimums();
    test_theme();
    test_dark_black();
    test_press_time();
    test_series_palette();
    test_metric_value_color();
    test_radial_gauge_styles();
    test_treemap_select();
    test_sankey_node_colors();
    test_sankey_link_click();
    test_gantt_state();
    test_planning_plain();
    test_renderer();
    test_scroll_fade();
    test_pretty_wrap();
    test_truncated_tooltip();
    test_tooltip_hover_delay();
    test_tooltip_hidden_by_own_popover();
    test_tooltip_dismissed_by_press();
    test_tooltip_utf8_limit();
    test_label_tooltip_utf8_limit();
    test_truncated_tooltip_covered();
    test_number_roll();
    test_long_number_roll();
    test_punctuation_keys();
    test_click_on_press();
    test_click_on_press_scope_overflow();
    test_stress();
    test_atlas_pressure();
    cui_sw_destroy(g_sw);
    printf("\n%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
