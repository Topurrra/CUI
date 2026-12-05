/* test_editor_undo_group.c - cui_code_editor_undo_group: the edits of an open group, keys, typed text and
 * cui_code_editor_edit, over many frames, are ONE undo step (and one redo step); edits before and after it are steps
 * of their own; an editor that never opens a group undoes step by step as before. Buffer and document editors.
 * Headless: the software renderer. */
#include <cui/cui.h>
#include <cui/cui_render.h>

#include <stdio.h>
#include <string.h>

static int g_checks, g_failed;
#define CHECK_STR(a, b) do { g_checks++; const char *a_ = (a), *b_ = (b); if (strcmp(a_, b_)) { g_failed++; \
    printf("  FAIL %s:%d: %s\n    got      \"%s\"\n    expected \"%s\"\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

static cui_sw_renderer *g_sw;

typedef struct { char buf[4096]; cui_text_doc *doc; } ed;

static void run(cui_ctx *ui, ed *c, int frames) {
    for (int i = 0; i < frames; i++) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        cui_column(ui, .pad = 20) {
            cui_code_editor(ui, "ed", c->doc ? NULL : c->buf, c->doc ? 0 : sizeof c->buf, .doc = c->doc, .lang = "c",
                            .height = 300, .width = CUI_PX(600), .autofocus = true);
        }
        cui_end_frame(ui);
    }
}

static void key(cui_ctx *ui, ed *c, cui_key k, int mods) {
    cui_input_key(ui, k, true, mods);
    run(ui, c, 1);
    cui_input_key(ui, k, false, mods);
    cui_input_key(ui, CUI_KEY_NONE, false, 0);
    run(ui, c, 1);
}

static void type(cui_ctx *ui, ed *c, const char *s) { cui_input_text(ui, s); run(ui, c, 1); }

static const char *text(ed *c) {
    static char out[4096];
    if (!c->doc) return c->buf;
    int n = cui_text_doc_read(c->doc, 0, cui_text_doc_length(c->doc), out);
    out[n] = 0;
    return out;
}

/* a "replay" of typed text, an Enter, a line move-free edit and a delete, a few frames apart, inside a group (or not) */
static void replay(cui_ctx *ui, ed *c) {
    type(ui, c, "ab");
    run(ui, c, 90);   /* a pause that would end a typing step */
    key(ui, c, CUI_KEY_ENTER, 0);
    cui_code_editor_edit(ui, "ed", 0, 0, "X", -1, -1);
    run(ui, c, 3);
    type(ui, c, "cd");
    key(ui, c, CUI_KEY_BACKSPACE, 0);
    run(ui, c, 2);
}

static void t_group(bool doc) {
    ed c = { .doc = doc ? cui_text_doc_new("start", -1) : NULL };
    if (!doc) strcpy(c.buf, "start");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_DARK });
    run(ui, &c, 3);
    key(ui, &c, CUI_KEY_END, CUI_MOD_CTRL);
    type(ui, &c, "1");                      /* before the group: a step of its own */
    run(ui, &c, 90);
    cui_code_editor_undo_group(ui, "ed", true);
    replay(ui, &c);
    cui_code_editor_undo_group(ui, "ed", false);
    run(ui, &c, 2);
    char after[256], with9[260];
    snprintf(after, sizeof after, "%s", text(&c));
    snprintf(with9, sizeof with9, "%s9", after);
    key(ui, &c, CUI_KEY_END, CUI_MOD_CTRL);
    type(ui, &c, "9");                      /* after the group: another step */
    CHECK_STR(text(&c), with9);
    key(ui, &c, CUI_KEY_Z, CUI_MOD_CTRL);   /* the 9 */
    CHECK_STR(text(&c), after);
    key(ui, &c, CUI_KEY_Z, CUI_MOD_CTRL);   /* the whole replay at once */
    CHECK_STR(text(&c), "start1");
    key(ui, &c, CUI_KEY_Z, CUI_MOD_CTRL);   /* the 1 */
    CHECK_STR(text(&c), "start");
    key(ui, &c, CUI_KEY_Y, CUI_MOD_CTRL);
    key(ui, &c, CUI_KEY_Y, CUI_MOD_CTRL);   /* redo: the replay at once */
    CHECK_STR(text(&c), after);
    cui_destroy(ui);
    if (c.doc) cui_text_doc_free(c.doc);
}

static void t_plain(bool doc) {   /* no group: the same keys are several steps, as before */
    ed c = { .doc = doc ? cui_text_doc_new("start", -1) : NULL };
    if (!doc) strcpy(c.buf, "start");
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(g_sw), .theme = CUI_THEME_DARK });
    run(ui, &c, 3);
    key(ui, &c, CUI_KEY_END, CUI_MOD_CTRL);
    replay(ui, &c);
    char full[512];
    snprintf(full, sizeof full, "%s", text(&c));
    key(ui, &c, CUI_KEY_Z, CUI_MOD_CTRL);
    g_checks++;
    if (!strcmp(text(&c), "start")) { g_failed++; printf("  FAIL t_plain: one undo went all the way back\n"); }
    cui_destroy(ui);
    if (c.doc) cui_text_doc_free(c.doc);
}

int main(void) {
    g_sw = cui_sw_create();
    t_group(false);
    t_group(true);
    t_plain(false);
    t_plain(true);
    cui_sw_destroy(g_sw);
    printf("test_editor_undo_group: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
