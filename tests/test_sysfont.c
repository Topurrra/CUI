/* test_sysfont.c - cui_font_use_system_fallback: characters of other scripts come from the system's fonts.
 * Windows only (elsewhere the option does nothing and the test passes at once). A script whose font file
 * is not on this machine is skipped with a message. Headless: the software renderer.
 *
 *   test_sysfont                 the checks, and the time and memory each script costs
 *   test_sysfont --shot f.png    mixed-script text in the four text roles, drawn headless (for a look) */
#include <cui/cui.h>
#include <cui/cui_render.h>
#include "../src/cui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#if !defined(_WIN32)
int main(void) { printf("test_sysfont: skipped (no system font table on this platform)\n"); return 0; }
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>

static cui_sw_renderer *g_sw;

typedef struct { const char *name, *text, *file; } script_t;
static const script_t S[] = {
    { "Cyrillic", "Привет мир", "segoeui.ttf" },
    { "Georgian", "გამარჯობა", "segoeui.ttf" },
    { "Greek", "Γειά σου κόσμε", "segoeui.ttf" },
    { "Hebrew", "שלום עולם", "segoeui.ttf" },
    { "Arabic", "مرحبا بالعالم", "segoeui.ttf" },
    { "Chinese", "中文", "msyh.ttc" },
    { "Japanese", "日本語", "YuGothR.ttc" },
    { "Korean", "한국어", "malgun.ttf" },
    { "Hindi", "नमस्ते", "Nirmala.ttc" },
    { "Thai", "สวัสดี", "LeelawUI.ttf" },
    { "Armenian", "Բարեւ աշխարհ", "segoeui.ttf" },
    { "Ethiopic", "ሰላም", "ebrima.ttf" },
    { "Khmer", "សួស្តី", "LeelawUI.ttf" },
    { "Symbols", "♫ ⌬ ⍝", "seguisym.ttf" },
};
#define NS ((int)(sizeof S / sizeof *S))

static bool have_file(const char *f) {
    char p[300];
    const char *w = getenv("WINDIR");
    snprintf(p, sizeof p, "%s\\Fonts\\%s", w ? w : "C:\\Windows", f);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

static cui_ctx *new_ctx(void) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw) });
    cui_set_viewport(ui, 480, 120, 1);
    cui_set_reduced_motion(ui, true);
    return ui;
}

static float width(cui_ctx *ui, cui_font role, const char *s) { return cui_measure_text(ui, role, 14, s, -1).width; }

/* every character of s that is not a space has a glyph that is not .notdef, in a font other than the role's own */
static int glyphs_ok(cui_ctx *ui, cui_font role, const char *s) {
    int own = cui__resolve_font(ui, role);
    for (int i = 0; s[i];) {
        uint32_t cp;
        i += cui__utf8_decode(s + i, (int)strlen(s + i), &cp);
        if (cp == ' ') continue;
        cui_font f = -1;
        int gi = cui__font_glyph(ui, role, cp, &f);
        if (!gi || f == own || f < 0) return 0;
    }
    return 1;
}

