/* Tests for cui_drag.h: the geometry (slot, reorder, spans) and the handle (press, threshold, move, drop, Escape),
 * headless with the software renderer. */
#include <cui/cui.h>
#include <cui/cui_drag.h>
#include <cui/cui_render.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_failed, g_checks;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long a_ = (long long)(a), b_ = (long long)(b); if (a_ != b_) { g_failed++; \
    printf("  FAIL %s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)
#define CHECK_NEAR(a, b, eps) do { g_checks++; double a_ = (double)(a), b_ = (double)(b); if (!(fabs(a_ - b_) <= (eps))) { g_failed++; \
    printf("  FAIL %s:%d: %s = %g, expected %g\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

static void test_geometry(void) {
    /* two rows: [0][1] on top, [2][3] below; a hidden block 4 */
    cui_rect r[5] = { {0, 0, 100, 50}, {110, 0, 100, 50}, {0, 60, 100, 50}, {110, 60, 100, 50}, {0, 0, 0, 0} };
    CHECK_EQ(cui_drag_slot(r, 5, 0, (cui_vec2){ 150, 20 }), 1);          /* under the pointer */
    CHECK_EQ(cui_drag_slot(r, 5, 0, (cui_vec2){ 150, 90 }), 3);
    CHECK_EQ(cui_drag_slot(r, 5, 3, (cui_vec2){ 105, 55 }), 0);          /* in a gap: the nearest (rows count double) */
    CHECK_EQ(cui_drag_slot(r, 5, 1, (cui_vec2){ 500, 500 }), 3);         /* far away: the nearest centre */
    CHECK_EQ(cui_drag_slot(r, 5, 9, (cui_vec2){ 0, 0 }), 9);             /* bad index: unchanged */
    CHECK_EQ(cui_drag_slot(NULL, 0, 0, (cui_vec2){ 0, 0 }), 0);

    int o[5] = { 0, 1, 2, 3, 4 };
    CHECK(cui_drag_reorder(o, 5, 1, 3));
    CHECK(o[0] == 0 && o[1] == 2 && o[2] == 3 && o[3] == 1 && o[4] == 4);
    CHECK(cui_drag_reorder(o, 5, 3, 0));
    CHECK(o[0] == 1 && o[1] == 0 && o[2] == 2 && o[3] == 3 && o[4] == 4);
    CHECK(!cui_drag_reorder(o, 5, 2, 2));
    CHECK(!cui_drag_reorder(o, 5, 2, 5));
    CHECK(!cui_drag_reorder(o, 5, -1, 2));

    /* 4 columns over 760 with gap 10: column 177.5 */
    CHECK_NEAR(cui_drag_span_width(1, 4, 760, 10), 182.5, 0.01);
    CHECK_NEAR(cui_drag_span_width(4, 4, 760, 10), 760, 0.01);
    CHECK_NEAR(cui_drag_span_width(2, 4, 760, 10), 375, 0.01);
    CHECK_NEAR(cui_drag_span_width(9, 4, 760, 10), 760, 0.01);           /* clamped */
    CHECK_EQ(cui_drag_span_for(380, 4, 760, 10, 1, 4), 2);
    CHECK_EQ(cui_drag_span_for(10, 4, 760, 10, 1, 4), 1);
    CHECK_EQ(cui_drag_span_for(2000, 4, 760, 10, 1, 4), 4);
    CHECK_EQ(cui_drag_span_for(2000, 4, 760, 10, 2, 3), 3);              /* within min..max */
    CHECK_EQ(cui_drag_span_for(100, 4, 760, 10, 2, 3), 2);
}

static cui_sw_renderer *g_sw;
static cui_drag g_drag;
static cui_rect g_handle = { 20, 20, 40, 20 };
static cui_drag_event g_ev;
static int g_count[5];

static cui_ctx *new_ctx(void) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_DARK });
    cui_set_viewport(ui, 300, 200, 1);
    cui_input_mouse_leave(ui);
    return ui;
}
static void frame(cui_ctx *ui) {
    cui_begin_frame(ui, 1.0f / 60.0f);
    g_ev = cui_drag_area(ui, &g_drag, "grip", g_handle, CUI_CURSOR_MOVE);
    g_count[g_ev.phase]++;
    cui_end_frame(ui);
}
static void reset(void) { memset(&g_drag, 0, sizeof g_drag); memset(g_count, 0, sizeof g_count); }

