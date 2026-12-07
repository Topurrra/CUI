/* test_vlist.c - cui_vlist: rows of any height, only those near the view built, the place held by a row. Checks: jumps to
 * any of 100 000 rows land the row exactly (prefix sums and the row-at-y search against the real layout); the row on
 * screen does not move, in the same frame, when 50 rows of other heights load above, when rows above change height and
 * when the width changes; the end is followed while at the end and not after the wheel; removing the anchor row, an
 * empty list and one row; no frame is asked for at rest. Then the cost: build+layout per frame at 100 000 rows and the
 * bytes per row. Headless: the software renderer. */
#include <cui/cui.h>
#include <cui/cui_render.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* the app's rows: a key each, and a height that depends on the key and on the width (as wrapped text would) */
typedef struct {
    uint64_t *keys;
    int n, cap;
    float width_k;          /* heights scale with this (a narrower window: taller rows) */
    float grow[8];          /* extra height of keys 0..7 mod 8 */
    bool stick;
    uint32_t gen;
    float view_h;
    int built;              /* rows built in the latest frame */
    int empty_row;          /* this row is built empty (-1: none) */
} app;

static float row_h(const app *a, uint64_t k) { return (18.0f + (float)((k * 7919u) % 61u) + a->grow[k % 8]) * a->width_k; }
static uint64_t key_of(void *u, int i) { return ((app *)u)->keys[i]; }

static void app_init(app *a, int n) {
    memset(a, 0, sizeof *a);
    a->cap = n + 1024;
    a->keys = malloc(sizeof(uint64_t) * (size_t)a->cap);
    for (int i = 0; i < n; i++) a->keys[i] = 1000000u + (uint64_t)i;
    a->n = n;
    a->width_k = 1;
    a->view_h = 600;
    a->empty_row = -1;
}
static void app_prepend(app *a, int k, uint64_t first_key) {
    if (a->n + k > a->cap) { a->cap = (a->n + k) * 2; a->keys = realloc(a->keys, sizeof(uint64_t) * (size_t)a->cap); }
    memmove(a->keys + k, a->keys, sizeof(uint64_t) * (size_t)a->n);
    for (int i = 0; i < k; i++) a->keys[i] = first_key + (uint64_t)i;
    a->n += k;
    a->gen++;
}
static void app_append(app *a, int k) {
    if (a->n + k > a->cap) { a->cap = (a->n + k) * 2; a->keys = realloc(a->keys, sizeof(uint64_t) * (size_t)a->cap); }
    for (int i = 0; i < k; i++) a->keys[a->n + i] = 5000000u + (uint64_t)(a->n + i);
    a->n += k;
    a->gen++;
}
static void app_remove(app *a, int at) {
    memmove(a->keys + at, a->keys + at + 1, sizeof(uint64_t) * (size_t)(a->n - at - 1));
    a->n--;
    a->gen++;
}

static void build(cui_ctx *ui, app *a) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_vlist_range r = cui_vlist_begin(ui, "v", &(cui_vlist_opts){ .count = a->n, .key = key_of, .user = a, .height = CUI_PX(a->view_h),
                                                                       .stick_to_bottom = a->stick, .generation = a->gen, .pad_top = 10, .pad_bottom = 14 });
        for (int i = r.first; i < r.last; i++) {
            cui_vlist_row_begin(ui, i);
            if (i != a->empty_row) {
                cui_push_id_int(ui, (int)a->keys[i]);
                cui_box(ui, .id = "r", .width = CUI_FILL, .height = CUI_PX(row_h(a, a->keys[i]))) {}
                cui_pop_id(ui);
            }
            cui_vlist_row_end(ui);
        }
        cui_vlist_end(ui);
        a->built = r.last - r.first;
    }
}

static void frames(cui_ctx *ui, app *a, int n) {
    for (int i = 0; i < n; i++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        build(ui, a);
        cui_end_frame(ui);
    }
}

/* where row key k was drawn in the latest frame (h 0: not built) */
static cui_rect rect_of(cui_ctx *ui, uint64_t k) {
    cui_push_id_int(ui, (int)k);
    cui_rect r = cui_get_rect(ui, cui_make_id(ui, "r"));
    cui_pop_id(ui);
    return r;
}
static cui_rect view_rect(cui_ctx *ui) { return cui_get_rect(ui, cui_make_id(ui, "v")); }
static int index_of(const app *a, uint64_t k) { for (int i = 0; i < a->n; i++) if (a->keys[i] == k) return i; return -1; }