/* the number of pixels that are not the background when the text is drawn alone */
static int ink(cui_ctx *ui, cui_font role, float size, const char *s) {
    for (int k = 0; k < 3; k++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_column(ui, .pad = 20) cui_text(ui, s, .font = role, .size = size, .nowrap = true);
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

static double now_ms(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
    return 1000.0 * (double)c.QuadPart / (double)f.QuadPart;
}
static size_t priv_bytes(void) {
    PROCESS_MEMORY_COUNTERS_EX m;
    memset(&m, 0, sizeof m);
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof m);
    return m.PrivateUsage;
}

static const char *LATIN[] = { "Hello, world 123", "The quick brown fox: 3:42 (ok)", "ÀÉÎõü ñ ß" };

static void test_off_and_latin(void) {
    cui_ctx *ui = new_ctx();
    cui_font roles[4] = { CUI_FONT_BODY, CUI_FONT_MEDIUM, CUI_FONT_DISPLAY, CUI_FONT_MONO };
    float lat_off[4][3], cyr_off[4];
    for (int r = 0; r < 4; r++) {
        for (int k = 0; k < 3; k++) lat_off[r][k] = width(ui, roles[r], LATIN[k]);
        cyr_off[r] = width(ui, roles[r], S[0].text);
    }
    int fonts0 = ui->font_count;
    CHECK(!glyphs_ok(ui, CUI_FONT_BODY, S[0].text));            /* off: nothing draws */
    CHECK(ink(ui, CUI_FONT_BODY, 14, S[0].text) == 0);
    cui_font_use_system_fallback(ui, true);
    for (int k = 0; k < 3; k++) (void)width(ui, CUI_FONT_BODY, LATIN[k]);
    CHECK(ui->font_count == fonts0);                            /* Latin never reaches the lookup, nothing is loaded */
    /* load several scripts, then Latin must still measure exactly the same */
    for (int i = 0; i < NS; i++) (void)width(ui, CUI_FONT_BODY, S[i].text);
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 3; k++) CHECK(width(ui, roles[r], LATIN[k]) == lat_off[r][k]);
    /* off again: exactly the old widths, and the loaded fonts are not used */
    cui_font_use_system_fallback(ui, false);
    for (int r = 0; r < 4; r++) CHECK(width(ui, roles[r], S[0].text) == cyr_off[r]);
    CHECK(!glyphs_ok(ui, CUI_FONT_BODY, S[0].text));
    CHECK(ink(ui, CUI_FONT_BODY, 14, S[0].text) == 0);
    cui_destroy(ui);
    /* a fresh context that never asked: the same */
    ui = new_ctx();
    for (int r = 0; r < 4; r++) CHECK(width(ui, roles[r], S[0].text) == cyr_off[r]);
    cui_destroy(ui);
}

static void test_scripts(void) {
    cui_ctx *ui = new_ctx();
    cui_font_use_system_fallback(ui, true);
    printf("  %-9s %9s %12s\n", "script", "load ms", "private KB");
    for (int i = 0; i < NS; i++) {
        if (!have_file(S[i].file)) { printf("  %-9s skipped: %s is not on this machine\n", S[i].name, S[i].file); continue; }
        int before = ui->font_count;
        size_t pb = priv_bytes();
        double t0 = now_ms();
        float w = width(ui, CUI_FONT_BODY, S[i].text);
        double ms = now_ms() - t0;
        long dkb = ((long)priv_bytes() - (long)pb) / 1024;
        printf("  %-9s %9.2f %12ld   (%d font%s added)\n", S[i].name, ms, dkb, ui->font_count - before, ui->font_count - before == 1 ? "" : "s");
        CHECK(w > 0);
        CHECK(glyphs_ok(ui, CUI_FONT_BODY, S[i].text));
        CHECK(glyphs_ok(ui, CUI_FONT_MEDIUM, S[i].text));
        CHECK(glyphs_ok(ui, CUI_FONT_DISPLAY, S[i].text));
        CHECK(glyphs_ok(ui, CUI_FONT_MONO, S[i].text));
        CHECK(width(ui, CUI_FONT_MEDIUM, S[i].text) > 0);
        CHECK(width(ui, CUI_FONT_MONO, S[i].text) > 0);
        if (!glyphs_ok(ui, CUI_FONT_BODY, S[i].text)) printf("    no glyph for %s\n", S[i].name);
        /* and it draws */
        cui_ctx *u2 = new_ctx();
        cui_font_use_system_fallback(u2, true);
        int px = ink(u2, CUI_FONT_BODY, 16, S[i].text);
        CHECK(px > 30);
        cui_destroy(u2);
    }
    /* the icons font gets none */
    CHECK(cui__font_glyph(ui, CUI_FONT_ICONS, 0x416, NULL) == 0);
    /* a character nobody has: not found, and asking again loads nothing more */
    int n0 = ui->font_count;
    CHECK(cui__font_glyph(ui, CUI_FONT_BODY, 0x0378, NULL) == 0);
    int n1 = ui->font_count;
    for (int k = 0; k < 2000; k++) (void)cui__font_glyph(ui, CUI_FONT_BODY, 0x0378, NULL);
    CHECK(ui->font_count == n1 && n1 >= n0);
    /* the medium and display roles take the semibold face for Cyrillic, the body role the regular one */
    cui_font fb, fm;
    int gb = cui__font_glyph(ui, CUI_FONT_BODY, 0x416, &fb), gm = cui__font_glyph(ui, CUI_FONT_MEDIUM, 0x416, &fm);
    CHECK(gb && gm);
    if (have_file("seguisb.ttf")) CHECK(fb != fm);
    /* an app's own fallback is tried before the system */
    cui_destroy(ui);
}

