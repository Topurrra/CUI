/* test_scriptfont.c - cui_font_script_*: a font per script that the host fetches the first time a character of that
 * script is needed. Headless (the software renderer), the same on every platform.
 *
 * The stand-in for a script font is Obel Mono's Cyrillic: the default fonts have none (their ink is 0 before the font
 * arrives, which is the hole this feature fills), Obel regular and bold are in the library. What is checked:
 *   - nothing is asked for before text needs it, Latin and other scripts never ask, the loader is called once
 *   - until the bytes arrive the text draws nothing and is not measured as if it had glyphs; after provide it draws
 *     and measures the glyphs, the layout cache is not stale (the width changes), one redraw is requested
 *   - medium and display roles take the semibold file (the regular one while it is not here), body the regular one
 *   - a failed fetch is not asked again until retry; the second registration of a url shares its font
 *   - an app that registers nothing is unchanged */
#include <cui/cui.h>
#include <cui/cui_render.h>
#include "../src/cui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const unsigned char cui_font_obel_regular[], cui_font_obel_bold[];
extern const unsigned int cui_font_obel_regular_size, cui_font_obel_regular_packed, cui_font_obel_bold_size, cui_font_obel_bold_packed;

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static cui_sw_renderer *g_sw;
static const char *CYR = "Привет мир";   /* no Latin mark in it: its ink is the script's own */
static const char *URL_R = "fonts/stand-in-regular.ttf", *URL_B = "fonts/stand-in-bold.ttf", *URL_BAD = "fonts/gone.ttf";

typedef struct { int calls; char urls[8][64]; } loader_t;
static void loader(void *user, const char *url) {
    loader_t *l = user;
    if (l->calls < 8) snprintf(l->urls[l->calls], 64, "%s", url);
    l->calls++;
}
static int asked(const loader_t *l, const char *url) {
    int n = 0;
    for (int i = 0; i < l->calls && i < 8; i++) n += !strcmp(l->urls[i], url);
    return n;
}

static unsigned char *unpack(const unsigned char *p, unsigned packed, unsigned size) {
    unsigned char *b = malloc(size);
    if (cui__inflate(p, packed, b, size) != size) { free(b); return NULL; }
    return b;
}

static cui_ctx *new_ctx(void) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 480, 120, 1);
    cui_set_reduced_motion(ui, true);
    return ui;
}

static float width(cui_ctx *ui, cui_font role, const char *s) { return cui_measure_text(ui, role, 14, s, -1).width; }

/* the pixels that are not the background when the text is drawn alone (3 frames, as an app settles) */
static int ink(cui_ctx *ui, cui_font role, const char *s) {
    for (int k = 0; k < 3; k++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_column(ui, .pad = 20) cui_text(ui, s, .font = role, .size = 14, .nowrap = true);
        cui_end_frame(ui);
    }
    const cui_draw_data *dd = cui_get_draw_data(ui);
    int w = dd->width_px, h = dd->height_px;
    unsigned char *px = malloc((size_t)w * h * 4);
    cui_sw_render(g_sw, dd, px, w, h, w * 4, CUI_SW_RGBA);
    int n = 0;
    for (int i = 1; i < w * h; i++)
        if (memcmp(px + (size_t)i * 4, px, 3)) n++;
    free(px);
    return n;
}

static int font_of(cui_ctx *ui, cui_font role, uint32_t cp) {
    cui_font f = -1;
    int gi = cui__font_glyph(ui, role, cp, &f);
    return gi ? f : -1;
}