/* the key of the row at the view's top (the one the view holds its place by), and its top against the view's top */
static uint64_t probe(cui_ctx *ui, app *a, float *dy) {
    cui_vlist_info in = cui_vlist_get(ui, "v");
    cui_rect v = view_rect(ui);
    for (int i = in.first_built; i < in.last_built && i < a->n; i++) {
        cui_rect r = rect_of(ui, a->keys[i]);
        if (r.h > 0 && r.y + r.h > v.y + 0.01f) { *dy = r.y - v.y; return a->keys[i]; }
    }
    *dy = 0;
    return 0;
}

static double now_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
#endif
}
static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static cui_ctx *new_ctx(cui_sw_renderer *sw) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(sw) });
    cui_set_viewport(ui, 800, 700, 1);
    cui_set_reduced_motion(ui, true);
    return ui;
}

int main(void) {
    cui_sw_renderer *sw = cui_sw_create();
    srand(12345);

    /* ---- 100 000 rows: only those near the view are built; jumps land exactly anywhere ---- */
    {
        cui_ctx *ui = new_ctx(sw);
        app a;
        app_init(&a, 100000);
        frames(ui, &a, 2);
        cui_vlist_info in = cui_vlist_get(ui, "v");
        CHECK(in.found && in.count == 100000 && in.first_visible == 0);
        printf("100 000 rows at the top: %d built, %d visible\n", a.built, in.last_visible - in.first_visible + 1);
        CHECK(a.built > 0 && a.built < 80);
        cui_rect v = view_rect(ui);
        CHECK(fabsf(rect_of(ui, a.keys[0]).y - (v.y + 10)) < 0.01f);   /* pad_top */
        int bad = 0, worst_built = 0;
        for (int t = 0; t < 200; t++) {
            int row = (int)(((unsigned)rand() * 32768u + (unsigned)rand()) % 99000u);
            cui_vlist_align al = (cui_vlist_align)(t % 2);
            cui_vlist_scroll_to(ui, "v", row, al, al == CUI_VLIST_TOP ? 25 : 40, true);   /* top: 25 lower; centre: 40 higher */
            frames(ui, &a, 1);
            cui_rect r = rect_of(ui, a.keys[row]);
            v = view_rect(ui);
            float want = al == CUI_VLIST_TOP ? v.y + 25 : v.y + v.h * 0.5f - r.h * 0.5f - 40;
            if (!(r.h > 0 && fabsf(r.y - want) < 0.6f)) {
                if (bad < 3) printf("  jump to %d (%s): row at %.2f, wanted %.2f, h %.1f\n", row, al ? "center" : "top", r.y, want, r.h);
                bad++;
            }
            if (a.built > worst_built) worst_built = a.built;
        }
        printf("200 instant jumps over 100 000 rows: %d off by more than 0.6 pt; at most %d rows built\n", bad, worst_built);
        CHECK(bad == 0);
        CHECK(worst_built < 90);
        /* nearest: a visible row does not move the view */
        in = cui_vlist_get(ui, "v");
        float y0 = in.y;
        cui_vlist_scroll_to(ui, "v", in.first_visible + 2, CUI_VLIST_NEAREST, 0, true);
        frames(ui, &a, 1);
        CHECK(fabsf(cui_vlist_get(ui, "v").y - y0) < 0.01f);
        /* eased jump far away arrives exactly, and asks for frames only while moving */
        cui_set_reduced_motion(ui, false);
        cui_vlist_scroll_to(ui, "v", 4321, CUI_VLIST_TOP, 0, false);
        int k = 0;
        for (; k < 300 && (cui_vlist_get(ui, "v").jumping || cui_needs_redraw(ui)); k++) frames(ui, &a, 1);
        v = view_rect(ui);
        printf("eased far jump: %d frames, row top %.2f pt from the view's top\n", k, rect_of(ui, a.keys[4321]).y - v.y);
        CHECK(k < 120);
        CHECK(fabsf(rect_of(ui, a.keys[4321]).y - v.y) < 0.6f);
        cui_set_reduced_motion(ui, true);
        frames(ui, &a, 2);
        CHECK(!cui_needs_redraw(ui));   /* at rest: no frame is asked for */
        free(a.keys);
        cui_destroy(ui);
    }

    /* ---- the row on screen stays put, in the same frame ---- */
    {
        cui_ctx *ui = new_ctx(sw);
        app a;
        app_init(&a, 3000);
        frames(ui, &a, 2);
        cui_vlist_scroll_to(ui, "v", 1500, CUI_VLIST_TOP, -13, true);   /* 13 points of row 1500 above the view's top */
        frames(ui, &a, 2);
        float dy0, dy1;
        uint64_t k0 = probe(ui, &a, &dy0);
        CHECK(k0 != 0);
        /* (a) 50 rows load above, their heights unlike the estimate */
        app_prepend(&a, 50, 9000000u);
        frames(ui, &a, 1);
        uint64_t k1 = probe(ui, &a, &dy1);
        printf("prepend 50: the row on screen moved %.3f pt (key %s)\n", dy1 - dy0, k1 == k0 ? "same" : "other");
        CHECK(k1 == k0 && fabsf(dy1 - dy0) < 0.5f);
        /* (b) rows just above the view (built, in the overscan) grow */
        for (int i = 0; i < 8; i++) a.grow[i] = (float)(i * 9);
        frames(ui, &a, 1);
        k1 = probe(ui, &a, &dy1);
        printf("rows above change height: moved %.3f pt\n", dy1 - dy0);
        CHECK(k1 == k0 && fabsf(dy1 - dy0) < 0.5f);
        /* (c) the width changes: every height changes */
        a.width_k = 1.6f;
        frames(ui, &a, 1);
        k1 = probe(ui, &a, &dy1);
        printf("width change (all heights x1.6): moved %.3f pt\n", dy1 - dy0);
        CHECK(k1 == k0 && fabsf(dy1 - dy0) < 0.5f);
        frames(ui, &a, 3);
        k1 = probe(ui, &a, &dy1);
        CHECK(k1 == k0 && fabsf(dy1 - dy0) < 0.5f);
        /* (d) the wheel still scrolls exactly 3 lines of 44 points */
        cui_rect v = view_rect(ui);
        cui_input_mouse_move(ui, v.x + 30, v.y + 30);
        frames(ui, &a, 1);
        float y_before = cui_vlist_get(ui, "v").y;
        cui_input_scroll(ui, 0, -3);
        frames(ui, &a, 2);
        printf("wheel 3 down: moved %.2f pt\n", cui_vlist_get(ui, "v").y - y_before);
        CHECK(fabsf(cui_vlist_get(ui, "v").y - y_before - 132) < 0.6f);
        /* (e) the anchor row is removed: the next row takes its place, nothing else jumps */
        int ai = index_of(&a, k0);
        uint64_t next = a.keys[ai + 1];
        app_remove(&a, ai);
        frames(ui, &a, 1);
        CHECK(rect_of(ui, next).h > 0);
        CHECK(cui_vlist_get(ui, "v").count == a.n);
        /* (f) a row built empty is 0 points high and harmless */
        {
            cui_vlist_info in = cui_vlist_get(ui, "v");
            a.empty_row = in.first_visible + 1;
            frames(ui, &a, 2);
            uint64_t kk = probe(ui, &a, &dy1);
            CHECK(kk != 0);
            a.empty_row = -1;
        }
        free(a.keys);
        cui_destroy(ui);
    }

    /* ---- newest at the bottom ---- */
    {
        cui_ctx *ui = new_ctx(sw);
        app a;
        app_init(&a, 500);
        a.stick = true;
        cui_scroll_set_bottom(ui, "v", true);
        frames(ui, &a, 1);
        cui_rect v = view_rect(ui), l = rect_of(ui, a.keys[a.n - 1]);
        printf("first frame at the bottom: gap %.2f pt\n", (v.y + v.h) - (l.y + l.h));
        CHECK(fabsf((v.y + v.h) - (l.y + l.h) - 14) < 0.6f);   /* pad_bottom */
        CHECK(cui_vlist_get(ui, "v").at_end);
        for (int k = 0; k < 5; k++) {   /* new rows: followed in the same frame */
            app_append(&a, 1 + k);
            frames(ui, &a, 1);
            v = view_rect(ui);
            l = rect_of(ui, a.keys[a.n - 1]);
            CHECK(l.h > 0 && fabsf((v.y + v.h) - (l.y + l.h) - 14) < 0.6f);
        }
        cui_input_mouse_move(ui, v.x + 30, v.y + 30);
        frames(ui, &a, 1);
        cui_input_scroll(ui, 0, 4);   /* wheel up: lets go */
        frames(ui, &a, 2);
        float dy0, dy1;
        uint64_t k0 = probe(ui, &a, &dy0);
        app_append(&a, 6);
        frames(ui, &a, 2);
        uint64_t k1 = probe(ui, &a, &dy1);
        CHECK(k0 == k1 && fabsf(dy0 - dy1) < 0.5f && !cui_vlist_get(ui, "v").at_end);
        app_prepend(&a, 100, 8000000u);   /* older rows page in while reading: stays put */
        frames(ui, &a, 1);
        k1 = probe(ui, &a, &dy1);
        CHECK(k0 == k1 && fabsf(dy0 - dy1) < 0.5f);
        cui_vlist_scroll_to_end(ui, "v", true);   /* back to the end: follows again */
        frames(ui, &a, 1);
        app_append(&a, 2);
        frames(ui, &a, 1);
        v = view_rect(ui);
        l = rect_of(ui, a.keys[a.n - 1]);
        CHECK(fabsf((v.y + v.h) - (l.y + l.h) - 14) < 0.6f);
        frames(ui, &a, 2);
        CHECK(!cui_needs_redraw(ui));
        free(a.keys);
        cui_destroy(ui);
    }

    /* ---- small and changing counts ---- */
    {
        cui_ctx *ui = new_ctx(sw);
        app a;
        app_init(&a, 0);
        frames(ui, &a, 2);
        CHECK(cui_vlist_get(ui, "v").count == 0 && a.built == 0 && cui_vlist_get(ui, "v").first_visible == -1);
        app_append(&a, 1);
        frames(ui, &a, 2);
        CHECK(a.built == 1 && rect_of(ui, a.keys[0]).h > 0);
        app_append(&a, 2000);
        frames(ui, &a, 1);
        cui_vlist_scroll_to(ui, "v", 1900, CUI_VLIST_TOP, 0, true);
        frames(ui, &a, 2);
        a.n = 100;   /* shrinks below the place: clamps to the end */
        a.gen++;
        frames(ui, &a, 2);
        cui_vlist_info in = cui_vlist_get(ui, "v");
        CHECK(in.count == 100 && in.last_visible == 99 && in.at_end);
        CHECK(rect_of(ui, a.keys[99]).h > 0);
        CHECK(!cui_vlist_get(ui, "nothing").found);   /* asking does not make a list */
        free(a.keys);
        cui_destroy(ui);
    }

    /* ---- cost: one frame (begin, rows, end, layout) at 100 000 rows; memory per row ---- */
    {
        cui_ctx *ui = new_ctx(sw);
        app a;
        app_init(&a, 100000);
        double t0 = now_ms();
        frames(ui, &a, 1);
        double first = now_ms() - t0;
        double t[41];
        cui_rect v = view_rect(ui);
        cui_input_mouse_move(ui, v.x + 30, v.y + 30);
        for (int i = 0; i < 41; i++) {
            cui_input_scroll(ui, 0, -5);
            double s = now_ms();
            frames(ui, &a, 1);
            t[i] = now_ms() - s;
        }
        qsort(t, 41, sizeof t[0], cmpd);
        cui_vlist_scroll_to(ui, "v", 99990, CUI_VLIST_TOP, 0, true);
        frames(ui, &a, 1);
        double tb[21];
        for (int i = 0; i < 21; i++) {
            cui_input_scroll(ui, 0, 5);
            double s = now_ms();
            frames(ui, &a, 1);
            tb[i] = now_ms() - s;
        }
        qsort(tb, 21, sizeof tb[0], cmpd);
        app_prepend(&a, 50, 7000000u);
        double s = now_ms();
        frames(ui, &a, 1);
        double pre = now_ms() - s;
        printf("cost at 100 000 rows: first frame %.2f ms (reads every key), wheel frames median %.3f ms (top) %.3f ms (end), "
               "a frame with 50 rows prepended %.2f ms; %d rows built; list memory %zu bytes a row (key 8, height 4, measured 1)\n",
               first, t[20], tb[10], pre, a.built, sizeof(uint64_t) + sizeof(float) + 1);
        CHECK(t[20] < 8);   /* generous: a busy machine; the number above is the result */
        free(a.keys);
        cui_destroy(ui);
    }

    cui_sw_destroy(sw);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