/* the app's own fallback font wins over the system one */
static void test_app_fallback_first(void) {
    cui_ctx *ui = new_ctx();
    cui_font own = cui_font_load_file(ui, "C:\\Windows\\Fonts\\segoeui.ttf");
    if (own < 0) { printf("  app fallback: skipped (no segoeui.ttf)\n"); cui_destroy(ui); return; }
    cui_font_add_fallback(ui, CUI_FONT_BODY, own);
    cui_font_use_system_fallback(ui, true);
    int n0 = ui->font_count;
    cui_font f = -1;
    CHECK(cui__font_glyph(ui, CUI_FONT_BODY, 0x416, &f) != 0);
    CHECK(f == cui__resolve_font(ui, own));
    CHECK(ui->font_count == n0);                               /* nothing was loaded for it */
    /* more fonts than the old limit of four fallbacks still leave the system chain working */
    for (int i = 0; i < 6; i++) cui_font_add_fallback(ui, CUI_FONT_BODY, own);
    CHECK(glyphs_ok(ui, CUI_FONT_BODY, "中文") || !have_file("msyh.ttc"));
    cui_destroy(ui);
}

/* text measured before a script was there is measured again: the width changes at once, in the same frame */
static void test_midrun_load(void) {
    cui_ctx *ui = new_ctx();
    float off = width(ui, CUI_FONT_BODY, "Привет");
    cui_font_use_system_fallback(ui, true);
    for (int i = 0; i < 3; i++) { cui_begin_frame(ui, 0.016f); cui_end_frame(ui); }
    float on = width(ui, CUI_FONT_BODY, "Привет");
    CHECK(on > 0 && on != off);
    cui_destroy(ui);
}

/* cui_font_load_system: an installed family by name (Consolas and Courier New come with Windows), mapped from the Fonts
 * folder; an unknown name is -1 and nothing changes; cui_font_get_role gives back what a role used, so it can be put back */
static void test_load_family(void) {
    cui_ctx *ui = new_ctx();
    cui_font mono = cui_font_get_role(ui, CUI_FONT_MONO);
    CHECK(mono >= 0);
    CHECK(cui_font_get_role(ui, 7) == -1);
    float geist = width(ui, CUI_FONT_MONO, "iiiiiiiiii");
    PROCESS_MEMORY_COUNTERS_EX m0 = { sizeof m0 }, m1 = { sizeof m1 };
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m0, sizeof m0);
    cui_font con = cui_font_load_system(ui, "Consolas");
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m1, sizeof m1);
    if (con < 0) { printf("  Consolas is not installed: skipped\n"); cui_destroy(ui); return; }
    printf("  Consolas: +%.0f KB private (the file is mapped, not copied)\n", ((double)m1.PrivateUsage - (double)m0.PrivateUsage) / 1024.0);
    CHECK(m1.PrivateUsage < m0.PrivateUsage + 400 * 1024);
    cui_font_set_role(ui, CUI_FONT_MONO, con);
    CHECK(cui_font_get_role(ui, CUI_FONT_MONO) == con);
    float w = width(ui, CUI_FONT_MONO, "iiiiiiiiii"), w2 = width(ui, CUI_FONT_MONO, "MMMMMMMMMM");
    CHECK(w > 0 && w != geist && w == w2);                           /* another font, and monospaced */
    CHECK(cui_font_load_system(ui, "consolas") >= 0);                 /* the name is matched without case */
    CHECK(cui_font_load_system(ui, "No Such Family 7f3a") == -1);
    CHECK(cui_font_load_system(ui, "") == -1 && cui_font_load_system(ui, NULL) == -1);
    CHECK(cui_font_load_system(ui, "Courier New") >= 0);
    cui_font_set_role(ui, CUI_FONT_MONO, mono);                       /* back to Geist Mono */
    CHECK(width(ui, CUI_FONT_MONO, "iiiiiiiiii") == geist);
    cui_destroy(ui);
}

