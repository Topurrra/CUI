/* test_autoscroll.c - cui_set_middle_autoscroll: the middle button pressed over a scroll area scrolls it while the pointer
 * is away from the press point, faster the further away; held-and-moved ends on release, a click keeps it until the next
 * click or Escape, which go no further; a middle press elsewhere (a button, a tab) and every press with the option off
 * reach the UI as before; at rest inside the still zone it asks for no frames. Headless: the software renderer. */
#include <cui/cui.h>
#include <cui/cui_render.h>

#include <stdio.h>
#include <string.h>

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static bool g_mid, g_left, g_esc;
static cui_vec2 g_pos;

static void frame(cui_ctx *ui) {
    cui_begin_frame(ui, 1.0f / 60.0f);
    g_mid = cui_mouse_clicked(ui, CUI_MOUSE_MIDDLE);
    g_left = cui_mouse_clicked(ui, CUI_MOUSE_LEFT);
    g_esc = cui_key_pressed(ui, CUI_KEY_ESCAPE);
    g_pos = cui_mouse_pos(ui);
    cui_column(ui, .pad = 10, .gap = 10, .width = CUI_FILL, .height = CUI_FILL) {
        cui_button(ui, "Tab");
        cui_scroll(ui, .id = "s", .width = CUI_FILL, .height = CUI_PX(200)) {
            char line[32];
            for (int i = 0; i < 200; i++) { snprintf(line, sizeof line, "row %d", i); cui_text(ui, line); }
        }
    }
    cui_end_frame(ui);
}

static void frames(cui_ctx *ui, int n) { for (int i = 0; i < n; i++) frame(ui); }
static float scroll_y(cui_ctx *ui) { return cui_scroll_get(ui, "s").y; }
static void middle(cui_ctx *ui, bool down) { cui_input_mouse_button(ui, CUI_MOUSE_MIDDLE, down); }

int main(void) {
    cui_sw_renderer *sw = cui_sw_create();
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(sw) });
    cui_set_viewport(ui, 400, 300, 1);
    cui_set_reduced_motion(ui, true);
    frames(ui, 3);
    CHECK(cui_scroll_get(ui, "s").found);

    /* off (the default): the middle button reaches the UI over the scroll area too, and nothing scrolls */
    cui_input_mouse_move(ui, 100, 150);
    middle(ui, true); frame(ui);
    CHECK(g_mid && !cui_middle_autoscroll_active(ui));
    middle(ui, false); cui_input_mouse_move(ui, 100, 260); frames(ui, 20);
    CHECK(scroll_y(ui) == 0);

    cui_set_middle_autoscroll(ui, true);

    /* held and moved down: scrolls down while held, the UI keeps seeing the origin; letting go ends it */
    cui_input_mouse_move(ui, 100, 150);
    middle(ui, true); frame(ui);
    CHECK(!g_mid && cui_middle_autoscroll_active(ui));
    cui_input_mouse_move(ui, 100, 250);
    frames(ui, 30);
    float y1 = scroll_y(ui);
    printf("held 100 points below for 30 frames: scrolled %.1f points\n", y1);
    CHECK(y1 > 60 && y1 < 400);
    CHECK(g_pos.x == 100 && g_pos.y == 150);
    CHECK(cui_needs_redraw(ui));
    frames(ui, 30);
    CHECK(scroll_y(ui) > y1);          /* keeps going */
    middle(ui, false); frame(ui);
    CHECK(!cui_middle_autoscroll_active(ui) && !g_mid);
    CHECK(g_pos.x == 100 && g_pos.y == 250);   /* the pointer is where it is again */
    frames(ui, 30);
    float y2 = scroll_y(ui);
    frames(ui, 30);
    CHECK(scroll_y(ui) == y2);         /* stopped */

    /* further away scrolls faster */
    cui_input_mouse_move(ui, 100, 150);
    middle(ui, true); frame(ui);
    cui_input_mouse_move(ui, 100, 290);
    float a = scroll_y(ui);
    frames(ui, 20);
    float far_speed = scroll_y(ui) - a;
    middle(ui, false); frames(ui, 2);
    cui_scroll_set(ui, "s", 0, true); frames(ui, 3);
    cui_input_mouse_move(ui, 100, 150);
    middle(ui, true); frame(ui);
    cui_input_mouse_move(ui, 100, 190);
    a = scroll_y(ui);
    frames(ui, 20);
    float near_speed = scroll_y(ui) - a;
    middle(ui, false); frames(ui, 2);
    printf("20 frames: %.1f points at 40 below, %.1f at 140 below\n", near_speed, far_speed);
    CHECK(near_speed > 0 && far_speed > near_speed * 3);

    /* a click: it stays on; at rest in the still zone no frames; moved up scrolls up; a left click ends it and goes no further */
    cui_input_mouse_move(ui, 100, 150);
    middle(ui, true); frame(ui); middle(ui, false); frame(ui);
    CHECK(cui_middle_autoscroll_active(ui));
    cui_input_mouse_move(ui, 104, 153);   /* inside the still zone */
    frames(ui, 6);
    CHECK(!cui_needs_redraw(ui));
    float top = scroll_y(ui);
    cui_input_mouse_move(ui, 100, 60);
    frames(ui, 20);
    CHECK(scroll_y(ui) < top);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); frame(ui);
    CHECK(!cui_middle_autoscroll_active(ui) && !g_left);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); frame(ui);
    CHECK(!cui_mouse_down(ui, CUI_MOUSE_LEFT));
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); frame(ui);   /* the next left click is the UI's again */
    CHECK(g_left);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); frame(ui);

    /* Escape ends it and goes no further */
    cui_input_mouse_move(ui, 100, 150);
    middle(ui, true); frame(ui); middle(ui, false); frame(ui);
    cui_input_key(ui, CUI_KEY_ESCAPE, true, 0); frame(ui);
    CHECK(!cui_middle_autoscroll_active(ui) && !g_esc);
    cui_input_key(ui, CUI_KEY_ESCAPE, false, 0); frame(ui);

    /* the pointer leaving the window, the window losing focus and turning the option off end it */
    middle(ui, true); frame(ui); middle(ui, false); frame(ui);
    cui_input_mouse_leave(ui); frame(ui);
    CHECK(!cui_middle_autoscroll_active(ui));
    cui_input_mouse_move(ui, 100, 150);
    middle(ui, true); frame(ui); middle(ui, false); frame(ui);
    cui_input_focus(ui, false); frame(ui);
    CHECK(!cui_middle_autoscroll_active(ui));
    cui_input_focus(ui, true);
    middle(ui, true); frame(ui); middle(ui, false); frame(ui);
    CHECK(cui_middle_autoscroll_active(ui));
    cui_set_middle_autoscroll(ui, false); frame(ui);
    CHECK(!cui_middle_autoscroll_active(ui));
    cui_set_middle_autoscroll(ui, true);

    /* a middle press on the button (no scroll area under it) reaches the UI as before: a middle click still closes a tab */
    cui_input_mouse_move(ui, 20, 20);
    middle(ui, true); frame(ui);
    CHECK(g_mid && !cui_middle_autoscroll_active(ui));
    middle(ui, false); frame(ui);

    cui_destroy(ui);
    cui_sw_destroy(sw);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