static void test_flow(void) {
    unsigned char *reg = unpack(cui_font_obel_regular, cui_font_obel_regular_packed, cui_font_obel_regular_size);
    unsigned char *bold = unpack(cui_font_obel_bold, cui_font_obel_bold_packed, cui_font_obel_bold_size);
    CHECK(reg && bold);
    if (!reg || !bold) { free(reg); free(bold); return; }
    cui_ctx *ui = new_ctx();
    loader_t L = { 0 };

    /* an app that registers nothing: no table, no cost, Cyrillic stays a hole */
    CHECK(ui->scriptfont == NULL && ui->scriptfont_hook == NULL);
    CHECK(ink(ui, CUI_FONT_BODY, CYR) == 0);
    CHECK(cui_font_script_misses(ui, true) == 0);
    CHECK(cui_font_script_state(ui, URL_R) == -1);
    CHECK(!cui_font_script_provide(ui, URL_R, reg, cui_font_obel_regular_size));   /* nothing registered */

    cui_font_script_set_loader(ui, loader, &L);
    CHECK(cui_font_script_add(ui, 0x0400, 0x04FF, URL_R, URL_B));
    CHECK(cui_font_script_add(ui, 0x0500, 0x052F, URL_R, URL_B));        /* a second range, the same files */
    CHECK(cui_font_script_add(ui, 0x2D00, 0x2D2F, URL_BAD, NULL));
    CHECK(!cui_font_script_add(ui, 5, 1, URL_R, NULL));                  /* lo > hi */
    CHECK(cui_font_script_state(ui, URL_R) == 0 && cui_font_script_state(ui, URL_B) == 0);

    /* Latin, and a script with no range (Greek), never ask */
    int fonts0 = ui->font_count;
    float lat0 = width(ui, CUI_FONT_BODY, "Hello, world 123");
    (void)ink(ui, CUI_FONT_BODY, "Hello, world 123 \xce\xb1\xce\xb2");
    CHECK(L.calls == 0);
    CHECK(cui_font_script_misses(ui, true) == 0);

    /* Cyrillic asks once, however many frames and measures; nothing is drawn meanwhile */
    float w_hole = width(ui, CUI_FONT_BODY, CYR);
    CHECK(ink(ui, CUI_FONT_BODY, CYR) == 0);
    for (int k = 0; k < 10; k++) (void)width(ui, CUI_FONT_BODY, CYR);
    CHECK(L.calls == 1 && asked(&L, URL_R) == 1);
    CHECK(cui_font_script_state(ui, URL_R) == 1);
    CHECK(cui_font_script_state(ui, URL_B) == 0);                         /* the semibold file waits for a medium role */
    CHECK(cui_font_script_misses(ui, true) > 0);

    /* the bytes arrive: the glyphs draw, the width is measured again (the cache is not stale), the hole is gone */
    bool settle_before = ui->settle_frames > 0;
    (void)settle_before;
    ui->settle_frames = 0; ui->animating = false;
    CHECK(cui_font_script_provide(ui, URL_R, reg, cui_font_obel_regular_size));
    CHECK(ui->settle_frames >= 1 && ui->animating);                       /* one redraw asked */
    CHECK(cui_font_script_state(ui, URL_R) == 2);
    CHECK(ui->font_count == fonts0 + 1);
    float w_now = width(ui, CUI_FONT_BODY, CYR);
    CHECK(w_now > w_hole + 1.0f || w_now < w_hole - 1.0f);                /* measured again with the glyphs, not the cached hole */
    CHECK(ink(ui, CUI_FONT_BODY, CYR) > 100);
    CHECK(cui_font_script_misses(ui, true) == 0);
    CHECK(L.calls == 1);                                                  /* still one fetch */
    CHECK(width(ui, CUI_FONT_BODY, "Hello, world 123") == lat0);          /* Latin is exactly as before */
    CHECK(cui_font_script_provide(ui, URL_R, reg, cui_font_obel_regular_size));   /* a second delivery changes nothing */
    CHECK(ui->font_count == fonts0 + 1);

    /* medium and display: semibold asked on first use, regular drawn until it arrives, then the semibold glyphs */
    int body_font = font_of(ui, CUI_FONT_BODY, 0x041F);
    CHECK(body_font >= 0);
    CHECK(ink(ui, CUI_FONT_MEDIUM, CYR) > 100);
    CHECK(asked(&L, URL_B) == 1 && L.calls == 2);
    CHECK(font_of(ui, CUI_FONT_MEDIUM, 0x041F) == body_font);
    CHECK(cui_font_script_provide(ui, URL_B, bold, cui_font_obel_bold_size));
    int med_font = font_of(ui, CUI_FONT_MEDIUM, 0x041F), disp_font = font_of(ui, CUI_FONT_DISPLAY, 0x041F);
    CHECK(med_font >= 0 && med_font != body_font && disp_font == med_font);
    CHECK(font_of(ui, CUI_FONT_BODY, 0x041F) == body_font);
    CHECK(font_of(ui, CUI_FONT_MONO, 0x041F) == body_font);
    CHECK(ink(ui, CUI_FONT_DISPLAY, CYR) > 100);
    CHECK(L.calls == 2 && cui_font_script_misses(ui, true) == 0);

    /* a failed fetch: not asked again each frame, asked once more after retry */
    CHECK(cui_font_script_state(ui, URL_BAD) == 0);
    (void)ink(ui, CUI_FONT_BODY, "\xe1\x83\x90");                          /* U+10D0 is in no range: no ask */
    CHECK(asked(&L, URL_BAD) == 0);
    (void)ink(ui, CUI_FONT_BODY, "\xe2\xb4\x80");                          /* U+2D00 */
    CHECK(asked(&L, URL_BAD) == 1);
    CHECK(!cui_font_script_provide(ui, URL_BAD, NULL, 0));
    CHECK(cui_font_script_state(ui, URL_BAD) == 3);
    for (int k = 0; k < 5; k++) (void)ink(ui, CUI_FONT_BODY, "\xe2\xb4\x80");
    CHECK(asked(&L, URL_BAD) == 1);
    cui_font_script_retry(ui);
    (void)ink(ui, CUI_FONT_BODY, "\xe2\xb4\x80");
    CHECK(asked(&L, URL_BAD) == 2);
    CHECK(!cui_font_script_provide(ui, URL_BAD, "not a font at all", 17));   /* bytes that are no font: failed, no crash */
    CHECK(cui_font_script_state(ui, URL_BAD) == 3);

    cui_destroy(ui);
    free(reg); free(bold);
}