/* Georgian, typed and edited: a text field and a text area get the letters one at a time (as WM_CHAR brings them), the
 * text is stored as typed, the caret moves right with every letter and back left with every Left key, the letters draw,
 * and a text area and the markdown view wrap and draw them. The four Georgian blocks: Mkhedruli, Asomtavruli, Mtavruli
 * and Nuskhuri. */
static char g_buf[512];
static cui_rect g_ime;
static bool g_area;
static void on_ime(void *user, cui_rect r) { (void)user; g_ime = r; }
static void field_frame(cui_ctx *ui) {
    cui_input_opts o = {0};
    o.autofocus = true; o.width = CUI_PX(420); o.height = 80;
    cui_begin_frame(ui, 1.0f / 60);
    cui_column(ui, .width = CUI_FILL, .pad = 20) {
        if (g_area) cui_textarea_ex(ui, "f", g_buf, sizeof g_buf, &o);
        else cui_input_ex(ui, "f", g_buf, sizeof g_buf, &o);
    }
    cui_end_frame(ui);
}
static int frame_ink(cui_ctx *ui) {
    const cui_draw_data *dd = cui_get_draw_data(ui);
    int w = dd->width_px, h = dd->height_px, n = 0;
    unsigned char *px = malloc((size_t)w * h * 4);
    cui_sw_render(g_sw, dd, px, w, h, w * 4, CUI_SW_RGBA);
    for (int i = 1; i < w * h; i++) if (memcmp(px + (size_t)i * 4, px, 3)) n++;
    free(px);
    return n;
}
static void test_georgian(void) {
    if (!have_file("segoeui.ttf")) { printf("  Georgian: skipped (no segoeui.ttf)\n"); return; }
    static const struct { const char *name, *text; bool must; } G[] = {
        { "Mkhedruli", "გამარჯობა საქართველო", true },
        { "Asomtavruli", "ႢႠႫႠႰႿႭႡႠ", true },
        { "Mtavruli", "ᲒᲐᲛᲐᲠᲯᲝᲑᲐ", true },
        { "Nuskhuri", "ⴂⴀⴋⴀⴐⴟⴍⴁⴀ", false },
    };
    cui_ctx *ui = new_ctx();
    cui_font_use_system_fallback(ui, true);
    for (int i = 0; i < 4; i++) {
        int ok = glyphs_ok(ui, CUI_FONT_BODY, G[i].text);
        if (G[i].must) CHECK(ok);
        else if (!ok) printf("  Georgian %s: no system font has it on this machine\n", G[i].name);
    }
    /* measuring: every prefix is wider than the one before it */
    const char *word = G[0].text;
    float last = 0;
    for (int b = 1; word[b - 1];) {
        while (word[b] && ((unsigned char)word[b] & 0xC0) == 0x80) b++;
        float w = cui_measure_text(ui, CUI_FONT_BODY, 14, word, b).width;
        CHECK(w > last);
        last = w;
        if (!word[b]) break;
        b++;
    }
    cui_destroy(ui);

    for (int area = 0; area < 2; area++) {
        g_area = area != 0;
        ui = new_ctx();
        cui_set_viewport(ui, 480, 160, 1);
        cui_font_use_system_fallback(ui, true);
        cui_platform_iface pf = { .set_text_input_rect = on_ime };
        cui_set_platform(ui, &pf);
        g_buf[0] = 0;
        field_frame(ui); field_frame(ui);
        CHECK(ui->edit != NULL);
        float xs[64];
        int n = 0;
        xs[n++] = g_ime.x;
        for (const char *p = word; *p && n < 64;) {
            char one[8];
            int len = cui__utf8_decode(p, (int)strlen(p), &(uint32_t){0});
            memcpy(one, p, (size_t)len); one[len] = 0;
            cui_input_text(ui, one);
            field_frame(ui); field_frame(ui);
            xs[n++] = g_ime.x;
            p += len;
        }
        CHECK(strcmp(g_buf, word) == 0);
        int mono = 1;
        for (int k = 1; k < n; k++) if (!(xs[k] > xs[k - 1])) mono = 0;
        CHECK(mono);
        if (!mono) printf("  Georgian %s: the caret did not move right with every letter\n", area ? "text area" : "field");
        /* Left walks back over the same places */
        int back = 1;
        for (int k = n - 2; k >= 0; k--) {
            cui_input_key(ui, CUI_KEY_LEFT, true, 0); field_frame(ui);
            cui_input_key(ui, CUI_KEY_LEFT, false, 0); field_frame(ui);
            if (g_ime.x < xs[k] - 0.5f || g_ime.x > xs[k] + 0.5f) back = 0;
        }
        CHECK(back);
        CHECK(frame_ink(ui) > 200);
        cui_destroy(ui);
    }

    /* a text area wraps a long Georgian line, and the markdown view draws a Georgian note */
    ui = new_ctx();
    cui_set_viewport(ui, 300, 240, 1);
    cui_font_use_system_fallback(ui, true);
    int h_wrap = 0, h_one = 0;
    for (int nowrap = 0; nowrap < 2; nowrap++) {
        for (int k = 0; k < 3; k++) {
            cui_begin_frame(ui, 1.0f / 60);
            cui_column(ui, .width = CUI_PX(200), .pad = 10)
                cui_text(ui, "გამარჯობა საქართველო, როგორ ხარ? ეს არის გრძელი ხაზი", .nowrap = nowrap != 0);
            cui_end_frame(ui);
        }
        const cui_draw_data *dd = cui_get_draw_data(ui);
        int w = dd->width_px, h = dd->height_px, top = h, bot = -1;
        unsigned char *px = malloc((size_t)w * h * 4);
        cui_sw_render(g_sw, dd, px, w, h, w * 4, CUI_SW_RGBA);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                if (memcmp(px + ((size_t)y * w + x) * 4, px, 3)) { if (y < top) top = y; bot = y; break; }
        free(px);
        if (nowrap) h_one = bot - top + 1; else h_wrap = bot - top + 1;
    }
    CHECK(h_one > 5 && h_wrap > h_one * 2);   /* the long line wraps to three or more lines */
    if (!(h_wrap > h_one * 2)) printf("  Georgian wrap: %d px tall wrapped, %d px on one line\n", h_wrap, h_one);
    int md_ink = 0, md_latin = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int k = 0; k < 3; k++) {
            cui_begin_frame(ui, 1.0f / 60);
            cui_column(ui, .width = CUI_FILL, .pad = 10)
                cui_markdown(ui, "md", pass ? "# სათაური\n\nგამარჯობა **მსოფლიო**, `კოდი`." : "#\n\n");
            cui_end_frame(ui);
        }
        if (pass) md_ink = frame_ink(ui); else md_latin = frame_ink(ui);
    }
    CHECK(md_ink > md_latin + 300);
    cui_destroy(ui);
}

