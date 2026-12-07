/* The worker-mode demo: a button, a counter and a long list to scroll (mouse wheel, touch swipe).
 * An ordinary cui_app_run program; the web host drives it (built with -Dmain=web_app_main). */
#include <cui/cui.h>
#include <cui/cui_app.h>

typedef struct { int clicks; bool dark_rows; } demo_state;

static void frame(cui_ctx *ui, void *user) {
    demo_state *s = user;
    cui_column(ui, .pad = 24, .gap = 12, .width = CUI_FILL, .height = CUI_FILL) {
        cui_heading(ui, "CUI in a worker", 2);
        cui_secondary(ui, "Drawn only when something asks: input, an animation, a due timer.");
        cui_row(ui, .gap = 8) {
            if (cui_button(ui, "Click me", .variant = CUI_BUTTON_PRIMARY)) s->clicks++;
            cui_textf(ui, "Clicked %d times", s->clicks);
        }
        cui_scroll(ui, .id = "list", .width = CUI_FILL, .height = CUI_FILL, .gap = 4) {
            for (int i = 0; i < 200; i++) cui_textf(ui, "Row %d", i + 1);
        }
    }
}

int main(void) {
    static demo_state s;
    return cui_app_run(&(cui_app_desc){ .title = "Worker demo", .width = 420, .height = 520 }, frame, &s);
}