/* a font provided before any text asks (the host preloaded it) draws at once and the loader is never called */
static void test_preloaded(void) {
    unsigned char *reg = unpack(cui_font_obel_regular, cui_font_obel_regular_packed, cui_font_obel_regular_size);
    CHECK(reg != NULL);
    if (!reg) return;
    cui_ctx *ui = new_ctx();
    loader_t L = { 0 };
    cui_font_script_set_loader(ui, loader, &L);
    CHECK(cui_font_script_add(ui, 0x0400, 0x04FF, URL_R, NULL));
    CHECK(cui_font_script_provide(ui, URL_R, reg, cui_font_obel_regular_size));
    CHECK(ink(ui, CUI_FONT_MEDIUM, CYR) > 100);   /* no semibold registered: the regular one serves every role */
    CHECK(L.calls == 0);
    cui_destroy(ui);
    free(reg);
}

/* --coverage: which scripts the default fonts draw with no script font (an information table, not a check) */
static void coverage(void) {
    static const struct { const char *name; uint32_t cp[3]; } S[] = {
        { "Latin extended", { 0x00E9, 0x0142, 0x015F } }, { "Cyrillic", { 0x0416, 0x0434, 0x044F } }, { "Greek", { 0x0394, 0x03B1, 0x03C9 } },
        { "Armenian", { 0x0531, 0x0561, 0x0587 } }, { "Hebrew", { 0x05D0, 0x05E9, 0x05EA } }, { "Arabic", { 0x0627, 0x0628, 0x064A } },
        { "Devanagari", { 0x0905, 0x0915, 0x0939 } }, { "Thai", { 0x0E01, 0x0E2D, 0x0E3A } }, { "Georgian", { 0x10D0, 0x10E6, 0x1C90 } },
        { "Hangul", { 0xAC00, 0xD55C, 0x1100 } }, { "Hiragana", { 0x3042, 0x3093, 0x30A2 } }, { "Han", { 0x4E2D, 0x6587, 0x65E5 } },
    };
    cui_ctx *ui = new_ctx();
    cui_font roles[4] = { CUI_FONT_BODY, CUI_FONT_MEDIUM, CUI_FONT_DISPLAY, CUI_FONT_MONO };
    for (size_t i = 0; i < sizeof S / sizeof *S; i++) {
        int have[4] = { 0 };
        for (int r = 0; r < 4; r++) for (int k = 0; k < 3; k++) have[r] += cui__font_glyph(ui, roles[r], S[i].cp[k], NULL) != 0;
        printf("  %-15s body %d/3  medium %d/3  display %d/3  mono %d/3\n", S[i].name, have[0], have[1], have[2], have[3]);
    }
    cui_destroy(ui);
}

int main(int argc, char **argv) {
    g_sw = cui_sw_create();
    if (argc > 1 && !strcmp(argv[1], "--coverage")) { coverage(); cui_sw_destroy(g_sw); return 0; }
    test_flow();
    test_preloaded();
    cui_sw_destroy(g_sw);
    printf("test_scriptfont: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