/* The code editor is a grid of columns. A run with Georgian letters keeps the text after them on its columns (the caret,
 * the selection and the next token meet the letters): the X after nine letters is drawn where the X after nine dots is.
 * Latin text draws exactly as with the option off. Returns the rightmost column of ink and a hash of the pixels. */
static char g_ed[256];
static int editor_ink(cui_ctx *ui, const char *text, uint32_t *hash) {
    snprintf(g_ed, sizeof g_ed, "%s", text);
    for (int k = 0; k < 3; k++) {
        cui_begin_frame(ui, 1.0f / 60);
        cui_column(ui, .width = CUI_FILL, .pad = 10)
            cui_code_editor(ui, "ed", g_ed, sizeof g_ed, .lang = "text", .height = 60, .no_line_numbers = true, .read_only = true);
        cui_end_frame(ui);
    }
    const cui_draw_data *dd = cui_get_draw_data(ui);
    int w = dd->width_px, h = dd->height_px, right = -1;
    unsigned char *px = malloc((size_t)w * h * 4);
    cui_sw_render(g_sw, dd, px, w, h, w * 4, CUI_SW_RGBA);
    uint32_t hs = 2166136261u;
    for (int i = 0; i < w * h * 4; i++) hs = (hs ^ px[i]) * 16777619u;
    /* the text's ink: the rows of the first line, pixels that differ from the editor's background at its left edge */
    for (int y = 14; y < 34 && y < h; y++)
        for (int x = 20; x < w - 20; x++)
            if (memcmp(px + ((size_t)y * w + x) * 4, px + ((size_t)y * w + 14) * 4, 3)) { if (x > right) right = x; }
    free(px);
    if (hash) *hash = hs;
    return right;
}
static void test_editor_columns(void) {
    if (!have_file("segoeui.ttf")) { printf("  editor columns: skipped (no segoeui.ttf)\n"); return; }
    cui_ctx *ui = new_ctx();
    cui_set_viewport(ui, 480, 80, 1);
    uint32_t h_off = 0, h_on = 0;
    int lat_off = editor_ink(ui, "int main(void) { return 0; } // Hello", &h_off);
    cui_font_use_system_fallback(ui, true);
    int lat_on = editor_ink(ui, "int main(void) { return 0; } // Hello", &h_on);
    CHECK(lat_off == lat_on && h_off == h_on);                       /* Latin: the same pixels, option on or off */
    /* wide letters (მ ფ ჯ წ შ), ten of them, against ten dots */
    int dots = editor_ink(ui, "..........X", NULL);
    int geo = editor_ink(ui, "მმფფჯჯწწშშX", NULL);
    int geo2 = editor_ink(ui, "ab მმფფჯჯწწშშ cdX", NULL), dots2 = editor_ink(ui, "ab .......... cdX", NULL);
    CHECK(dots > 0 && geo > 0 && (geo >= dots - 1 && geo <= dots + 1));
    CHECK(geo2 >= dots2 - 1 && geo2 <= dots2 + 1);
    /* drawn as one run, the ten letters would take this much more or less than their ten columns */
    float run = cui_measure_text(ui, CUI_FONT_MONO, 13, "მმფფჯჯწწშშ", -1).width, cols = cui_measure_text(ui, CUI_FONT_MONO, 13, "..........", -1).width;
    printf("  editor: X ends at %d px after Georgian, %d px after dots (as one run the letters would be %+.1f px off)\n", geo, dots, run - cols);
    CHECK(run - cols > 3);   /* so the check above tells the two ways of drawing apart */
    cui_destroy(ui);
}

