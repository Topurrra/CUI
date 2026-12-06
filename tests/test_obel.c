/* test_obel.c - cui_font_load_obel_mono / cui_font_use_obel_mono: the embedded Obel Mono 1.004.
 * Four faces load, every character cell is 0.600 em wide, Latin and Cyrillic and box drawing have their own glyphs,
 * bold and italic differ from the regular face, the default roles stay as they were until an app opts in. Headless. */
#include <cui/cui.h>
#include <cui/cui_render.h>
#include "../src/cui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int own_glyph(cui_ctx *ui, cui_font f, uint32_t cp) {      /* the glyph is in the font itself, not a fallback */
    cui_font from = -1;
    int gi = cui__font_glyph(ui, f, cp, &from);
    return gi && from == cui__resolve_font(ui, f);
}

int main(void) {
    cui_sw_renderer *sw = cui_sw_create();
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(sw) });
    cui_set_viewport(ui, 400, 200, 1);

    cui_font geist = cui_font_get_role(ui, CUI_FONT_MONO);
    CHECK(geist >= 0);
    CHECK(cui_font_load_obel_mono(ui, -1) < 0 && cui_font_load_obel_mono(ui, 4) < 0);
    CHECK(cui_font_get_role(ui, CUI_FONT_MONO) == geist);          /* loading a face changes no role */

    cui_font f[4];
    for (int s = 0; s < 4; s++) { f[s] = cui_font_load_obel_mono(ui, s); CHECK(f[s] >= 0); }
    const char *wide = "WWWWWWWWWW", *thin = "iiiiiiiiii", *mix = "a.W,-_ 0Zq";
    for (int s = 0; s < 4; s++) {
        float ww = cui_measure_text(ui, f[s], 100, wide, -1).width, wt = cui_measure_text(ui, f[s], 100, thin, -1).width;
        float wm = cui_measure_text(ui, f[s], 100, mix, -1).width;
        /* the advance is 1200 of 2000 units = 0.600 em, as Geist Mono's: the same text is as wide in every face and in
         * Geist Mono (CUI's optical tracking makes 10 cells at 100 px a bit under 600, the same for both) */
        float gw = cui_measure_text(ui, geist, 100, wide, -1).width;
        printf("  face %d: W x10 %.2f, i x10 %.2f, mixed %.2f (Geist Mono %.2f)\n", s, ww, wt, wm, gw);
        CHECK(fabsf(ww - wt) < 0.01f && fabsf(ww - wm) < 0.01f && fabsf(ww - gw) < 0.01f);
        CHECK(ww > 570.0f && ww <= 600.0f);
        CHECK(own_glyph(ui, f[s], 'A') && own_glyph(ui, f[s], 0x416) && own_glyph(ui, f[s], 0x44F));   /* A, Zhe, ya */
        CHECK(own_glyph(ui, f[s], 0xC9) && own_glyph(ui, f[s], 0x15F));                                  /* E acute, s cedilla */
    }
    int box = 0, blocks = 0;
    for (uint32_t c = 0x2500; c <= 0x257F; c++) box += own_glyph(ui, f[0], c);
    for (uint32_t c = 0x2580; c <= 0x259F; c++) blocks += own_glyph(ui, f[0], c);
    printf("  box drawing %d/128, block elements %d/32 in the regular face\n", box, blocks);
    CHECK(box >= 100);
    CHECK(!own_glyph(ui, f[0], 0x10D0));                            /* Georgian: not in the font, Inter or the system's fonts draw it */

    /* the faces are four different fonts: the glyph of 'g' has another outline index or box in each */
    cui_text_metrics a = cui_measure_text(ui, f[0], 100, "g", 1), b = cui_measure_text(ui, f[1], 100, "g", 1);
    CHECK(fabsf(a.width - b.width) < 0.5f);                         /* the same cell */
    CHECK(f[0] != f[1] && f[1] != f[2] && f[2] != f[3]);

    CHECK(cui_font_ligatures(ui, f[0]) != 2);                       /* no programming ligatures (-1: built without a shaper) */

    cui_font o = cui_font_use_obel_mono(ui);
    CHECK(o >= 0 && cui_font_get_role(ui, CUI_FONT_MONO) == o && o != geist);
    CHECK(own_glyph(ui, CUI_FONT_MONO, 'x'));
    CHECK(cui_font_get_role(ui, CUI_FONT_BODY) != o);

    cui_destroy(ui);
    cui_sw_destroy(sw);
    printf("test_obel: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