static void test_handle(void) {
    cui_ctx *ui = new_ctx();
    /* a press and release without moving is no drag */
    reset();
    cui_input_mouse_move(ui, 30, 30); frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); frame(ui);
    CHECK_EQ(g_count[CUI_DRAG_START] + g_count[CUI_DRAG_MOVE] + g_count[CUI_DRAG_DROP], 0);
    CHECK(!cui_drag_active(&g_drag));

    /* a small wiggle (under 4 points) stays a click */
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); frame(ui);
    cui_input_mouse_move(ui, 32, 31); frame(ui);
    CHECK(!cui_drag_active(&g_drag));
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); frame(ui);
    CHECK_EQ(g_count[CUI_DRAG_DROP], 0);

    /* press, move past the threshold, move on, release */
    reset();
    cui_input_mouse_move(ui, 30, 30); frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); frame(ui);
    cui_input_mouse_move(ui, 50, 30); frame(ui);
    CHECK_EQ(g_ev.phase, CUI_DRAG_START);
    CHECK_NEAR(g_ev.delta.x, 20, 0.01);                 /* from the press, not from where the threshold was passed */
    CHECK_NEAR(g_ev.origin.x, 30, 0.01);
    CHECK(cui_drag_active(&g_drag));
    cui_input_mouse_move(ui, 90, 70); frame(ui);
    CHECK_EQ(g_ev.phase, CUI_DRAG_MOVE);
    CHECK_NEAR(g_ev.delta.x, 60, 0.01);
    CHECK_NEAR(g_ev.delta.y, 40, 0.01);
    CHECK(cui_get_cursor(ui) == CUI_CURSOR_MOVE);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); frame(ui);
    CHECK_EQ(g_ev.phase, CUI_DRAG_DROP);
    CHECK_NEAR(g_ev.delta.x, 60, 0.01);
    CHECK(!cui_drag_active(&g_drag));
    CHECK_EQ(g_count[CUI_DRAG_START], 1);
    CHECK_EQ(g_count[CUI_DRAG_DROP], 1);

    /* a press outside the handle starts nothing, even when the pointer moves over it later */
    reset();
    cui_input_mouse_move(ui, 200, 150); frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); frame(ui);
    cui_input_mouse_move(ui, 30, 30); frame(ui);
    cui_input_mouse_move(ui, 60, 60); frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); frame(ui);
    CHECK_EQ(g_count[CUI_DRAG_START] + g_count[CUI_DRAG_DROP], 0);

    /* Escape cancels, and the release afterwards drops nothing */
    reset();
    cui_input_mouse_move(ui, 30, 30); frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); frame(ui);
    cui_input_mouse_move(ui, 80, 30); frame(ui);
    cui_input_mouse_move(ui, 100, 30); frame(ui);
    CHECK(cui_drag_active(&g_drag));
    cui_input_key(ui, CUI_KEY_ESCAPE, true, 0); cui_input_key(ui, CUI_KEY_ESCAPE, false, 0); frame(ui);
    CHECK_EQ(g_ev.phase, CUI_DRAG_CANCEL);
    CHECK(!cui_drag_active(&g_drag));
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); frame(ui);
    CHECK_EQ(g_count[CUI_DRAG_DROP], 0);
    cui_destroy(ui);
}

int main(void) {
    g_sw = cui_sw_create();
    test_geometry();
    test_handle();
    cui_sw_destroy(g_sw);
    printf("cui_test_drag: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