/* --shot: mixed scripts in the four text roles; Latin on the same lines for the baseline and the size */
static void shot(const char *path) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_LIGHT });
    cui_set_viewport(ui, 980, 760, 1);
    cui_set_reduced_motion(ui, true);
    cui_font_use_system_fallback(ui, true);
    static const char *lines[] = {
        "Hello Привет мир Γειά σου გამარჯობა Բարեւ",
        "Hello שלום עולם مرحبا بالعالم Hello",
        "Hello 中文 日本語 한국어 Hello",
        "Hello नमस्ते สวัสดี សួស្តី ሰላም Hello",
        "Hxgh Нxgh 中xgh Ωxgh  → ≠ ∑ € ₽ ™ №",
    };
    cui_font roles[4] = { CUI_FONT_BODY, CUI_FONT_MEDIUM, CUI_FONT_DISPLAY, CUI_FONT_MONO };
    static const char *names[4] = { "body 15", "medium 15", "display 28", "mono 15" };
    float sizes[4] = { 15, 15, 28, 15 };
    for (int k = 0; k < 4; k++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_column(ui, .pad = 16, .gap = 4) {
            for (int r = 0; r < 4; r++) {
                cui_text(ui, names[r], .size = 11, .color = CUI_RGB(0x808080));
                int n = r == 2 ? 3 : 5;
                for (int l = 0; l < n; l++) cui_text(ui, lines[l], .font = roles[r], .size = sizes[r], .nowrap = true);
            }
        }
        cui_end_frame(ui);
    }
    const cui_draw_data *dd = cui_get_draw_data(ui);
    unsigned char *px = malloc((size_t)dd->width_px * dd->height_px * 4);
    cui_sw_render(g_sw, dd, px, dd->width_px, dd->height_px, dd->width_px * 4, CUI_SW_RGBA);
    cui_write_png(path, px, dd->width_px, dd->height_px, dd->width_px * 4);
    free(px);
    cui_destroy(ui);
}

int main(int argc, char **argv) {
    g_sw = cui_sw_create();
    if (argc > 2 && !strcmp(argv[1], "--shot")) { shot(argv[2]); cui_sw_destroy(g_sw); return 0; }
    test_off_and_latin();
    test_scripts();
    test_app_fallback_first();
    test_midrun_load();
    test_load_family();
    test_georgian();
    test_editor_columns();
    cui_sw_destroy(g_sw);
    printf("test_sysfont: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
#endif
