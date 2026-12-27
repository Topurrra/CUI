/* Fonts and text: TrueType rasterization with stb_truetype, a glyph atlas
 * with subpixel positioning, kerning, font fallback (icons live in their own
 * font and work inside any string), measuring and word wrap. */
#include "cui_internal.h"

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wcast-qual"
#endif
#include "../third_party/stb_truetype.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#ifdef CUI__SHAPER
#include "cui_shape.h"
#endif
#ifdef CUI_TEXT_SHAPING
#include "cui_bidi.h"
/* left and advance are the pen box of the glyph in its line (points) (x adds the mark offset) and level its
 * bidi level (odd: a right-to-left run); the single-line field turns them into caret cells (cui__edit_line),
 * and cui_input_use_bidi reads them to place the caret. */
typedef struct { int font, id, start; float x, y, left, advance; uint8_t level; } cui_shaped_glyph;
typedef struct cui_shaped_line {
    struct cui_shaped_line *next;
    int start, end, font, count;
    float size, width;
    bool tabular;
    cui_shaped_glyph *glyphs;
} cui_shaped_line;
typedef struct cui_shaped_paragraph {
    struct cui_shaped_paragraph *next;
    char *text;
    int len, base, requested_base, count, line_count;
    int *offsets;
    cui_bidi_char *chars;
    cui_shaped_line *lines;
    cui_text_layout_line *wrap_lines;
    int wrap_count, wrap_font;
    float wrap_size, wrap_width;
    uint64_t used;   /* the frame that last asked for it: a paragraph used this frame is not evicted, the cache grows instead */
    int metrics_font;
    float metrics_size, preferred, minimum;
    bool metrics_valid, metrics_tabular;
} cui_shaped_paragraph;
static void cui__shape_lines_free(cui_ctx *ui, cui_shaped_paragraph *p) {
    while (p->lines) {
        cui_shaped_line *l = p->lines; p->lines = l->next;
        cui__free(ui, l->glyphs); cui__free(ui, l);
    }
    p->line_count = 0;
}
static void cui__shape_cache_clear(cui_ctx *ui) {
    while (ui->shape_cache) {
        cui_shaped_paragraph *p = ui->shape_cache; ui->shape_cache = p->next;
        cui__shape_lines_free(ui, p);
        cui__free(ui, p->wrap_lines);
        cui__free(ui, p->text); cui__free(ui, p->offsets); cui__free(ui, p->chars); cui__free(ui, p);
    }
    ui->shape_cache_count = 0;
}
#define CUI__SHAPE_CACHE_MAX 768   /* most paragraphs kept when one frame shows that many different right-to-left strings */
static cui_shaped_paragraph *cui__paragraph(cui_ctx *ui, const char *text, int len, int base) {
    cui_shaped_paragraph **link = &ui->shape_cache;
    while (*link) {
        cui_shaped_paragraph *p = *link;
        if (p->len == len && p->requested_base == base && !memcmp(p->text, text, (size_t)len)) {
            *link = p->next; p->next = ui->shape_cache; ui->shape_cache = p; p->used = ui->frame; return p;
        }
        link = &p->next;
    }
    /* Bound retained text; evict the least recently used paragraph. 64 are kept; when the least recently used one was used
     * in this very frame, the frame shows more right-to-left strings than that and would shape some of them again every
     * frame (a history panel, many tabs): the bound grows by half, up to CUI__SHAPE_CACHE_MAX. */
    if (ui->shape_cache_cap < 64) ui->shape_cache_cap = 64;
    if (ui->shape_cache_count >= ui->shape_cache_cap) {
        link = &ui->shape_cache;
        while ((*link)->next) link = &(*link)->next;
        if ((*link)->used == ui->frame && ui->shape_cache_cap < CUI__SHAPE_CACHE_MAX) {
            ui->shape_cache_cap += ui->shape_cache_cap / 2;
            if (ui->shape_cache_cap > CUI__SHAPE_CACHE_MAX) ui->shape_cache_cap = CUI__SHAPE_CACHE_MAX;
        }
    }
    if (ui->shape_cache_count >= ui->shape_cache_cap) {
        link = &ui->shape_cache;
        while ((*link)->next) link = &(*link)->next;
        cui_shaped_paragraph *p = *link; *link = NULL;
        cui__free(ui, p->wrap_lines);
        cui__shape_lines_free(ui, p); cui__free(ui, p->text); cui__free(ui, p->offsets);
        cui__free(ui, p->chars); cui__free(ui, p); ui->shape_cache_count--;
    }
    cui_shaped_paragraph *p = cui__alloc(ui, sizeof *p);
    if (!p) return NULL;
    memset(p, 0, sizeof *p);
    p->text = cui__alloc(ui, (size_t)len + 1);
    p->offsets = cui__alloc(ui, ((size_t)len + 1) * sizeof *p->offsets);
    p->chars = cui__alloc(ui, ((size_t)len + 1) * sizeof *p->chars);
    if (!p->text || !p->offsets || !p->chars) {
        cui__free(ui, p->text); cui__free(ui, p->offsets); cui__free(ui, p->chars); cui__free(ui, p); return NULL;
    }
    memcpy(p->text, text, (size_t)len); p->text[len] = 0;
    for (int at = 0; at < len;) {
        p->offsets[p->count] = at;
        at += cui__utf8_decode(text + at, len - at, &p->chars[p->count++].cp);
    }
    p->offsets[p->count] = len; p->len = len; p->requested_base = base; p->used = ui->frame;
    p->base = cui__bidi_paragraph(p->chars, p->count, base);
    p->next = ui->shape_cache; ui->shape_cache = p; ui->shape_cache_count++;
    return p;
}
#endif

#ifndef CUI_NO_DEFAULT_FONTS
#define CUI__EMBEDDED(n) extern const unsigned char n[]; extern const unsigned int n##_size, n##_packed;
CUI__EMBEDDED(cui_font_inter_regular)
CUI__EMBEDDED(cui_font_inter_medium)
CUI__EMBEDDED(cui_font_geist_medium)
CUI__EMBEDDED(cui_font_geist_mono)
CUI__EMBEDDED(cui_font_lucide)
#endif

struct cui_font_data {
    stbtt_fontinfo info;
    unsigned char *data;
    bool owned;
#ifdef CUI__SHAPER
    size_t data_size;
    cui_shape_font shaped;
    signed char ligs;                  /* cui_font_ligatures: 0 not looked at yet, 1 none, 2 some */
#endif
    float upem;
    float ascent, descent, line_gap;   /* em units (fractions of the font size) */
    float cap_height;
    bool is_icon;
    bool is_sys;                       /* a system font added by cui_sysfont.c: only its hook reaches it */
    int fallbacks[4];
    int fallback_count;
    int gi_ascii[128];
    float adv_ascii[128];              /* em units */
    float tab_adv;                     /* widest digit, em units */
    float *kern_ascii;                 /* 95*95, em units, lazily built */
};

/* The glyph atlas starts at 512 x 512 (256 KB, and as much again on the GPU) and doubles when
 * full, keeping every glyph where it is; it shrinks back when fewer glyphs are in use. */
#define CUI_ATLAS_MIN 512
#define CUI_ATLAS_MAX 4096

static cui_font_data *cui__fd(cui_ctx *ui, cui_font f) {
    if (f < 0 || f >= ui->font_count) return NULL;
    return &ui->fonts[f];
}

/* Public font ids: 0..4 are the roles (body, medium, display, mono, icons),
 * loaded fonts are 16 + index. Internally fonts are plain indices. */
#define CUI__USER_FONT_BASE 16
cui_font cui__resolve_font(cui_ctx *ui, cui_font f) {
    if (f >= 0 && f < 5) f = ui->roles[f];
    else if (f >= CUI__USER_FONT_BASE) f -= CUI__USER_FONT_BASE;
    else f = -1;
    if (f < 0 || f >= ui->font_count) f = ui->font_count > 0 ? 0 : -1;
    return f;
}

static void cui__font_prepare(cui_font_data *fd) {
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&fd->info, &asc, &desc, &gap);
    int ta, td, tg;
    if (stbtt_GetFontVMetricsOS2(&fd->info, &ta, &td, &tg)) { asc = ta; desc = td; gap = tg; }
    float em = 1.0f / stbtt_ScaleForMappingEmToPixels(&fd->info, 1.0f);
    fd->upem = em;
    fd->ascent = asc / em;
    fd->descent = desc / em;
    fd->line_gap = gap / em;
    int x0, y0, x1, y1;
    int gH = stbtt_FindGlyphIndex(&fd->info, 'H');
    if (gH && stbtt_GetGlyphBox(&fd->info, gH, &x0, &y0, &x1, &y1)) fd->cap_height = y1 / em;
    else fd->cap_height = fd->ascent * 0.72f;
    fd->tab_adv = 0;
    for (int c = 0; c < 128; c++) {
        int gi = stbtt_FindGlyphIndex(&fd->info, c);
        fd->gi_ascii[c] = gi;
        int adv, lsb;
        stbtt_GetGlyphHMetrics(&fd->info, gi, &adv, &lsb);
        fd->adv_ascii[c] = gi ? adv / em : 0;
        if (c >= '0' && c <= '9' && fd->adv_ascii[c] > fd->tab_adv) fd->tab_adv = fd->adv_ascii[c];
    }
}

/* Adds the font `face` of data (a collection has several) and returns its internal index, or -1.
 * `sys` marks a system font that the system fallback adds in the middle of a lookup: the array of
 * fonts is never moved then (the caller reserved room) and the layout caches stay, since nothing
 * cached can hold a glyph of a font that was not loaded yet. */
int cui__font_add(cui_ctx *ui, const void *data, size_t size, bool copy, int face, bool sys) {
    if (!data || size < 12) return -1;
    if (sys && ui->font_count >= ui->font_cap) return -1;
    if (!sys && (ui->sysfont || ui->scriptfont)) cui__fonts_reserve(ui, 32);   /* keep room for the system fonts (they are added where the array must not move) */
    unsigned char *bytes = (unsigned char *)data;
    if (copy) {
        bytes = cui__alloc(ui, size);
        memcpy(bytes, data, size);
    }
    stbtt_fontinfo info;
    int off = stbtt_GetFontOffsetForIndex(bytes, face);
    if (off < 0 || !stbtt_InitFont(&info, bytes, off)) {
        if (copy) cui__free(ui, bytes);
        return -1;
    }
#ifdef CUI_TEXT_SHAPING
    if (!sys) cui__shape_cache_clear(ui);
#endif
    CUI__GROW(ui, ui->fonts, ui->font_count, ui->font_cap, 1);
    cui_font_data *fd = &ui->fonts[ui->font_count];
    memset(fd, 0, sizeof *fd);
    fd->info = info;
    fd->data = bytes;
#ifdef CUI__SHAPER
    fd->data_size = size;
    cui__shape_font_init(&fd->shaped, bytes, size, off);
#endif
    fd->owned = copy;
    fd->is_sys = sys;
    cui__font_prepare(fd);
    return ui->font_count++;
}

cui_font cui_font_load_memory(cui_ctx *ui, const void *data, size_t size, bool copy) {
    int i = cui__font_add(ui, data, size, copy, 0, false);
    return i < 0 ? -1 : CUI__USER_FONT_BASE + i;
}

/* Room for n more fonts without the array moving (see cui__font_add). */
bool cui__fonts_reserve(cui_ctx *ui, int n) {
    if (ui->font_count + n <= ui->font_cap) return true;
    int cap = ui->font_count + n;
    cui_font_data *p = cui__realloc(ui, ui->fonts, sizeof *p * (size_t)cap);
    if (!p) return false;
    ui->fonts = p; ui->font_cap = cap;
    return true;
}

/* Fonts or fallbacks changed in a way the caches cannot know. */
void cui__fonts_changed(cui_ctx *ui) {
#ifdef CUI_TEXT_SHAPING
    cui__shape_cache_clear(ui);
#endif
    ui->settle_frames = CUI_MAX(ui->settle_frames, 2);
    ui->animating = true;
}

cui_font cui_font_load_file(cui_ctx *ui, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return -1; }
    unsigned char *buf = cui__alloc(ui, (size_t)n);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { cui__free(ui, buf); return -1; }
    cui_font id = cui_font_load_memory(ui, buf, (size_t)n, false);
    if (id < 0) { cui__free(ui, buf); return -1; }
    ui->fonts[id - CUI__USER_FONT_BASE].owned = true;
    return id;
}

void cui_font_set_role(cui_ctx *ui, cui_font role, cui_font font) {
    if (role < 0 || role >= 5) return;
    int real = cui__resolve_font(ui, font);
    if (real < 0) return;
#ifdef CUI_TEXT_SHAPING
    if (ui->roles[role] != real) cui__shape_cache_clear(ui);
#endif
    ui->roles[role] = real;
    ui->fonts[real].is_icon = role == CUI_FONT_ICONS;
}

cui_font cui_font_get_role(cui_ctx *ui, cui_font role) {
    if (!ui || role < 0 || role >= 5 || ui->roles[role] < 0) return -1;
    return CUI__USER_FONT_BASE + ui->roles[role];
}

/* For cui_obel.c: the font's data (made with cui__alloc) is freed with the context. */
void cui__font_own(cui_ctx *ui, cui_font f) {
    if (f >= CUI__USER_FONT_BASE && f - CUI__USER_FONT_BASE < ui->font_count) ui->fonts[f - CUI__USER_FONT_BASE].owned = true;
}

/* For cui_font_load_system (cui_sysfont.c): a font face of mapped or copied data, as a public id; -1 when it is not a font. */
cui_font cui__font_load_face(cui_ctx *ui, const void *data, size_t size, bool copy, int face) {
    int i = cui__font_add(ui, data, size, copy, face, false);
    return i < 0 ? -1 : CUI__USER_FONT_BASE + i;
}

void cui_font_add_fallback(cui_ctx *ui, cui_font font, cui_font fallback) {
    cui_font_data *fd = cui__fd(ui, cui__resolve_font(ui, font));
    int fb = cui__resolve_font(ui, fallback);
    if (!fd || fd->fallback_count >= 4 || fb < 0) return;
#ifdef CUI_TEXT_SHAPING
    cui__shape_cache_clear(ui);
#endif
    fd->fallbacks[fd->fallback_count++] = fb;
}

/* The built-in fonts have Latin glyphs only, so CJK text needs a face the system
 * already has. Reading one costs a few milliseconds at startup and the face's
 * memory (17 to 20 MB for the faces below), which an app that never draws CJK
 * should not pay, so this runs only when the app asks for it: through
 * cui_ctx_desc.load_system_cjk, or by calling this. */
cui_font cui_font_add_system_fallback(cui_ctx *ui) {
    cui_font cjk = -1;
    if (ui->font_count == 0) return -1;   /* no fonts of the roles to fall back from */
#if defined(_WIN32)
    /* Windows can be installed anywhere, so the directory comes from %WINDIR%;
     * C:/Windows is only the fallback for a process that has no environment. */
    const char *dir = getenv("WINDIR");
    static const char *const files[] = { "msyh.ttc", "msyh.ttf", "simhei.ttf", "simsun.ttc" };
    char path[512];
    if (!dir || !*dir) dir = "C:/Windows";
    for (int i = 0; i < (int)(sizeof files / sizeof files[0]) && cjk < 0; i++) {
        snprintf(path, sizeof path, "%s/Fonts/%s", dir, files[i]);
        cjk = cui_font_load_file(ui, path);
    }
#elif defined(__APPLE__)
    static const char *const paths[] = {
        "/System/Library/Fonts/PingFang.ttc",
        "/System/Library/Fonts/STHeiti Light.ttc",
        "/Library/Fonts/Arial Unicode.ttf",
    };
    for (int i = 0; i < (int)(sizeof paths / sizeof paths[0]) && cjk < 0; i++)
        cjk = cui_font_load_file(ui, paths[i]);
#elif defined(__wasm__) || defined(__EMSCRIPTEN__) || defined(CUI_NO_FILESYSTEM)
    /* no system font files to read here, as for the emoji font */
#else
    static const char *const paths[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",   /* Debian, Ubuntu, Fedora */
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",        /* Arch */
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",           /* Debian fonts-wqy-microhei */
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",             /* Debian fonts-wqy-zenhei */
        "/usr/share/fonts/truetype/arphic/uming.ttc",
    };
    for (int i = 0; i < (int)(sizeof paths / sizeof paths[0]) && cjk < 0; i++)
        cjk = cui_font_load_file(ui, paths[i]);
#endif
    if (cjk < 0) return -1;
    static const cui_font roles[] = { CUI_FONT_BODY, CUI_FONT_MEDIUM, CUI_FONT_DISPLAY, CUI_FONT_MONO };
    for (int i = 0; i < (int)(sizeof roles / sizeof roles[0]); i++)
        cui_font_add_fallback(ui, roles[i], cjk);
    return cjk;
}

void cui__fonts_init(cui_ctx *ui, bool defaults) {
    for (int i = 0; i < 4096; i++) ui->glyph_buckets[i] = -1;
    ui->atlas_w = ui->atlas_h = CUI_ATLAS_MIN;
    ui->atlas = cui__alloc(ui, (size_t)ui->atlas_w * (size_t)ui->atlas_h);
    memset(ui->atlas, 0, (size_t)ui->atlas_w * (size_t)ui->atlas_h);
    ui->pack_x = 1; ui->pack_y = 1; ui->pack_row_h = 0;
    for (int i = 0; i < 5; i++) ui->roles[i] = -1;
#ifndef CUI_NO_DEFAULT_FONTS
    if (defaults) {
        const unsigned char *data[5] = { cui_font_inter_regular, cui_font_inter_medium, cui_font_geist_medium,
                                         cui_font_geist_mono, cui_font_lucide };
        unsigned int size[5] = { cui_font_inter_regular_size, cui_font_inter_medium_size, cui_font_geist_medium_size,
                                 cui_font_geist_mono_size, cui_font_lucide_size };
        unsigned int packed[5] = { cui_font_inter_regular_packed, cui_font_inter_medium_packed, cui_font_geist_medium_packed,
                                   cui_font_geist_mono_packed, cui_font_lucide_packed };
        for (int i = 0; i < 5; i++) {
            /* the embedded fonts are compressed; unpack each into a buffer the font owns */
            unsigned char *buf = cui__alloc(ui, size[i]);
            cui_font f = -1;
            if (cui__inflate(data[i], packed[i], buf, size[i]) == size[i])
                f = cui_font_load_memory(ui, buf, size[i], false);
            if (f >= 0) ui->fonts[f - CUI__USER_FONT_BASE].owned = true;
            else cui__free(ui, buf);
            ui->roles[i] = f >= 0 ? f - CUI__USER_FONT_BASE : -1;
        }
        if (ui->roles[4] >= 0) ui->fonts[ui->roles[4]].is_icon = true;
        /* Geist and Geist Mono fall back to Inter for characters they lack */
        cui_font_add_fallback(ui, CUI_FONT_DISPLAY, CUI_FONT_MEDIUM);
        cui_font_add_fallback(ui, CUI_FONT_MONO, CUI_FONT_BODY);
    }
#else
    (void)defaults;
#endif
}

#ifdef CUI__SHAPER
static void cui__cells_free(cui_ctx *ui);
#endif

void cui__fonts_shutdown(cui_ctx *ui) {
#ifdef CUI_TEXT_SHAPING
    cui__shape_cache_clear(ui);
#endif
#ifdef CUI__SHAPER
    cui__cells_free(ui);
#endif
    for (int i = 0; i < ui->font_count; i++) {
        if (ui->fonts[i].owned) cui__free(ui, ui->fonts[i].data);
        cui__free(ui, ui->fonts[i].kern_ascii);
    }
    cui__free(ui, ui->fonts);
    cui__free(ui, ui->glyphs);
    cui__free(ui, ui->atlas);
    if (ui->atlas_tex && ui->renderer.texture_destroy) ui->renderer.texture_destroy(ui->renderer.user, ui->atlas_tex);
    ui->atlas_tex = 0;
}

/* ---- outlines for color layer emoji fonts (cui_emoji.c) ---- */

struct cui__tt { stbtt_fontinfo info; };
cui__tt *cui__tt_open(cui_ctx *ui, const unsigned char *data, int offset) {
    cui__tt *t = cui__alloc(ui, sizeof *t);
    if (!t) return NULL;
    if (!stbtt_InitFont(&t->info, data, offset)) { cui__free(ui, t); return NULL; }
    return t;
}
void cui__tt_vmetrics(cui__tt *t, int *ascent, int *descent) { int gap; stbtt_GetFontVMetrics(&t->info, ascent, descent, &gap); }
bool cui__tt_box(cui__tt *t, int gid, float scale, int *x0, int *y0, int *x1, int *y1) {
    stbtt_GetGlyphBitmapBox(&t->info, gid, scale, scale, x0, y0, x1, y1);
    return *x1 > *x0 && *y1 > *y0;
}
void cui__tt_render(cui__tt *t, int gid, float scale, unsigned char *out, int w, int h, int stride) {
    stbtt_MakeGlyphBitmap(&t->info, out, w, h, stride, scale, scale, gid);
}

/* ---- glyph lookup with fallback ---- */

static int cui__glyph_index(cui_font_data *fd, uint32_t cp) {
    if (cp < 128) return fd->gi_ascii[cp];
    return stbtt_FindGlyphIndex(&fd->info, (int)cp);
}

static void cui__find_glyph(cui_ctx *ui, cui_font font, uint32_t cp, cui_font *out_font, int *out_gi) {
    cui_font_data *fd = cui__fd(ui, font);
    if (!fd) { *out_font = -1; *out_gi = 0; return; }
    int gi = cui__glyph_index(fd, cp);
    if (gi || cp == ' ') { *out_font = font; *out_gi = gi; return; }
    for (int i = 0; i < fd->fallback_count; i++) {
        cui_font_data *f2 = cui__fd(ui, fd->fallbacks[i]);
        int g2 = f2 ? cui__glyph_index(f2, cp) : 0;
        if (g2) { *out_font = fd->fallbacks[i]; *out_gi = g2; return; }
    }
    cui_font icons = ui->roles[CUI_FONT_ICONS];
    if (icons >= 0 && icons != font && cp >= 0xE000 && cp <= 0xF8FF) {
        int g2 = cui__glyph_index(&ui->fonts[icons], cp);
        if (g2) { *out_font = icons; *out_gi = g2; return; }
    }
    for (int i = 0; i < ui->font_count; i++) {
        if (i == font || ui->fonts[i].is_icon || ui->fonts[i].is_sys) continue;
        int g2 = cui__glyph_index(&ui->fonts[i], cp);
        if (g2) { *out_font = i; *out_gi = g2; return; }
    }
    /* last, the system fonts by script (cui_font_use_system_fallback); the hook is reached only
     * for a character nothing else has, and it remembers what it found */
    if (ui->sysfont_hook && !fd->is_icon && !fd->is_sys) {
        int g2 = 0;
        int sf = ui->sysfont_hook(ui, 0, font, cp, &g2);
        if (sf >= 0 && g2) { *out_font = sf; *out_gi = g2; return; }
    }
    /* then the script fonts the host fetches (cui_font_script_*): asks for the font once, answers when it is here */
    if (ui->scriptfont_hook && !fd->is_icon && !fd->is_sys) {
        int g2 = 0;
        int sf = ui->scriptfont_hook(ui, 0, font, cp, &g2);
        if (sf >= 0 && g2) { *out_font = sf; *out_gi = g2; return; }
    }
    *out_font = font;
    *out_gi = 0;
}

/* The glyph a font draws for cp, with fallbacks and system fonts; 0 for none. For the system fallback and tests. */
int cui__font_glyph(cui_ctx *ui, cui_font font, uint32_t cp, cui_font *out_font) {
    cui_font f; int gi;
    cui__find_glyph(ui, cui__resolve_font(ui, font), cp, &f, &gi);
    if (out_font) *out_font = f;
    return gi;
}

/* The glyph index of cp in font index f itself, no fallbacks; 0 for none. */
int cui__font_own_glyph(cui_ctx *ui, cui_font f, uint32_t cp) {
    cui_font_data *fd = cui__fd(ui, f);
    return fd ? cui__glyph_index(fd, cp) : 0;
}

/* Effective em size of a glyph from font gf when the text asked for font f. */
static float cui__glyph_size(cui_ctx *ui, cui_font f, cui_font gf, float size) {
    if (gf != f && ui->fonts[gf].is_icon) return size * 1.15f;
    return size;
}

static float cui__advance_em(cui_font_data *fd, int gi, uint32_t cp) {
    if (cp < 128 && fd->gi_ascii[cp] == gi) return fd->adv_ascii[cp];
    int adv, lsb;
    stbtt_GetGlyphHMetrics(&fd->info, gi, &adv, &lsb);
    return adv / fd->upem;
}

/* The ink of cp's glyph (with fallbacks) from the pen, in points: left and right edge; false when no font has it or it
 * draws nothing. For the terminal, which centres combining marks over their cell. */
bool cui__glyph_ink(cui_ctx *ui, cui_font font, float size, uint32_t cp, float *x0, float *x1) {
    cui_font f; int gi;
    font = cui__resolve_font(ui, font);
    cui__find_glyph(ui, font, cp, &f, &gi);
    cui_font_data *fd = gi ? cui__fd(ui, f) : NULL;
    int a, b, c, d;
    if (!fd || !stbtt_GetGlyphBox(&fd->info, gi, &a, &b, &c, &d) || c <= a) return false;
    float s = cui__glyph_size(ui, font, f, size) / fd->upem;
    *x0 = (float)a * s; *x1 = (float)c * s;
    return true;
}

static float cui__kern_em(cui_ctx *ui, cui_font_data *fd, uint32_t a, uint32_t b, int ga, int gb) {
    if (fd->is_icon) return 0;
    if (a >= 32 && a < 127 && b >= 32 && b < 127) {
        if (!fd->kern_ascii) {
            fd->kern_ascii = cui__alloc(ui, sizeof(float) * 95 * 95);
            for (int i = 0; i < 95; i++)
                for (int j = 0; j < 95; j++) {
                    int g1 = fd->gi_ascii[i + 32], g2 = fd->gi_ascii[j + 32];
                    fd->kern_ascii[i * 95 + j] = (g1 && g2) ? stbtt_GetGlyphKernAdvance(&fd->info, g1, g2) / fd->upem : 0;
                }
        }
        return fd->kern_ascii[(a - 32) * 95 + (b - 32)];
    }
    return stbtt_GetGlyphKernAdvance(&fd->info, ga, gb) / fd->upem;
}

/* Iterates glyphs with their pen positions (points). */
typedef struct {
    cui_ctx *ui;
    cui_font font;
    float size;
    bool tabular;
    const char *s;
    int len, pos;
    float x;
    uint32_t prev_cp;
    int prev_gi;
    cui_font prev_font;
    /* current glyph */
    uint32_t cp;
    int gi;
    cui_font gfont;
    float gx;        /* pen x of this glyph (points) */
    float gsize;     /* em size used to rasterize */
    float adv;       /* advance (points) */
    float center_off;/* tabular centering offset */
    int start, end;  /* byte range */
    float track;     /* extra advance per glyph (points) */
    bool emoji;      /* a color emoji from the emoji font, start to end */
    char chip[4];    /* with emoji: not from the font but these letters in a small chip (cui_emoji_text_style), chip_n of them */
    int chip_n;
} cui__glyph_iter;

/* emoji in text: the advance and the drawn square, in em */
#define CUI__EMOJI_ADV 1.22f
#define CUI__EMOJI_SIDE 1.1f
/* the chip of a flag or keycap the emoji font lacks: letters this big, in a box this much wider than they are */
#define CUI__CHIP_TEXT 0.62f
#define CUI__CHIP_PAD 0.5f

void cui_emoji_text_style(cui_ctx *ui, float scale, bool chips) {
    if (!ui) return;
    ui->emoji_text_scale = scale > 0.5f && scale < 3.0f ? scale : 0;
    ui->emoji_text_chips = chips;
}

/* the square an emoji is drawn in, and the advance it takes, for text of this size */
static float cui__emoji_side(const cui_ctx *ui, float size) {
    return size * CUI__EMOJI_SIDE * (ui->emoji_text_scale > 0 ? ui->emoji_text_scale : 1.0f);
}

static float cui__text_width_raw(cui_ctx *ui, cui_font font, float size, const char *text, int len, bool tabular);

/* A flag (two regional indicators) or a keycap (0-9 # * then FE0F? 20E3) at s that the emoji font could not draw: its
 * letters in chip[], and the bytes it takes (0: not one). A lone regional indicator is its letter. */
static int cui__emoji_chip(const char *s, int len, char chip[4], int *nchip) {
    uint32_t c;
    int k = cui__utf8_decode(s, len, &c);
    if (c >= 0x1F1E6 && c <= 0x1F1FF) {
        chip[0] = (char)('A' + (c - 0x1F1E6));
        *nchip = 1;
        uint32_t c2;
        int k2 = k < len ? cui__utf8_decode(s + k, len - k, &c2) : 0;
        if (k2 && c2 >= 0x1F1E6 && c2 <= 0x1F1FF) { chip[1] = (char)('A' + (c2 - 0x1F1E6)); *nchip = 2; k += k2; }
        return k;
    }
    if ((c >= '0' && c <= '9') || c == '#' || c == '*') {
        uint32_t c2;
        int k2 = k < len ? cui__utf8_decode(s + k, len - k, &c2) : 0, at = k;
        if (k2 && c2 == 0xFE0F) { at += k2; k2 = at < len ? cui__utf8_decode(s + at, len - at, &c2) : 0; }
        if (k2 && c2 == 0x20E3) { chip[0] = (char)c; *nchip = 1; return at + k2; }
    }
    return 0;
}

/* a variation selector FE0F or a keycap 20E3 follows: the emoji font may draw the pair */
static bool cui__emoji_follows(const char *s, int n) {
    const unsigned char *u = (const unsigned char *)s;
    return n >= 3 && ((u[0] == 0xEF && u[1] == 0xB8 && u[2] == 0x8F) || (u[0] == 0xE2 && u[1] == 0x83 && u[2] == 0xA3));
}

static void cui__iter_init(cui__glyph_iter *it, cui_ctx *ui, cui_font font, float size, const char *s, int len, bool tab) {
    memset(it, 0, sizeof *it);
    it->ui = ui; it->font = font; it->size = size; it->s = s; it->len = len; it->tabular = tab;
    it->prev_font = -1;
    it->track = size * (-0.0223f + 0.185f * expf(-0.1745f * size));
}

static bool cui__iter_next(cui__glyph_iter *it) {
    if (it->pos >= it->len) return false;
    cui_ctx *ui = it->ui;
    uint32_t cp;
    int n = cui__utf8_decode(it->s + it->pos, it->len - it->pos, &cp);
    it->start = it->pos;
    it->end = it->pos + n;
    it->pos += n;
    cui_font gf; int gi;
    cui__find_glyph(ui, it->font, cp, &gf, &gi);
    bool chipped = ui->emoji_text_chips && ui->emoji_text && (cp >= 0x1F1E6 ? cp <= 0x1F1FF : (cp >= '0' && cp <= '9') || cp == '#' || cp == '*');
    if (gf < 0 && !chipped) return false;
    it->emoji = false;
    it->chip_n = 0;
    if (ui->emoji_text && cp > ' ' && (!gi || (gf < 0 && chipped) || cui__emoji_follows(it->s + it->pos, it->len - it->pos))) {
        /* a flag is always a chip: the emoji font of Windows has glyphs for flags that draw nothing */
        int m = chipped && cp >= 0x1F1E6 ? 0 : ui->emoji_text(ui, it->s + it->start, it->len - it->start, NULL, 0);
        float adv = 0;
        if (m > 0) {
            adv = cui__emoji_side(ui, it->size) + it->size * (CUI__EMOJI_ADV - CUI__EMOJI_SIDE);
        } else if (chipped && (m = cui__emoji_chip(it->s + it->start, it->len - it->start, it->chip, &it->chip_n)) > 0) {
            float ls = it->size * CUI__CHIP_TEXT;
            adv = cui__text_width_raw(ui, it->font, ls, it->chip, it->chip_n, false) + ls * CUI__CHIP_PAD + it->size * (CUI__EMOJI_ADV - CUI__EMOJI_SIDE);
        }
        if (m > 0) {
            it->end = it->pos = it->start + m;
            it->emoji = true;
            it->cp = cp; it->gi = 0; it->gfont = it->font; it->gsize = it->size; it->center_off = 0;
            it->gx = it->x;
            it->adv = adv;
            it->x += it->adv;
            it->prev_cp = cp; it->prev_gi = 0; it->prev_font = it->font;
            return true;
        }
    }
    if (gf < 0) return false;
    cui_font_data *fd = &ui->fonts[gf];
    float gs = cui__glyph_size(ui, it->font, gf, it->size);
    /* tabular figures sit in fixed cells: no kerning against a digit, or "3:18" and "3:42" would differ in width */
    bool tab_pair = it->tabular && ((cp >= '0' && cp <= '9') || (it->prev_cp >= '0' && it->prev_cp <= '9'));
    if (it->prev_font == gf && it->prev_gi && gi && !tab_pair) it->x += cui__kern_em(ui, fd, it->prev_cp, cp, it->prev_gi, gi) * gs;
    float adv = cui__advance_em(fd, gi, cp) * gs;
    it->center_off = 0;
    if (it->tabular && cp >= '0' && cp <= '9' && fd->tab_adv > 0) {
        float ta = fd->tab_adv * gs;
        it->center_off = (ta - adv) * 0.5f;
        adv = ta;
    }
    /* optical tracking: a touch looser when small, tighter as text grows */
    if (!fd->is_icon) { adv += it->track; it->center_off += it->track * 0.5f; }
    it->cp = cp; it->gi = gi; it->gfont = gf; it->gsize = gs;
    it->gx = it->x;
    it->adv = adv;
    it->x += adv;
    it->prev_cp = cp; it->prev_gi = gi; it->prev_font = gf;
    return true;
}

#ifdef CUI_TEXT_SHAPING
bool cui__text_has_rtl(const char *text, int len) {
    for (int p = 0; p < len;) {
        unsigned char c = (unsigned char)text[p];
        if (c < 0x80u) { p++; continue; }
        uint32_t cp;
        p += cui__utf8_decode(text + p, len - p, &cp);
        /* ZWJ alone (no Arabic or Hebrew) joins emoji, which need no shaping */
        if ((cp >= 0x590 && cp <= 0x8ff) || (cp >= 0xfb1d && cp <= 0xfdff) ||
            (cp >= 0xfe70 && cp <= 0xfeff) || (cp >= 0x200c && cp <= 0x200f && cp != 0x200d) ||
            (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069)) return true;
    }
    return false;
}

bool cui__text_needs_shaping(cui_ctx *ui, const char *text, int len) {
    if (ui->text_unshaped) return false;
    if (ui->text_paragraph) return true;
    return cui__text_has_rtl(text, len);
}

static float cui__shape_run(cui_ctx *ui, cui_font font, float size, const char *text, int len,
                             bool tabular, bool draw, float x, float y, cui_color color, float max_x, float *advances);
#endif

static float cui__text_width_raw(cui_ctx *ui, cui_font font, float size, const char *text, int len, bool tabular) {
    if (font < 0 || !text) return 0;
    if (len < 0) len = (int)strlen(text);
#ifdef CUI_TEXT_SHAPING
    if (cui__text_needs_shaping(ui, text, len)) {
        float maxw = 0;
        for (int start = 0; start <= len;) {
            int end = start;
            while (end < len && text[end] != '\n') end++;
            float w = cui__shape_run(ui, font, size, text + start, end - start, tabular, false, 0, 0, (cui_color){0}, 1e30f, NULL);
            maxw = CUI_MAX(maxw, w);
            start = end + 1;
        }
        return maxw;
    }
#endif
    cui__glyph_iter it;
    cui__iter_init(&it, ui, font, size, text, len, tabular);
    /* A measured label needs only advances. Reuse the font's existing ASCII
     * tables after warmup. Restart on the general path for fallback glyphs,
     * newlines, emoji sequences, tabular figures and other scripts. */
    cui_font_data *fd = cui__fd(ui, font);
    if (!tabular && fd && fd->kern_ascii && !fd->is_icon) {
        float width = 0;
        int prev = 0;
        for (int p = 0; p < len; ++p) {
            int c = (unsigned char)text[p];
            if (c < 32 || c > 126 || !fd->gi_ascii[c]) goto general;
            if (prev) width += fd->kern_ascii[(prev - 32) * 95 + c - 32] * size;
            width += fd->adv_ascii[c] * size + it.track;
            prev = c;
        }
        return CUI_MAX(0.0f, width);
    }
general:;
    float maxw = 0;
    while (cui__iter_next(&it)) {
        if (it.cp == '\n') { maxw = CUI_MAX(maxw, it.gx); it.x = 0; it.prev_gi = 0; }
    }
    return CUI_MAX(maxw, it.x);
}

float cui__text_width(cui_ctx *ui, cui_font font, float size, const char *text, int len, bool tabular) {
    return cui__text_width_raw(ui, cui__resolve_font(ui, font), size, text, len, tabular);
}

float cui__font_line_height(cui_ctx *ui, cui_font font, float size) {
    font = cui__resolve_font(ui, font);
    cui_font_data *fd = cui__fd(ui, font);
    if (!fd) return size;
    if (fd->is_icon) return size;
    return (fd->ascent - fd->descent) * size;
}

float cui__font_ascent(cui_ctx *ui, cui_font font, float size) {
    font = cui__resolve_font(ui, font);
    cui_font_data *fd = cui__fd(ui, font);
    return fd ? fd->ascent * size : size;
}

cui_text_metrics cui_measure_text(cui_ctx *ui, cui_font font, float size, const char *text, int len) {
    cui_text_metrics m;
    font = cui__resolve_font(ui, font);
    cui_font_data *fd = cui__fd(ui, font);
    if (len < 0 && text) len = (int)strlen(text);
    m.width = cui__text_width_raw(ui, font, size, text, len, false);
    m.ascent = fd ? fd->ascent * size : size;
    m.descent = fd ? fd->descent * size : 0;
    m.line_height = size * 1.45f;
    int lines = 1;
    for (int i = 0; text && i < len; i++) if (text[i] == '\n') lines++;
    m.height = m.line_height * (float)lines;
    return m;
}

int cui__text_hit(cui_ctx *ui, cui_font font, float size, const char *text, int len, float x) {
    font = cui__resolve_font(ui, font);
    if (font < 0 || x <= 0) return 0;
    cui__glyph_iter it;
    cui__iter_init(&it, ui, font, size, text, len, false);
    while (cui__iter_next(&it)) {
        if (x < it.gx + it.adv * 0.5f) return it.start;
    }
    return len;
}

/* ---- word wrap ---- */

static bool cui__is_space(uint32_t c) { return c == ' ' || c == '\t'; }

static int cui__text_wrap_greedy(cui_ctx *ui, cui_font font, float size, const char *text, int len, float width,
                                 cui_text_layout_line *lines, int max_lines) {
    font = cui__resolve_font(ui, font);
    if (font < 0) return 0;
    int count = 0;
    int line_start = 0;
    float line_w = 0;
    int last_break = -1;        /* byte index of the last space in line */
    float width_at_break = 0;
    cui__glyph_iter it;
    cui__iter_init(&it, ui, font, size, text, len, false);
    float base_x = 0;
#define CUI__EMIT(s, e, w) do { if (count < max_lines && lines) { lines[count].start = (s); lines[count].end = (e); lines[count].width = (w); } count++; } while (0)
    while (cui__iter_next(&it)) {
        if (it.cp == '\n') {
            CUI__EMIT(line_start, it.start, it.gx - base_x);
            line_start = it.end; base_x = it.x; last_break = -1; it.prev_gi = 0;
            continue;
        }
        float right = it.gx + it.adv - base_x;
        if (cui__is_space(it.cp)) {
            last_break = it.start;
            width_at_break = it.gx - base_x;
            continue;
        }
        if (right > width + 0.01f && it.start > line_start) {
            if (last_break > line_start) {
                CUI__EMIT(line_start, last_break, width_at_break);
                /* restart after the space(s) */
                int p = last_break;
                while (p < len && (text[p] == ' ' || text[p] == '\t')) p++;
                line_start = p;
                /* recompute base: measure from line_start to current glyph start */
                base_x = it.gx - cui__text_width_raw(ui, font, size, text + line_start, it.start - line_start, false);
            } else {
                /* break inside a long word */
                CUI__EMIT(line_start, it.start, it.gx - base_x);
                line_start = it.start;
                base_x = it.gx;
            }
            last_break = -1;
        }
        line_w = it.x - base_x;
    }
    (void)line_w;
    /* last line, trimmed of trailing spaces */
    int e = len;
    while (e > line_start && (text[e - 1] == ' ' || text[e - 1] == '\t')) e--;
    CUI__EMIT(line_start, e, cui__text_width_raw(ui, font, size, text + line_start, e - line_start, false));
#undef CUI__EMIT
    return count;
}

static bool cui__span_has_space(const char *text, int s, int e) {
    for (int i = s; i < e; i++) if (text[i] == ' ' || text[i] == '\t') return true;
    return false;
}
static int cui__span_spaces(const char *text, int s, int e) {
    int n = 0;
    for (int i = s; i < e; i++) n += text[i] == ' ';
    return n;
}

/* Greedy wrapping, then a "pretty" pass: when the last line would be a single
 * word under a line of three or more, wrap a little narrower so a second word
 * comes down with it. The line count never changes, so neither does the height. */
int cui__text_wrap(cui_ctx *ui, cui_font font, float size, const char *text, int len, float width,
                   cui_text_layout_line *lines, int max_lines) {
#ifdef CUI_TEXT_SHAPING
    if (cui__text_needs_shaping(ui, text, len)) {
        font = cui__resolve_font(ui, font);
        if (font < 0) return 0;
        cui_direction direction = ui->text_direction ? ui->text_direction : ui->direction;
        int requested = direction == CUI_DIRECTION_RTL ? 1 : direction == CUI_DIRECTION_LTR ? 0 : -1;
        cui_shaped_paragraph *p = cui__paragraph(ui, text, len, requested);
        if (p && p->wrap_lines && p->wrap_font == font && p->wrap_size == size && p->wrap_width == width) {
            if (lines && max_lines > 0)
                memcpy(lines, p->wrap_lines, (size_t)CUI_MIN(max_lines, p->wrap_count) * sizeof *lines);
            return p->wrap_count;
        }
        const char *saved = ui->text_paragraph;
        int saved_len = ui->text_paragraph_len;
        ui->text_paragraph = text; ui->text_paragraph_len = len;
        /* Shape each paragraph once to locate breaks; verify complete lines below. */
        float *advances = cui__alloc(ui, ((size_t)len + 1) * sizeof *advances);
        if (advances) {
            memset(advances, 0, ((size_t)len + 1) * sizeof *advances);
            for (int a = 0; a <= len;) {
                int b = a;
                while (b < len && text[b] != '\n') b++;
                cui__shape_run(ui, font, size, text + a, b - a, false, false, 0, 0, (cui_color){0}, 1e30f, advances + a);
                a = b + 1;
            }
            for (int a = 1; a <= len; a++) advances[a] += advances[a - 1];
        }
        int n = 0, start = 0;
        for (;;) {
            int end = start, best = start, next = start, first_end = start;
            float best_width = 0;
            while (end < len && text[end] != '\n') {
                while (end < len && text[end] != ' ' && text[end] != '\t' && text[end] != '\n') end++;
                if (first_end == start) first_end = end;
                float w = advances ? advances[end] - advances[start] :
                    cui__shape_run(ui, font, size, text + start, end - start, false, false, 0, 0, (cui_color){0}, 1e30f, NULL);
                if (w > width + 0.01f && best > start) break;
                best = end; best_width = w;
                next = end;
                while (next < len && (text[next] == ' ' || text[next] == '\t')) next++;
                if (next == len || text[next] == '\n') break;
                end = next;
            }
            /* Joining, kerning and bidi can change at a break. Use exact line widths. */
            for (;;) {
                best_width = cui__shape_run(ui, font, size, text + start, best - start, false, false, 0, 0, (cui_color){0}, 1e30f, NULL);
                if (best_width > width + 0.01f && best > first_end) {
                    while (best > start && text[best - 1] != ' ' && text[best - 1] != '\t') best--;
                    while (best > start && (text[best - 1] == ' ' || text[best - 1] == '\t')) best--;
                    continue;
                }
                next = best;
                while (next < len && (text[next] == ' ' || text[next] == '\t')) next++;
                end = next;
                while (end < len && text[end] != ' ' && text[end] != '\t' && text[end] != '\n') end++;
                if (end == next || best_width > width + 0.01f) break;
                float w = cui__shape_run(ui, font, size, text + start, end - start, false, false, 0, 0, (cui_color){0}, 1e30f, NULL);
                if (w > width + 0.01f) break;
                best = end;
            }
            if (lines && n < max_lines) lines[n] = (cui_text_layout_line){start, best, best_width};
            n++;
            if (next == len) break;
            start = next;
            if (text[start] == '\n') start++;
        }
        cui__free(ui, advances);
        ui->text_paragraph = saved; ui->text_paragraph_len = saved_len;
        /* Retain completed breaks, so next frame never remeasures wrap candidates. */
        if (lines && n <= max_lines) {
            p = cui__paragraph(ui, text, len, requested);
            cui_text_layout_line *copy = p ? cui__alloc(ui, (size_t)n * sizeof *copy) : NULL;
            if (copy) {
                memcpy(copy, lines, (size_t)n * sizeof *copy);
                cui__free(ui, p->wrap_lines); p->wrap_lines = copy;
                p->wrap_count = n; p->wrap_font = font; p->wrap_size = size; p->wrap_width = width;
            }
        }
        return n;
    }
#endif
    enum { CAP = 96 };
    cui_text_layout_line tmp[CAP];
    int n = cui__text_wrap_greedy(ui, font, size, text, len, width, tmp, CAP);
    bool orphan = false;
    if (n >= 2 && n <= CAP) {
        const cui_text_layout_line *a = &tmp[n - 2], *b = &tmp[n - 1];
        bool same_paragraph = true;
        for (int i = a->end; i < b->start; i++) if (text[i] == '\n') { same_paragraph = false; break; }
        orphan = same_paragraph && b->end > b->start && !cui__span_has_space(text, b->start, b->end) && cui__span_spaces(text, a->start, a->end) >= 2;
    }
    /* headings balance their lines: the narrowest width that keeps the same
     * number of lines, so a title breaks into even halves, not a full line
     * and a stub */
    if (size >= 20 && n >= 2 && n <= 4) {
        bool para = true;
        for (int i = 0; i < len; i++) if (text[i] == '\n') { para = false; break; }
        if (para) {
            cui_text_layout_line alt[CAP];
            float lo = width * 0.5f, hi = width, best = width;
            for (int k = 0; k < 9; k++) {
                float mid = (lo + hi) * 0.5f;
                if (cui__text_wrap_greedy(ui, font, size, text, len, mid, alt, CAP) == n) { best = mid; hi = mid; }
                else lo = mid;
            }
            if (best < width) {
                int m = cui__text_wrap_greedy(ui, font, size, text, len, best + 0.5f, alt, CAP);
                if (m == n) {
                    if (lines) for (int i = 0; i < m && i < max_lines; i++) lines[i] = alt[i];
                    return m;
                }
            }
        }
    }
    if (orphan) {
        cui_text_layout_line alt[CAP];
        for (int k = 1; k <= 10; k++) {
            float w = width * (1.0f - 0.03f * (float)k);
            int m = cui__text_wrap_greedy(ui, font, size, text, len, w, alt, CAP);
            if (m != n) break;   /* would add a line: keep the original */
            if (cui__span_has_space(text, alt[m - 1].start, alt[m - 1].end)) {
                if (lines) for (int i = 0; i < m && i < max_lines; i++) lines[i] = alt[i];
                return m;
            }
        }
    }
    if (lines) for (int i = 0; i < n && i < max_lines && i < CAP; i++) lines[i] = tmp[i];
    if (n > CAP && lines) return cui__text_wrap_greedy(ui, font, size, text, len, width, lines, max_lines);
    return n;
}

float cui__text_min_width(cui_ctx *ui, cui_font font, float size, const char *text, int len) {
    /* Keep bidi context only for words that already need shaping. */
#ifdef CUI_TEXT_SHAPING
    const char *saved = ui->text_paragraph;
    int saved_len = ui->text_paragraph_len;
#endif
    font = cui__resolve_font(ui, font);
    float best = 0;
    int ws = 0;
    for (int i = 0; i <= len; i++) {
        if (i == len || text[i] == ' ' || text[i] == '\n' || text[i] == '\t') {
            if (i > ws) {
#ifdef CUI_TEXT_SHAPING
                ui->text_paragraph = NULL;
                if (cui__text_needs_shaping(ui, text + ws, i - ws)) {
                    ui->text_paragraph = text; ui->text_paragraph_len = len;
                }
#endif
                float w = cui__text_width_raw(ui, font, size, text + ws, i - ws, false);
                if (w > best) best = w;
            }
            ws = i + 1;
        }
    }
#ifdef CUI_TEXT_SHAPING
    ui->text_paragraph = saved; ui->text_paragraph_len = saved_len;
#endif
    return best;
}

#ifdef CUI_TEXT_SHAPING
void cui__text_intrinsics(cui_ctx *ui, cui_font font, float size, const char *text, int len,
                           bool tabular, float *preferred, float *minimum) {
    int resolved = cui__resolve_font(ui, font);
    cui_direction direction = ui->text_direction ? ui->text_direction : ui->direction;
    int requested = direction == CUI_DIRECTION_RTL ? 1 : direction == CUI_DIRECTION_LTR ? 0 : -1;
    cui_shaped_paragraph *p = cui__paragraph(ui, text, len, requested);
    if (p && p->metrics_valid && p->metrics_font == resolved && p->metrics_size == size && p->metrics_tabular == tabular) {
        *preferred = p->preferred; *minimum = p->minimum; return;
    }
    const char *saved = ui->text_paragraph;
    int saved_len = ui->text_paragraph_len;
    ui->text_paragraph = text; ui->text_paragraph_len = len;
    *preferred = cui__text_width_raw(ui, resolved, size, text, len, tabular);
    *minimum = cui__text_min_width(ui, font, size, text, len);
    ui->text_paragraph = saved; ui->text_paragraph_len = saved_len;
    p = cui__paragraph(ui, text, len, requested);
    if (p) {
        p->metrics_valid = true; p->metrics_font = resolved; p->metrics_size = size; p->metrics_tabular = tabular;
        p->preferred = *preferred; p->minimum = *minimum;
    }
}
#endif

/* ---- atlas ---- */

static uint8_t cui__gamma_lut[256];
static bool cui__gamma_ready;

static void cui__atlas_grow(cui_ctx *ui) {
    int nw = ui->atlas_w * 2, nh = ui->atlas_h * 2;
    uint8_t *na = cui__alloc(ui, (size_t)nw * (size_t)nh);
    memset(na, 0, (size_t)nw * (size_t)nh);
    for (int y = 0; y < ui->atlas_h; y++) memcpy(na + (size_t)y * (size_t)nw, ui->atlas + (size_t)y * (size_t)ui->atlas_w, (size_t)ui->atlas_w);
    cui__free(ui, ui->atlas);
    ui->atlas = na;
    /* glyph uvs are computed from atlas size at draw time, so cached glyphs stay valid */
    ui->atlas_w = nw; ui->atlas_h = nh;
    ui->atlas_dirty = true;
    ui->dirty_x0 = 0; ui->dirty_y0 = 0; ui->dirty_x1 = nw; ui->dirty_y1 = nh;
}

static bool cui__atlas_pack(cui_ctx *ui, int w, int h, int *ox, int *oy) {
    for (;;) {
        if (ui->pack_x + w + 1 > ui->atlas_w) { ui->pack_x = 1; ui->pack_y += ui->pack_row_h + 1; ui->pack_row_h = 0; }
        if (ui->pack_x + w + 1 > ui->atlas_w) {   /* wider than a whole row: grow, or it would spill past the row end */
            if (ui->atlas_w >= CUI_ATLAS_MAX) return false;
            cui__atlas_grow(ui);
            continue;
        }
        if (ui->pack_y + h + 1 <= ui->atlas_h) break;
        if (ui->atlas_w >= CUI_ATLAS_MAX) return false;
        cui__atlas_grow(ui);
    }
    *ox = ui->pack_x; *oy = ui->pack_y;
    ui->pack_x += w + 1;
    if (h > ui->pack_row_h) ui->pack_row_h = h;
    return true;
}

static cui_glyph *cui__glyph_get(cui_ctx *ui, cui_font font, int gi, float px_size, int subpx) {
    uint16_t sq = (uint16_t)CUI_MIN(65535.0f, px_size * 4.0f + 0.5f);
    uint32_t key[3] = { (uint32_t)gi, (uint32_t)font | ((uint32_t)sq << 16), (uint32_t)subpx };
    uint32_t h = cui__hash(key, sizeof key, 77) & 4095;
    for (int i = ui->glyph_buckets[h]; i >= 0; i = ui->glyphs[i].next) {
        cui_glyph *g = &ui->glyphs[i];
        if (g->key_cp == (uint32_t)gi && g->font == font && g->size_q == sq && g->subpx == subpx) { g->stamp = (uint32_t)ui->frame; return g; }
    }
    if (!cui__gamma_ready) {
        for (int i = 0; i < 256; i++) cui__gamma_lut[i] = (uint8_t)(powf(i / 255.0f, 0.82f) * 255.0f + 0.5f);
        cui__gamma_ready = true;
    }
    cui_font_data *fd = &ui->fonts[font];
    float scale = stbtt_ScaleForMappingEmToPixels(&fd->info, sq / 4.0f);
    float shift = subpx / 3.0f;
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBoxSubpixel(&fd->info, gi, scale, scale, shift, 0, &x0, &y0, &x1, &y1);
    int w = x1 - x0, hgt = y1 - y0;
    if (w > CUI_ATLAS_MAX - 2 || hgt > CUI_ATLAS_MAX - 2) return NULL;   /* can never fit, so no atlas reset either */
    int ax = 0, ay = 0;
    if (w > 0 && hgt > 0) {
        if (!cui__atlas_pack(ui, w, hgt, &ax, &ay)) { ui->atlas_reset_pending = true; return NULL; }
        uint8_t *dst = ui->atlas + (size_t)ay * (size_t)ui->atlas_w + (size_t)ax;
        stbtt_MakeGlyphBitmapSubpixel(&fd->info, dst, w, hgt, ui->atlas_w, scale, scale, shift, 0, gi);
        if (!fd->is_icon) {
            for (int y = 0; y < hgt; y++) {
                uint8_t *row = dst + (size_t)y * (size_t)ui->atlas_w;
                for (int x = 0; x < w; x++) row[x] = cui__gamma_lut[row[x]];
            }
        }
        if (!ui->atlas_dirty) { ui->dirty_x0 = ax; ui->dirty_y0 = ay; ui->dirty_x1 = ax + w; ui->dirty_y1 = ay + hgt; }
        else {
            ui->dirty_x0 = CUI_MIN(ui->dirty_x0, ax); ui->dirty_y0 = CUI_MIN(ui->dirty_y0, ay);
            ui->dirty_x1 = CUI_MAX(ui->dirty_x1, ax + w); ui->dirty_y1 = CUI_MAX(ui->dirty_y1, ay + hgt);
        }
        ui->atlas_dirty = true;
    }
    CUI__GROW(ui, ui->glyphs, ui->glyph_count, ui->glyph_cap, 1);
    cui_glyph *g = &ui->glyphs[ui->glyph_count];
    g->key_cp = (uint32_t)gi; g->font = (uint16_t)font; g->size_q = sq; g->subpx = (uint8_t)subpx; g->stamp = (uint32_t)ui->frame;
    g->x0 = (int16_t)x0; g->y0 = (int16_t)y0; g->w = (uint16_t)CUI_MAX(w, 0); g->h = (uint16_t)CUI_MAX(hgt, 0);
    g->ax = (uint16_t)ax; g->ay = (uint16_t)ay;
    g->next = ui->glyph_buckets[h];
    ui->glyph_buckets[h] = ui->glyph_count;
    return &ui->glyphs[ui->glyph_count++];
}

/* The atlas grows when it fills up, and the glyphs of sizes no longer shown
 * (after a zoom, a change of display scale, a page that is gone) would keep it
 * big. Every few seconds, before anything is drawn, the glyphs drawn in the
 * last five seconds move into the smallest atlas they fill no more than half
 * of, and the rest are dropped; they are drawn again if they come back. */
#define CUI__ATLAS_KEEP 300   /* frames */
typedef struct { uint16_t h; int i; } cui__glyph_ord;
static int cui__glyph_ord_cmp(const void *a, const void *b) {
    const cui__glyph_ord *x = a, *y = b;
    return x->h != y->h ? (int)y->h - (int)x->h : x->i - y->i;
}
static void cui__atlas_compact(cui_ctx *ui) {
    uint32_t now = (uint32_t)ui->frame;
    size_t area = 0;
    int live = 0, maxw = 0;
    for (int i = 0; i < ui->glyph_count; i++) {
        cui_glyph *g = &ui->glyphs[i];
        if (now - g->stamp > CUI__ATLAS_KEEP) continue;
        area += (size_t)(g->w + 1) * (size_t)(g->h + 1);
        if (g->w > maxw) maxw = g->w;
        live++;
    }
    int nw = ui->atlas_w;
    while (nw > CUI_ATLAS_MIN && area * 2 <= (size_t)(nw / 2) * (size_t)(nw / 2)) nw /= 2;
    while (nw < maxw + 2) nw *= 2;   /* the widest glyph kept must fit in a row */
    if (nw >= ui->atlas_w) return;
    cui__glyph_ord *ord = cui__alloc(ui, sizeof *ord * (size_t)CUI_MAX(live, 1));
    cui_glyph *ng = cui__alloc(ui, sizeof *ng * (size_t)CUI_MAX(live, 1));
    uint8_t *na = cui__alloc(ui, (size_t)nw * (size_t)nw);
    if (!ord || !ng || !na) { cui__free(ui, ord); cui__free(ui, ng); cui__free(ui, na); return; }
    int n = 0;
    for (int i = 0; i < ui->glyph_count; i++)
        if (now - ui->glyphs[i].stamp <= CUI__ATLAS_KEEP) ord[n++] = (cui__glyph_ord){ ui->glyphs[i].h, i };
    qsort(ord, (size_t)n, sizeof *ord, cui__glyph_ord_cmp);   /* tall first: shelves waste less */
    memset(na, 0, (size_t)nw * (size_t)nw);
    int px = 1, py = 1, row = 0;
    for (int k = 0; k < n; k++) {
        cui_glyph g = ui->glyphs[ord[k].i];
        if (g.w > 0 && g.h > 0) {
            if (px + g.w + 1 > nw) { px = 1; py += row + 1; row = 0; }
            if (py + g.h + 1 > nw) { cui__free(ui, ord); cui__free(ui, ng); cui__free(ui, na); return; }   /* does not fit after all */
            for (int y = 0; y < g.h; y++)
                memcpy(na + (size_t)(py + y) * (size_t)nw + (size_t)px, ui->atlas + (size_t)(g.ay + y) * (size_t)ui->atlas_w + g.ax, g.w);
            g.ax = (uint16_t)px; g.ay = (uint16_t)py;
            px += g.w + 1;
            if (g.h > row) row = g.h;
        }
        ng[k] = g;
    }
    cui__free(ui, ord);
    cui__free(ui, ui->glyphs);
    cui__free(ui, ui->atlas);
    ui->glyphs = ng; ui->glyph_count = n; ui->glyph_cap = CUI_MAX(n, 1);
    ui->atlas = na; ui->atlas_w = ui->atlas_h = nw;
    ui->pack_x = px; ui->pack_y = py; ui->pack_row_h = row;
    for (int i = 0; i < 4096; i++) ui->glyph_buckets[i] = -1;
    for (int i = 0; i < n; i++) {
        cui_glyph *g = &ui->glyphs[i];
        uint32_t key[3] = { g->key_cp, (uint32_t)g->font | ((uint32_t)g->size_q << 16), (uint32_t)g->subpx };
        uint32_t h = cui__hash(key, sizeof key, 77) & 4095;
        g->next = ui->glyph_buckets[h];
        ui->glyph_buckets[h] = i;
    }
    ui->atlas_dirty = true;
    ui->dirty_x0 = 0; ui->dirty_y0 = 0; ui->dirty_x1 = nw; ui->dirty_y1 = nw;
}

void cui__fonts_begin_frame(cui_ctx *ui) {
    if (!ui->atlas_reset_pending && ui->atlas_w > CUI_ATLAS_MIN && ui->frame - ui->atlas_check_frame >= CUI__ATLAS_KEEP) {
        ui->atlas_check_frame = ui->frame;
        cui__atlas_compact(ui);
    }
    if (!ui->atlas_reset_pending) return;
    ui->atlas_reset_pending = false;
    ui->glyph_count = 0;
    for (int i = 0; i < 4096; i++) ui->glyph_buckets[i] = -1;
    memset(ui->atlas, 0, (size_t)ui->atlas_w * (size_t)ui->atlas_h);
    ui->pack_x = 1; ui->pack_y = 1; ui->pack_row_h = 0;
    ui->atlas_dirty = true;
    ui->dirty_x0 = 0; ui->dirty_y0 = 0; ui->dirty_x1 = ui->atlas_w; ui->dirty_y1 = ui->atlas_h;
    ui->settle_frames = CUI_MAX(ui->settle_frames, 1);
}

void cui__fonts_upload(cui_ctx *ui) {
    cui_renderer_iface *r = &ui->renderer;
    if (!r->texture_create) return;
    if (ui->atlas_tex && (ui->atlas_tex_w != ui->atlas_w || ui->atlas_tex_h != ui->atlas_h)) {
        if (r->texture_destroy) r->texture_destroy(r->user, ui->atlas_tex);
        ui->atlas_tex = 0;
    }
    if (!ui->atlas_tex) {
        ui->atlas_tex = r->texture_create(r->user, ui->atlas_w, ui->atlas_h, CUI_TEXTURE_R8, ui->atlas);
        ui->atlas_tex_w = ui->atlas_w; ui->atlas_tex_h = ui->atlas_h;
        ui->atlas_dirty = false;
        return;
    }
    if (ui->atlas_dirty && r->texture_update) {
        int x0 = ui->dirty_x0, y0 = ui->dirty_y0;
        int w = ui->dirty_x1 - x0, h = ui->dirty_y1 - y0;
        /* A wrapped shelf can make a handful of new glyphs span the atlas.
         * The final shelf ends at pack_x. Upload it separately only when
         * skipping a substantial empty tail. A full reset starts at y = 0. */
        int split = ui->pack_y, tail = ui->dirty_y1 - split;
        if (y0 > 0 && split > y0 && tail > 0 && ui->pack_x > x0 &&
            (ui->dirty_x1 - ui->pack_x) * tail >= 4096) {
            r->texture_update(r->user, ui->atlas_tex, x0, y0, w, split - y0,
                              ui->atlas + (size_t)y0 * ui->atlas_w + x0, ui->atlas_w);
            y0 = split;
            h = tail;
            w = ui->pack_x - x0;
        }
        if (w > 0 && h > 0)
            r->texture_update(r->user, ui->atlas_tex, x0, y0, w, h, ui->atlas + (size_t)y0 * (size_t)ui->atlas_w + (size_t)x0, ui->atlas_w);
    }
    ui->atlas_dirty = false;
}

#ifdef CUI_TEXT_SHAPING
/* Script boundaries needed by the supported Arabic, Hebrew and Latin runs.
 * shortcut: other scripts use latn; extend script data with their shaping support. */
static uint32_t cui__shape_script(uint32_t cp) {
    if ((cp >= 0x600 && cp <= 0x8ff) || (cp >= 0xfb50 && cp <= 0xfdff) ||
        (cp >= 0xfe70 && cp <= 0xfeff)) return 0x61726162;
    if ((cp >= 0x590 && cp <= 0x5ff) || (cp >= 0xfb1d && cp <= 0xfb4f)) return 0x68656272;
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
        (cp >= 0xc0 && cp <= 0x2af)) return 0x6c61746e;
    return 0;
}

/* The shaped line of text (visual order, cached in its paragraph); NULL when it cannot be built (out of memory). */
static cui_shaped_line *cui__shape_line(cui_ctx *ui, cui_font font, float size, const char *text, int len, bool tabular) {
    const char *paragraph = text;
    int plen = len, line_start = 0;
    if (ui->text_paragraph && (uintptr_t)text >= (uintptr_t)ui->text_paragraph &&
        (uintptr_t)text + len <= (uintptr_t)ui->text_paragraph + ui->text_paragraph_len) {
        paragraph = ui->text_paragraph; plen = ui->text_paragraph_len;
        line_start = (int)(text - paragraph);
        int ps = line_start, pe = line_start + len;
        while (ps > 0 && paragraph[ps - 1] != '\n') ps--;
        while (pe < plen && paragraph[pe] != '\n') pe++;
        paragraph += ps; plen = pe - ps; line_start -= ps;
    }
    cui_direction direction = ui->text_direction ? ui->text_direction : ui->direction;
    int requested = direction == CUI_DIRECTION_RTL ? 1 : direction == CUI_DIRECTION_LTR ? 0 : -1;
    cui_shaped_paragraph *p = cui__paragraph(ui, paragraph, plen, requested);
    if (!p) return NULL;
    cui_shaped_line *cached = p->lines;
    while (cached && !(cached->start == line_start && cached->end == line_start + len &&
        cached->font == font && cached->size == size && cached->tabular == tabular)) cached = cached->next;
    if (cached) return cached;
    if (p->line_count == 128) cui__shape_lines_free(ui, p);
    cached = cui__alloc(ui, sizeof *cached);
    if (!cached) return NULL;
    *cached = (cui_shaped_line){0};
    cached->start = line_start; cached->end = line_start + len;
    cached->font = font; cached->size = size; cached->tabular = tabular;
    cui_bidi_char *chars = p->chars;
    int *offsets = p->offsets;
    int first_char = 0, count = 0;
    while (first_char < p->count && offsets[first_char] < line_start) first_char++;
    while (first_char + count < p->count && offsets[first_char + count] < line_start + len) count++;
    int *order = cui__alloc(ui, ((size_t)count + 1) * sizeof *order);
    uint8_t *levels = cui__alloc(ui, (size_t)count + 1);
    if (!order || !levels) { cui__free(ui, order); cui__free(ui, levels); cui__free(ui, cached); return NULL; }
    cui__bidi_line(chars, first_char, count, p->base, order, levels);
    text = paragraph;
    typedef cui_shaped_glyph shaped_glyph;
    typedef struct { int first, count; float width; } shaped_span;
    shaped_glyph *glyphs = NULL;
    shaped_span *spans = NULL;
    int glyph_count = 0, glyph_cap = 0, span_count = 0, span_cap = 0;
    float pen = 0;
    int result_cap = 0;
    for (int b = 0; b < count;) {
        int first = order[b], last = first;
        bool rtl = (levels[first - first_char] & 1) != 0;
        int step = rtl ? -1 : 1;
        b++;
        while (b < count && levels[order[b] - first_char] == levels[first - first_char] && order[b] == last + step)
            last = order[b++];
        int run_first = CUI_MIN(first, last), run_last = CUI_MAX(first, last) + 1;
        glyph_count = span_count = 0;
        for (int si = run_first; si < run_last;) {
            uint32_t tag = 0;
            int se = si;
            for (; se < run_last; se++) {
                uint32_t next = cui__shape_script(chars[se].cp);
                if (tag && next && tag != next) break;
                if (next) tag = next;
            }
            if (!tag) tag = 0x6c61746e; /* latn */
            int start = offsets[si], end = offsets[se];
            si = se;
            while (start < end) {
                uint32_t cp;
                cui_font gf; int gi;
                cui__utf8_decode(text + start, end - start, &cp);
                cui__find_glyph(ui, font, cp, &gf, &gi);
                int cap = (end - start) * 4 + 16, input_count = 0, at = start;
                cui_shape_glyph *input = cui__alloc(ui, (size_t)cap * sizeof *input);
                if (!input) break;
                while (at < end) {
                    int bytes = cui__utf8_decode(text + at, end - at, &cp);
                    cui_font cf; int cg;
                    cui__find_glyph(ui, font, cp, &cf, &cg);
                    bool control = cp >= 0x200b && cp <= 0x200f;
                    if (input_count && !control && cf != gf) break;
                    uint32_t mirror = cui__bidi_mirror(cp, rtl);
                    input[input_count++] = (cui_shape_glyph){ mirror ? mirror : cp, 0, at, 0, 0, 0, 0, 0, 0 };
                    at += bytes;
                }
                input_count = cui__shape(&ui->fonts[gf].shaped, input, input_count, cap, tag, rtl, tabular);
                CUI__GROW(ui, spans, span_count, span_cap, 1);
                shaped_span *span = &spans[span_count++];
                *span = (shaped_span){ glyph_count, 0, 0 };
                float em = size / ui->fonts[gf].upem;
                for (int k = 0; k < input_count; k++) {
                    cui_shape_glyph *g = &input[k];
                    CUI__GROW(ui, glyphs, glyph_count, glyph_cap, 1);
                    glyphs[glyph_count++] = (shaped_glyph){ gf, g->id, g->cluster,
                        span->width + g->x * em, g->y * em, span->width, g->advance * em,
                        levels[first - first_char] };
                    span->width += g->advance * em;
                    span->count++;
                }
                cui__free(ui, input);
                start = at;
            }
        }
        /* Script/font spans are logical; UBA orders the directional runs. */
        for (int i = 0; i < span_count; i++) {
            shaped_span *span = &spans[rtl ? span_count - 1 - i : i];
            for (int j = 0; j < span->count; j++) {
                CUI__GROW(ui, cached->glyphs, cached->count, result_cap, 1);
                cui_shaped_glyph g = glyphs[span->first + j];
                g.x += pen; g.left += pen; g.start -= line_start;
                cached->glyphs[cached->count++] = g;
            }
            pen += span->width;
        }
    }
    cui__free(ui, glyphs);
    cui__free(ui, spans);
    cui__free(ui, order); cui__free(ui, levels);
    cached->width = pen; cached->next = p->lines; p->lines = cached; p->line_count++;
    return cached;
}

static float cui__shape_run(cui_ctx *ui, cui_font font, float size, const char *text, int len,
                             bool tabular, bool draw, float x, float y, cui_color color, float max_x, float *advances) {
    cui_shaped_line *cached = cui__shape_line(ui, font, size, text, len, tabular);
    if (!cached) return 0;
    if (advances) for (int j = 0; j < cached->count; j++)
        advances[cached->glyphs[j].start + 1] += cached->glyphs[j].advance;
    if (draw) {
        cui_font_data *base = &ui->fonts[font];
        float scale = ui->scale;
        float baseline = roundf((y + base->ascent * size) * scale);
        for (int j = 0; j < cached->count; j++) {
            cui_shaped_glyph *sg = &cached->glyphs[j];
            float gx = sg->x;
            if (!sg->id || x + gx > max_x) continue;
            float px = (x + gx) * scale, fl = floorf(px);
            int subpx = CUI_MIN(2, (int)((px - fl) * 3));
            float gy = baseline - sg->y * scale;
            cui_color gc = color;
            if (ui->text_fx) {
                float dy = 0;
                gc = ui->text_fx(ui, ui->text_fx_data, ui->text_fx_base + sg->start,
                    x + gx, ui->text_fx_line_y, &dy, color);
                gy += roundf(dy * scale);
            }
            cui_glyph *g = cui__glyph_get(ui, sg->font, sg->id, size * scale, subpx);
            if (g && g->w && gc.a) {
                float iw = 1.0f / ui->atlas_w, ih = 1.0f / ui->atlas_h;
                float qx = fl + g->x0, qy = gy + g->y0;
                cui__draw_glyph_quad(ui, qx, qy, qx + g->w, qy + g->h,
                    g->ax * iw, g->ay * ih, (g->ax + g->w) * iw, (g->ay + g->h) * ih, gc);
            }
        }
    }
    return cached->width;
}

/* ---- one line of a text field in reading order (cui_input_use_bidi) ----
 * The field's text is one left-to-right paragraph, shaped like a label. A cluster is the glyphs of one
 * logical character range [start, end) (a ligature covers several characters); its caret positions run
 * from its leading edge (right in a right-to-left run) to its trailing edge, a ligature's inner offsets
 * spread evenly across it. A caret takes the trailing edge of the character before it. */
typedef struct { float l, r; int start, end; bool rtl; } cui__bidi_cluster;

typedef struct { cui_direction dir; bool unshaped; const char *para; int para_len; } cui__bidi_saved;
/* a text area line (cui__ta_ctx) is shaped inside its paragraph, with the paragraph's base direction; anything else as one
 * left-to-right paragraph by itself */
static cui__bidi_saved cui__bidi_enter_as(cui_ctx *ui, bool in_paragraph) {
    cui__bidi_saved s = { ui->text_direction, ui->text_unshaped, ui->text_paragraph, ui->text_paragraph_len };
    ui->text_unshaped = false;
    if (in_paragraph && ui->bidi_para) {
        ui->text_direction = ui->bidi_para_dir ? CUI_DIRECTION_RTL : CUI_DIRECTION_LTR;
        ui->text_paragraph = ui->bidi_para; ui->text_paragraph_len = ui->bidi_para_len;
    } else {
        ui->text_direction = CUI_DIRECTION_LTR; ui->text_paragraph = NULL;
    }
    return s;
}
static cui__bidi_saved cui__bidi_enter(cui_ctx *ui) { return cui__bidi_enter_as(ui, true); }
static void cui__bidi_leave(cui_ctx *ui, cui__bidi_saved s) {
    ui->text_direction = s.dir; ui->text_unshaped = s.unshaped; ui->text_paragraph = s.para; ui->text_paragraph_len = s.para_len;
}

bool cui__bidi_wanted(cui_ctx *ui, const char *text, int len) {
    if (!ui->input_bidi || !text || len <= 0) return false;
    cui__bidi_saved s = cui__bidi_enter_as(ui, false);
    bool want = cui__text_needs_shaping(ui, text, len);
    cui__bidi_leave(ui, s);
    return want;
}

/* ---- text areas as paragraphs (cui_input_use_paragraphs) ---- */

void cui__ta_ctx(cui_ctx *ui, const cui__ta_line *t) {
    ui->bidi_para = t->para; ui->bidi_para_len = t->plen; ui->bidi_para_dir = t->dir;
}
void cui__ta_ctx_end(cui_ctx *ui) { ui->bidi_para = NULL; ui->bidi_para_len = 0; ui->bidi_para_dir = 0; }

/* the first strong character decides, looking at most 4 KB in; none found: left to right */
static int cui__para_first_strong(const char *p, int len) {
    for (int at = 0; at < len && at < 4096;) {
        uint32_t cp;
        at += cui__utf8_decode(p + at, len - at, &cp);
        int d = cui__bidi_strong_direction(cp);
        if (d >= 0) return d;
    }
    return 0;
}

void cui__ta_line_info(cui_ctx *ui, cui_font font, float size, const char *buf, int len, int ls, int le, int field_dir, float area_w, cui__ta_line *out) {
    memset(out, 0, sizeof *out);
    if (!ui->input_bidi) return;
    if (!ui->input_paras) { out->bidi = cui__bidi_wanted(ui, buf + ls, le - ls); return; }
    int ps = ls, pe = le;
    while (ps > 0 && buf[ps - 1] != '\n') ps--;
    while (pe < len && buf[pe] != '\n') pe++;
    int dir = field_dir == CUI_DIRECTION_RTL ? 1 : field_dir == CUI_DIRECTION_LTR ? 0 : cui__para_first_strong(buf + ps, pe - ps);
    out->rtl = dir == 1;
    out->dir = dir;
    out->bidi = out->rtl || cui__bidi_wanted(ui, buf + ls, le - ls);
    if (!out->bidi) return;
    out->para = buf + ps; out->plen = pe - ps;
    if (out->rtl) {
        cui__ta_ctx(ui, out);
        float w = le > ls ? cui__bidi_width(ui, font, size, buf + ls, le - ls) : 0;
        cui__ta_ctx_end(ui);
        out->ox = CUI_MAX(0, area_w - w);
    }
}

/* the clusters of text in logical order, in frame memory; returns their count */
static int cui__bidi_clusters(cui_ctx *ui, cui_font font, float size, const char *text, int len, cui__bidi_cluster **out) {
    *out = NULL;
    font = cui__resolve_font(ui, font);
    if (font < 0 || len <= 0) return 0;
    cui__bidi_saved s = cui__bidi_enter(ui);
    cui_shaped_line *line = cui__shape_line(ui, font, size, text, len, false);
    cui__bidi_leave(ui, s);
    if (!line || !line->count) return 0;
    int *at = cui__frame_alloc(ui, ((size_t)len + 1) * sizeof *at);
    cui__bidi_cluster *c = cui__frame_alloc(ui, (size_t)line->count * sizeof *c);
    if (!at || !c) return 0;
    for (int i = 0; i <= len; i++) at[i] = -1;
    int n = 0;
    for (int j = 0; j < line->count; j++) {
        const cui_shaped_glyph *g = &line->glyphs[j];
        int st = CUI_CLAMP(g->start, 0, len - 1);
        if (at[st] < 0) { at[st] = n; c[n++] = (cui__bidi_cluster){ 1e30f, -1e30f, st, len, (g->level & 1) != 0 }; }
        cui__bidi_cluster *k = &c[at[st]];
        k->l = CUI_MIN(k->l, g->left); k->r = CUI_MAX(k->r, g->left + g->advance);
    }
    /* logical order; each runs to the next one's start, the first from 0 */
    cui__bidi_cluster *o = cui__frame_alloc(ui, (size_t)n * sizeof *o);
    if (!o) return 0;
    int m = 0;
    for (int i = 0; i < len; i++) if (at[i] >= 0) o[m++] = c[at[i]];
    for (int i = 0; i < m; i++) o[i].end = i + 1 < m ? o[i + 1].start : len;
    if (m) o[0].start = 0;
    *out = o;
    return m;
}

/* the x of offset off inside cluster k (start <= off <= end) */
static float cui__bidi_at(const cui__bidi_cluster *k, int off) {
    float lead = k->rtl ? k->r : k->l, trail = k->rtl ? k->l : k->r;
    return lead + (trail - lead) * (float)(off - k->start) / (float)CUI_MAX(1, k->end - k->start);
}

/* lead: where a run boundary has two places for the caret, the one at the leading edge of the character after it (else the
 * trailing edge of the one before) */
float cui__bidi_caret_x_at(cui_ctx *ui, cui_font font, float size, const char *text, int len, int off, bool lead) {
    cui__bidi_cluster *c;
    int n = cui__bidi_clusters(ui, font, size, text, len, &c);
    if (!n) return 0;
    if (off <= 0) return cui__bidi_at(&c[0], 0);
    int i = 0;
    while (i + 1 < n && c[i].end < off) i++;
    if (lead && i + 1 < n && c[i].end == off) i++;
    return cui__bidi_at(&c[i], CUI_MIN(off, c[i].end));
}
float cui__bidi_caret_x(cui_ctx *ui, cui_font font, float size, const char *text, int len, int off) {
    return cui__bidi_caret_x_at(ui, font, size, text, len, off, false);
}

int cui__bidi_hit(cui_ctx *ui, cui_font font, float size, const char *text, int len, float x) {
    cui__bidi_cluster *c;
    int n = cui__bidi_clusters(ui, font, size, text, len, &c);
    if (!n) return 0;
    int best = 0;
    float bd = 1e30f;
    for (int i = 0; i < n; i++) {   /* the cluster under x, or the nearest */
        float d = x < c[i].l ? c[i].l - x : x > c[i].r ? x - c[i].r : 0;
        if (d < bd) { bd = d; best = i; }
    }
    const cui__bidi_cluster *k = &c[best];
    float lead = k->rtl ? k->r : k->l, trail = k->rtl ? k->l : k->r;
    float f = trail != lead ? (x - lead) / (trail - lead) : 0;
    f = CUI_CLAMP(f, 0.0f, 1.0f);
    int off = k->start + (int)floorf(f * (float)(k->end - k->start) + 0.5f);
    while (off > k->start && off < len && ((unsigned char)text[off] & 0xC0) == 0x80) off--;   /* a character boundary */
    return off;
}

int cui__bidi_spans(cui_ctx *ui, cui_font font, float size, const char *text, int len, int s0, int s1, float *xs, int max) {
    cui__bidi_cluster *c;
    int n = cui__bidi_clusters(ui, font, size, text, len, &c);
    int count = 0;
    for (int i = 0; i < n; i++) {
        int a = CUI_MAX(s0, c[i].start), b = CUI_MIN(s1, c[i].end);
        if (a >= b) continue;
        float x0 = cui__bidi_at(&c[i], a), x1 = cui__bidi_at(&c[i], b);
        if (x0 > x1) { float t = x0; x0 = x1; x1 = t; }
        /* join a piece that touches one already found (pieces of one run arrive in either order) */
        int j = 0;
        for (; j < count; j++)
            if (x0 <= xs[2 * j + 1] + 0.5f && x1 >= xs[2 * j] - 0.5f) {
                xs[2 * j] = CUI_MIN(xs[2 * j], x0); xs[2 * j + 1] = CUI_MAX(xs[2 * j + 1], x1);
                break;
            }
        if (j == count && count < max) { xs[2 * count] = x0; xs[2 * count + 1] = x1; count++; }
    }
    /* a joined piece may now touch another */
    for (int i = 0; i < count; i++)
        for (int j = i + 1; j < count; j++)
            if (xs[2 * j] <= xs[2 * i + 1] + 0.5f && xs[2 * j + 1] >= xs[2 * i] - 0.5f) {
                xs[2 * i] = CUI_MIN(xs[2 * i], xs[2 * j]); xs[2 * i + 1] = CUI_MAX(xs[2 * i + 1], xs[2 * j + 1]);
                xs[2 * j] = xs[2 * (count - 1)]; xs[2 * j + 1] = xs[2 * (count - 1) + 1];
                count--; j = i;
            }
    return count;
}

/* The neighbouring caret place on the screen. Every character boundary has one place (the trailing edge of the character
 * before it) and, between runs, a second (the leading edge of the one after it): both are candidates. *lead_out says which
 * the result is, for cui__bidi_caret_x_at. */
int cui__bidi_step(cui_ctx *ui, cui_font font, float size, const char *text, int len, int max_off, int off, bool lead, int dir, bool *lead_out) {
    cui__bidi_cluster *c;
    *lead_out = false;
    int n = cui__bidi_clusters(ui, font, size, text, len, &c);
    if (!n || len > 4000) return -1;
    float cur = cui__bidi_caret_x_at(ui, font, size, text, len, off, lead);
    int best = -1;
    bool best_lead = false;
    float bx = 0;
    int i = 0;
    for (int o = 0; o <= len && o <= max_off;) {
        while (i + 1 < n && c[i].end < o) i++;
        for (int v = 0; v < 2; v++) {
            if (v && (o <= 0 || i + 1 >= n || c[i].end != o)) break;
            float x = cui__bidi_at(&c[v ? i + 1 : i], v ? c[i + 1].start : CUI_MIN(o, c[i].end));
            if (dir < 0 ? x < cur - 0.01f : x > cur + 0.01f) {
                if (best < 0 || (dir < 0 ? x > bx : x < bx)) { best = o; bx = x; best_lead = v != 0; }
            }
        }
        if (o >= len) break;
        o = cui__utf8_next(text, len, o);
    }
    *lead_out = best_lead;
    return best;
}

float cui__bidi_width(cui_ctx *ui, cui_font font, float size, const char *text, int len) {
    cui__bidi_saved s = cui__bidi_enter(ui);
    float w = cui__text_width(ui, font, size, text, len, false);
    cui__bidi_leave(ui, s);
    return w;
}

void cui__bidi_draw(cui_ctx *ui, cui_font font, float size, float x, float y, cui_color color, const char *text, int len) {
    cui__bidi_saved s = cui__bidi_enter(ui);
    cui__draw_text_line(ui, font, size, x, y, color, text, len, false);
    cui__bidi_leave(ui, s);
}

/* ---- one line of a text field as caret cells (upstream's reading-order model; never with cui_input_use_bidi) ---- */

/* Marks and joiners that stay with the character before them: the caret never stops inside, and Delete
 * takes them along. Combining marks, Arabic and Hebrew points, ZWNJ and ZWJ, variation selectors. */
static bool cui__extends_grapheme(uint32_t cp) {
    return (cp >= 0x300 && cp <= 0x36f) || (cp >= 0x483 && cp <= 0x489) || (cp >= 0x591 && cp <= 0x5bd) ||
           cp == 0x5bf || cp == 0x5c1 || cp == 0x5c2 || cp == 0x5c4 || cp == 0x5c5 || cp == 0x5c7 ||
           (cp >= 0x610 && cp <= 0x61a) || (cp >= 0x64b && cp <= 0x65f) || cp == 0x670 ||
           (cp >= 0x6d6 && cp <= 0x6dc) || (cp >= 0x6df && cp <= 0x6e4) || cp == 0x6e7 || cp == 0x6e8 ||
           (cp >= 0x6ea && cp <= 0x6ed) || (cp >= 0x8d3 && cp <= 0x8ff) || cp == 0x200c || cp == 0x200d ||
           (cp >= 0xfe00 && cp <= 0xfe0f) || (cp >= 0xfe20 && cp <= 0xfe2f);
}

bool cui__edit_line(cui_ctx *ui, cui_font font, float size, const char *text, int len, int base, cui_edit_line *out) {
    memset(out, 0, sizeof *out);
    out->len = len; out->base = base;
    font = cui__resolve_font(ui, font);
    if (font < 0) return false;
    if (len <= 0) return true;
    /* shape the way the field draws: one paragraph, the given base direction */
    const char *saved = ui->text_paragraph;
    int saved_len = ui->text_paragraph_len;
    cui_direction direction = ui->text_direction;
    ui->text_paragraph = NULL;
    ui->text_direction = base ? CUI_DIRECTION_RTL : CUI_DIRECTION_LTR;
    cui_shaped_line *line = cui__shape_line(ui, font, size, text, len, false);
    ui->text_paragraph = saved; ui->text_paragraph_len = saved_len; ui->text_direction = direction;
    if (!line || line->count <= 0) return false;
    int count = 0;
    for (int at = 0; at < len; count++) { uint32_t cp; at += cui__utf8_decode(text + at, len - at, &cp); }
    cui_edit_cell *cells = cui__frame_alloc(ui, sizeof *cells * (size_t)count);
    /* per byte offset where a glyph starts: the box of the glyphs that start there, and how many graphemes share it */
    float *gl = cui__frame_alloc(ui, sizeof(float) * 2 * ((size_t)len + 1)), *gr = gl + (len + 1);
    uint8_t *glevel = cui__frame_alloc(ui, (size_t)len + 1), *has = cui__frame_alloc(ui, (size_t)len + 1);
    int *share = cui__frame_alloc(ui, sizeof(int) * (3 * (size_t)len + 3 + (size_t)count)), *seen = share + (len + 1), *own = seen + (len + 1);
    if (!cells || !gl || !glevel || !has || !share) return false;
    for (int j = 0; j < line->count; j++) {
        const cui_shaped_glyph *g = &line->glyphs[j];
        if (g->start < 0 || g->start >= len) continue;
        /* a glyph with no advance (LRM, RLM, a zero-width space) still marks where its character is: a cell of width 0 there,
         * not a share of the visible glyph before it. A ligature's later letters have no glyph at all.
         * A mark inside a grapheme (the fatha of lam fatha alef) is no character of its own: it makes no cell. */
        if (g->advance <= 0) {
            uint32_t cp = 0;
            if (g->start > 0) cui__utf8_decode(text + g->start, len - g->start, &cp);
            if (g->start > 0 && cui__extends_grapheme(cp)) continue;
            if (!has[g->start]) { has[g->start] = 1; gl[g->start] = gr[g->start] = g->left; glevel[g->start] = g->level; }
            continue;
        }
        if (!has[g->start] || gr[g->start] == gl[g->start]) { has[g->start] = 1; gl[g->start] = g->left; gr[g->start] = g->left + g->advance; glevel[g->start] = g->level; }
        else { gl[g->start] = CUI_MIN(gl[g->start], g->left); gr[g->start] = CUI_MAX(gr[g->start], g->left + g->advance); }
    }
    int n = 0;
    for (int at = 0; at < len;) {
        cui_edit_cell *c = &cells[n++];
        uint32_t cp;
        c->a = at;
        at += cui__utf8_decode(text + at, len - at, &cp);
        while (at < len) {
            int step = cui__utf8_decode(text + at, len - at, &cp);
            if (!cui__extends_grapheme(cp)) break;
            at += step;
        }
        c->b = at;
    }
    for (int k = 0; k < n; k++) {   /* the glyph start each grapheme belongs to */
        int s = cells[k].a;
        while (s > 0 && !has[s]) s--;
        if (!has[s]) return false;
        own[k] = s;
        share[s]++;
    }
    for (int k = 0; k < n; k++) {
        cui_edit_cell *c = &cells[k];
        int s = own[k];
        int parts = share[s], t = seen[s]++;
        float l = gl[s], r = gr[s], w = (r - l) / (float)parts;
        c->level = glevel[s];
        if (c->level & 1) { c->r = r - w * (float)t; c->l = c->r - w; }   /* a right-to-left ligature breaks up from the right */
        else { c->l = l + w * (float)t; c->r = c->l + w; }
    }
    out->n = n; out->cell = cells; out->width = line->width;
    return true;
}
#endif

void cui_input_use_bidi(cui_ctx *ui, bool on) {
#ifdef CUI_TEXT_SHAPING
    ui->input_bidi = on;
#else
    (void)ui; (void)on;
#endif
}

void cui_input_use_paragraphs(cui_ctx *ui, bool on) {
#ifdef CUI_TEXT_SHAPING
    ui->input_paras = on;
#else
    (void)ui; (void)on;
#endif
}

/* ---- drawing ---- */

/* an emoji the iterator found, centered on the cap height like an inline icon */
static void cui__draw_text_emoji(cui_ctx *ui, const cui__glyph_iter *it, float x, float baseline, const cui_font_data *base, cui_color color) {
    float side = cui__emoji_side(ui, it->size), s = ui->scale;
    float center = baseline - base->cap_height * it->size * 0.5f;
    if (ui->emoji_text_scale > 0 && ui->emoji_text_scale != 1.0f) center = baseline + it->size * 0.18f - side * 0.5f;   /* a bigger one sits on the baseline, a touch below it like a descender */
    float a = 1;
    if (ui->text_fx) {
        float dy = 0;
        cui_color gc = ui->text_fx(ui, ui->text_fx_data, ui->text_fx_base + it->start, x + it->gx, ui->text_fx_line_y, &dy, color);
        a = color.a ? (float)gc.a / color.a : 0;
        center += dy; baseline += dy;
    }
    if (a <= 0) return;
    if (it->chip_n > 0) {   /* letters in a small rounded chip */
        float ls = it->size * CUI__CHIP_TEXT, h = it->size * 0.98f, cw = it->adv - it->size * (CUI__EMOJI_ADV - CUI__EMOJI_SIDE);
        float cc = baseline - base->cap_height * it->size * 0.5f;
        cui_rect cr = { roundf((x + it->gx + it->size * (CUI__EMOJI_ADV - CUI__EMOJI_SIDE) * 0.5f) * s) / s, roundf((cc - h * 0.5f) * s) / s, cw, h };
        cui_draw_rect(ui, cr, CUI_CORNERS(h * 0.3f), cui_alpha(color, 0.16f * a));
        float tw = cw - ls * CUI__CHIP_PAD;
        float ty = cc + base->cap_height * ls * 0.5f - base->ascent * ls;
        cui__draw_text_line(ui, it->font, ls, cr.x + (cw - tw) * 0.5f, ty, cui_alpha(color, a), it->chip, it->chip_n, false);
        return;
    }
    cui_rect r = { roundf((x + it->gx + (it->adv - side) * 0.5f) * s) / s, roundf((center - side * 0.5f) * s) / s, side, side };
    ui->emoji_text(ui, it->s + it->start, it->end - it->start, &r, a);
}

static void cui__draw_run(cui_ctx *ui, cui_font font, float size, float x, float y, cui_color color,
                          const char *text, int len, bool tabular, float max_x) {
    font = cui__resolve_font(ui, font);
    if (font < 0 || !text || len <= 0) return;
    color = cui_color_of(ui, color);
    if (color.a == 0) return;
#ifdef CUI_TEXT_SHAPING
    if (cui__text_needs_shaping(ui, text, len)) {
        cui__shape_run(ui, font, size, text, len, tabular, true, x, y, color, max_x, NULL);
        return;
    }
#endif
    float s = ui->scale;
    cui_font_data *base = &ui->fonts[font];
    /* baseline: center the font box in the line box (line box = size * 1.0 here;
     * callers pass the top of the font box) */
    float baseline = y + base->ascent * size;
    if (base->is_icon) baseline = y + size;
    float by_px = roundf(baseline * s);
    float inv_w = 1.0f / (float)ui->atlas_w, inv_h = 1.0f / (float)ui->atlas_h;
    cui__glyph_iter it;
    cui__iter_init(&it, ui, font, size, text, len, tabular);
    while (cui__iter_next(&it)) {
        if (it.gx + x > max_x) break;
        if (it.emoji) { cui__draw_text_emoji(ui, &it, x, baseline, base, color); continue; }
        if (it.cp == ' ' || it.cp == '\n' || it.cp == '\t' || !it.gi) continue;
        float gs_px = it.gsize * s;
        float pen = (x + it.gx + it.center_off) * s;
        float fl = floorf(pen);
        int subpx = (int)((pen - fl) * 3.0f);
        if (subpx > 2) subpx = 2;
        float gy = by_px;
        cui_font_data *gfd = &ui->fonts[it.gfont];
        if (gfd->is_icon && it.gfont != font) {
            /* inline icon: vertically center on cap height */
            float center = baseline - base->cap_height * size * 0.5f;
            gy = roundf((center + it.gsize * 0.5f) * s);
        } else if (gfd->is_icon) {
            gy = roundf((y + size) * s);
        }
        if (gs_px < 1) continue;
        cui_color gc = color;
        if (ui->text_fx) {
            float dy = 0;
            gc = ui->text_fx(ui, ui->text_fx_data, ui->text_fx_base + it.start, x + it.gx, ui->text_fx_line_y, &dy, color);
            if (gc.a == 0) continue;
            gy += roundf(dy * s);
        }
        cui_glyph *g = cui__glyph_get(ui, it.gfont, it.gi, gs_px, subpx);
        if (!g || !g->w) continue;
        float qx0 = fl + g->x0, qy0 = gy + g->y0;
        cui__draw_glyph_quad(ui, qx0, qy0, qx0 + g->w, qy0 + g->h,
                             g->ax * inv_w, g->ay * inv_h, (g->ax + g->w) * inv_w, (g->ay + g->h) * inv_h, gc);
    }
}

void cui__draw_text_line(cui_ctx *ui, cui_font font, float size, float x, float y, cui_color color,
                         const char *text, int len, bool tabular) {
    if (len < 0 && text) len = (int)strlen(text);
    cui__draw_run(ui, font, size, x, y, color, text, len, tabular, 1e30f);
}

/* For a grid of columns (the code editor: every code point one column of width cw). A glyph from a system font
 * (cui_font_use_system_fallback) is proportional: drawn in a run it would push the text after it off its columns, and
 * the caret, the selection and the next token would no longer meet the letters. When the run has such a glyph, each one
 * is drawn alone, centred in its column (a little smaller when wider than the column), and the text between them as
 * runs from their own columns. Returns false and draws nothing when the run has none, so the caller draws it as before
 * (every app that did not turn the system fonts on, and all Latin text, takes that path). */
bool cui__draw_text_cells_sys(cui_ctx *ui, cui_font font, float size, float x, float y, float cw, cui_color color,
                              const char *t, int n) {
    if ((!ui->sysfont_hook && !ui->scriptfont_hook) || n <= 0 || cw <= 0) return false;
    int i = 0;
    while (i < n && (unsigned char)t[i] < 0x80) i++;
    if (i == n) return false;
    cui_font f = cui__resolve_font(ui, font);
    if (f < 0) return false;
    bool any = false;
    for (int k = i; k < n && !any;) {
        uint32_t cp;
        int m = cui__utf8_decode(t + k, n - k, &cp);
        if (cp >= 0x80) {
            cui_font gf; int gi;
            cui__find_glyph(ui, f, cp, &gf, &gi);
            any = gi && gf >= 0 && ui->fonts[gf].is_sys;
        }
        k += m;
    }
    if (!any) return false;
    float asc = ui->fonts[f].ascent;
    int col = 0, run = 0, run_col = 0;   /* the run of other text not drawn yet: t[run, k) from column run_col */
    for (int k = 0; k < n;) {
        uint32_t cp;
        int m = cui__utf8_decode(t + k, n - k, &cp);
        bool sys = false;
        if (cp >= 0x80) {
            cui_font gf; int gi;
            cui__find_glyph(ui, f, cp, &gf, &gi);
            sys = gi && gf >= 0 && ui->fonts[gf].is_sys;
        }
        if (sys) {
            if (k > run) cui__draw_text_line(ui, font, size, x + (float)run_col * cw, y, color, t + run, k - run, true);
            float w = cui__text_width(ui, font, size, t + k, m, true), s = 1.0f;
            if (w > cw) s = CUI_MAX(cw / w, 0.75f);
            float sz = size * s;
            /* the same baseline at the smaller size */
            cui__draw_text_line(ui, font, sz, x + (float)col * cw + (cw - w * s) * 0.5f, y + asc * (size - sz), color, t + k, m, true);
            run = k + m;
            run_col = col + 1;
        }
        col++;
        k += m;
    }
    if (n > run) cui__draw_text_line(ui, font, size, x + (float)run_col * cw, y, color, t + run, n - run, true);
    return true;
}

#ifdef CUI_TEXT_SHAPING
/* The cut of right-to-left text: the logical prefix whose shaped width plus the ellipsis fits. Joined Arabic and kerned
 * runs are narrower or wider than the glyphs one by one (guess is what those add up to), so the ellipsis went too far from
 * the text, or onto it. Checked and adjusted a character at a time against the shaped width; the result is remembered for
 * the next frame (the probes are strings of their own). */
static int cui__ellipsis_cut_shaped(cui_ctx *ui, cui_font font, float size, float max_w, const char *text, int len, bool tabular,
                                    float avail, int guess, float *cut_w) {
    uint64_t key = 1469598103934665603ull;
    for (int i = 0; i < len; i++) key = (key ^ (uint8_t)text[i]) * 1099511628211ull;
    uint32_t bits[3];
    memcpy(&bits[0], &size, 4); memcpy(&bits[1], &max_w, 4); bits[2] = (uint32_t)font + (tabular ? 0x10000u : 0);
    for (int i = 0; i < 3; i++) key = (key ^ bits[i]) * 1099511628211ull;
    key |= 1;
    cui__ell_memo *m = &ui->ell_memo[key & 15];
    if (m->key == key) { *cut_w = m->cut_w; return m->cut; }
    int cut = guess, steps = 0;
    float w = cui__text_width(ui, font, size, text, cut, tabular);
    while (cut > 0 && w > avail && steps++ < 48) {
        cut = cui__utf8_prev(text, cut);
        w = cui__text_width(ui, font, size, text, cut, tabular);
    }
    if (w <= avail)
        for (steps = 0; cut < len && steps++ < 48;) {
            int nx = cui__utf8_next(text, len, cut);
            float nw = cui__text_width(ui, font, size, text, nx, tabular);
            if (nw > avail) break;
            cut = nx; w = nw;
        }
    int trimmed = cut;
    while (cut > 0 && text[cut - 1] == ' ') cut--;
    if (cut != trimmed) w = cui__text_width(ui, font, size, text, cut, tabular);
    m->key = key; m->cut = cut; m->cut_w = w;
    *cut_w = w;
    return cut;
}
#endif

void cui__draw_text_ellipsis(cui_ctx *ui, cui_font font, float size, float x, float y, float max_w,
                             cui_color color, const char *text, int len, bool tabular) {
    if (len < 0 && text) len = (int)strlen(text);
    float w = cui__text_width(ui, font, size, text, len, tabular);
    if (w <= max_w + 0.5f) { cui__draw_run(ui, font, size, x, y, color, text, len, tabular, 1e30f); return; }
    const char *ell = "\xe2\x80\xa6";
    float ew = cui__text_width(ui, font, size, ell, 3, false);
    float avail = max_w - ew;
    if (avail <= 0) return;
    /* find the longest prefix that fits */
    cui_font rf = cui__resolve_font(ui, font);
    cui__glyph_iter it;
    cui__iter_init(&it, ui, rf, size, text, len, tabular);
    int cut = 0;
    float cut_w = 0;
    while (cui__iter_next(&it)) {
        if (it.x > avail) break;
        cut = it.end;
        cut_w = it.x;
    }
    while (cut > 0 && text[cut - 1] == ' ') { cut--; cut_w = cui__text_width(ui, font, size, text, cut, tabular); }
#ifdef CUI_TEXT_SHAPING
    if (cui__text_needs_shaping(ui, text, len)) cut = cui__ellipsis_cut_shaped(ui, font, size, max_w, text, len, tabular, avail, cut, &cut_w);
#endif
    /* right-to-left text ends on the left, so its ellipsis goes there */
    bool rtl = false;
#ifdef CUI_TEXT_SHAPING
    for (int at = 0; at < len;) {
        uint32_t cp;
        at += cui__utf8_decode(text + at, len - at, &cp);
        int dir = cui__bidi_strong_direction(cp);
        if (dir >= 0) { rtl = dir == 1; break; }
    }
#endif
    cui__draw_run(ui, font, size, rtl ? x + ew : x, y, color, text, cut, tabular, 1e30f);
    cui__text_fx_fn fx = ui->text_fx;
    ui->text_fx = NULL;   /* the ellipsis is not part of the text */
    cui__draw_run(ui, font, size, rtl ? x : x + cut_w, y, color, ell, 3, false, 1e30f);
    ui->text_fx = fx;
}

void cui_draw_text(cui_ctx *ui, cui_font font, float size, cui_vec2 pos, cui_color color, const char *text, int len) {
    cui__draw_text_line(ui, font, size, pos.x, pos.y, color, text, len, false);
}

void cui_draw_icon(cui_ctx *ui, const char *icon, cui_rect r, float size, cui_color color) {
    if (!icon) return;
    float x = r.x + (r.w - size) * 0.5f, y = r.y + (r.h - size) * 0.5f;
    cui__draw_text_line(ui, CUI_FONT_ICONS, size, x, y, color, icon, (int)strlen(icon), false);
}

/* ---- terminal cells with ligatures (cui_vt_look.ligatures and .font_features) ----
 * One plan (cui_shape.h) for the view's font and features. Text is cut into words at spaces (no ligature crosses one);
 * a word with none of the characters a lookup starts with is drawn glyph by glyph from the font's ASCII table, the
 * others are shaped once and kept in a table of 1024 words, so a screen seen before costs a hash and a compare a word.
 * Each glyph is drawn at the left edge of its character's cell (a ligature's glyphs reach over the cells of the
 * characters it took), exactly where cui__draw_text_line puts the characters of a monospace font. */
#ifdef CUI__SHAPER
#define CUI__TAG(s) ((uint32_t)(uint8_t)(s)[0] << 24 | (uint32_t)(uint8_t)(s)[1] << 16 | (uint32_t)(uint8_t)(s)[2] << 8 | (uint32_t)(uint8_t)(s)[3])
#define CUI__LATN 0x6c61746eu
#define CUI__CELLS_WORDS 1024           /* a power of two */
#define CUI__CELLS_MAXW 256             /* longer words are drawn without ligatures */
typedef struct { uint16_t gid, cell; int16_t dx; } cui__cell_glyph;     /* dx: font units after the cell's edge (a 2nd glyph of one character) */
typedef struct { uint64_t key; char *text; cui__cell_glyph *g; uint16_t len, n; bool ctx_ok; uint32_t used; } cui__cells_word;
struct cui__cells_lig {
    int font;                           /* the font index of the plan; -1 none yet */
    uint32_t clock;                     /* stamps the words' last use (a set of 4 drops its oldest) */
    bool ligatures, active;             /* active: the plan changes some ASCII text */
    char features[128];
    cui_shape_plan plan;
    cui__cells_word words[CUI__CELLS_WORDS];
};

static void cui__cells_words_free(cui_ctx *ui, struct cui__cells_lig *c) {
    for (int i = 0; i < CUI__CELLS_WORDS; i++) {
        cui__free(ui, c->words[i].text); cui__free(ui, c->words[i].g);
        memset(&c->words[i], 0, sizeof c->words[i]);
    }
}

static void cui__cells_free(cui_ctx *ui) {
    if (!ui->cells_lig) return;
    cui__cells_words_free(ui, ui->cells_lig);
    cui__free(ui, ui->cells_lig);
    ui->cells_lig = NULL;
}

/* the features as tags: the ligature ones when asked, then "ss01,zero" added and "-calt" taken away */
static int cui__cells_tags(bool ligatures, const char *features, uint32_t *tags, int cap) {
    static const char *const LIG[] = { "rlig", "calt", "rclt", "liga", "clig" };
    int n = 0;
    if (ligatures) for (int k = 0; k < 5; k++) tags[n++] = CUI__TAG(LIG[k]);
    for (const char *p = features ? features : ""; *p;) {
        while (*p == ',' || *p == ';' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        bool on = true;
        if (*p == '-' || *p == '+') on = *p++ == '+';
        char t[4] = { ' ', ' ', ' ', ' ' };
        int k = 0;
        bool ok = true;
        for (; *p && *p != ',' && *p != ';' && *p != ' ' && *p != '\t' && *p != '='; p++) {
            if (k < 4) t[k] = *p;
            ok &= ++k <= 4 && ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'));
        }
        if (*p == '=') { p++; if (*p == '0') on = false; while (*p && *p != ',' && *p != ';' && *p != ' ') p++; }   /* "calt=0" */
        if (!ok || !k) continue;
        uint32_t tag = CUI__TAG(t);
        int at = 0;
        while (at < n && tags[at] != tag) at++;
        if (!on && at < n) tags[at] = tags[--n];
        else if (on && at == n && n < cap) tags[n++] = tag;
    }
    return n;
}

bool cui__cells_begin(cui_ctx *ui, cui_font font, bool ligatures, const char *features) {
    if (!features) features = "";
    if (!ligatures && !*features) return false;
    int f = cui__resolve_font(ui, font);
    if (f < 0) return false;
    struct cui__cells_lig *c = ui->cells_lig;
    if (!c) {
        c = cui__alloc(ui, sizeof *c);
        if (!c) return false;
        memset(c, 0, sizeof *c);
        c->font = -1;
        ui->cells_lig = c;
    }
    if (c->font == f && c->ligatures == ligatures && !strncmp(c->features, features, sizeof c->features - 1)) return c->active;
    cui__cells_words_free(ui, c);
    c->font = f; c->ligatures = ligatures;
    snprintf(c->features, sizeof c->features, "%s", features);
    uint32_t tags[40];
    int nt = cui__cells_tags(ligatures, features, tags, 40);
    cui__shape_plan(&ui->fonts[f].shaped, CUI__LATN, tags, nt, &c->plan);
    c->active = false;
    for (int k = 33; k < 127; k++) c->active |= c->plan.cover[k] != 0;
    return c->active;
}

/* the shaped glyphs of a word, kept; NULL when it cannot be shaped (too long, out of memory): drawn without ligatures */
static const cui__cells_word *cui__cells_shaped(cui_ctx *ui, struct cui__cells_lig *c, const char *t, int len) {
    uint64_t key = 1469598103934665603ull;
    for (int i = 0; i < len; i++) key = (key ^ (uint8_t)t[i]) * 1099511628211ull;
    cui__cells_word *set = &c->words[(key ^ (key >> 29)) & (CUI__CELLS_WORDS - 4)], *w = set;   /* 4 ways: the oldest goes */
    for (int k = 0; k < 4; k++) {
        if (set[k].text && set[k].key == key && set[k].len == len && !memcmp(set[k].text, t, (size_t)len)) { set[k].used = ++c->clock; return &set[k]; }
        if (set[k].used < w->used) w = &set[k];
    }
    if (len > CUI__CELLS_MAXW) return NULL;
    cui_shape_glyph g[CUI__CELLS_MAXW * 2];
    for (int i = 0; i < len; i++) g[i] = (cui_shape_glyph){ (uint8_t)t[i], 0, i, 0, 0, 0, 0, 0, 0 };
    int m = cui__shape_gsub(&ui->fonts[c->font].shaped, &c->plan, g, len, CUI__CELLS_MAXW * 2);
    if (m < 0) return NULL;
    char *text = cui__alloc(ui, (size_t)len);
    cui__cell_glyph *cg = cui__alloc(ui, (size_t)(m > 0 ? m : 1) * sizeof *cg);
    if (!text || !cg) { cui__free(ui, text); cui__free(ui, cg); return NULL; }
    memcpy(text, t, (size_t)len);
    for (int i = 0; i < m; i++) {
        int cell = CUI_CLAMP(g[i].cluster, 0, len - 1), dx = 0;
        if (i > 0 && g[i - 1].cluster == g[i].cluster) dx = cg[i - 1].dx + g[i - 1].advance;   /* one character, several glyphs */
        cg[i] = (cui__cell_glyph){ (uint16_t)g[i].id, (uint16_t)cell, (int16_t)CUI_CLAMP(dx, -32768, 32767) };
    }
    /* a piece's context (an end character that starts no lookup) must come out as it went in, alone in its cell */
    bool ok = true;
    for (int end = 0; end < 2 && ok; end++) {
        int at = end ? len - 1 : 0, seen = 0;
        if (c->plan.cover[(uint8_t)t[at] & 127]) continue;
        for (int i = 0; i < m; i++) if (cg[i].cell == at) { seen++; ok &= cg[i].gid == c->plan.ascii[(uint8_t)t[at] & 127]; }
        ok &= seen == 1;
    }
    cui__free(ui, w->text); cui__free(ui, w->g);
    *w = (cui__cells_word){ key, text, cg, (uint16_t)len, (uint16_t)m, ok, ++c->clock };
    return w;
}

/* The piece of a word around the run [r0, r1) of characters that start lookups, with one character of context on each
 * side that the word has; *s0: where its text starts. A run is shaped with its neighbours, so a word that differs only
 * in its letters and digits ("www_17->y", "www_18->y") is found among the kept ones. */
static const cui__cells_word *cui__cells_piece(cui_ctx *ui, struct cui__cells_lig *c, const char *t, int a, int e, int r0, int r1, int *s0) {
    *s0 = r0 > a ? r0 - 1 : r0;
    int s1 = r1 < e ? r1 + 1 : r1;
    return cui__cells_shaped(ui, c, t + *s0, s1 - *s0);
}

/* one glyph with its pen at `pen` (points) on the baseline `by` (device pixels) */
static void cui__cells_glyph(cui_ctx *ui, int font, int gid, float pen, float by, float px_size, cui_color col) {
    if (!gid) return;
    float px = pen * ui->scale, fl = floorf(px);
    int subpx = CUI_MIN(2, (int)((px - fl) * 3.0f));
    cui_glyph *g = cui__glyph_get(ui, font, gid, px_size, subpx);
    if (!g || !g->w) return;
    float iw = 1.0f / (float)ui->atlas_w, ih = 1.0f / (float)ui->atlas_h, qx = fl + g->x0, qy = by + g->y0;
    cui__draw_glyph_quad(ui, qx, qy, qx + g->w, qy + g->h, g->ax * iw, g->ay * ih, (g->ax + g->w) * iw, (g->ay + g->h) * ih, col);
}

void cui__draw_cells(cui_ctx *ui, cui_font font, float size, float x, float y, float cw, cui_color color, const char *t, int n) {
    struct cui__cells_lig *c = ui->cells_lig;
    int f = cui__resolve_font(ui, font);
    if (!c || !c->active || f != c->font || f < 0) { cui__draw_text_line(ui, font, size, x, y, color, t, n, true); return; }
    color = cui_color_of(ui, color);
    if (color.a == 0 || n <= 0) return;
    cui_font_data *fd = &ui->fonts[f];
    float s = ui->scale, px_size = size * s;
    if (px_size < 1) return;
    float half_track = 0.5f * size * (-0.0223f + 0.185f * expf(-0.1745f * size));   /* cui__iter_init's tracking, centred as it is */
    float by = roundf((y + fd->ascent * size) * s), em = size / fd->upem;
    const unsigned char *cov = c->plan.cover;
#define CUI__COV(k) (cov[(uint8_t)t[k] & 127] != 0)
#define CUI__PLAIN(k) do {                                                                                          \
        uint8_t ch_ = (uint8_t)t[k];                                                                                \
        int gid_ = ch_ < 128 ? fd->gi_ascii[ch_] : 0;                                                               \
        float pen_ = x + (float)(k) * cw + half_track;                                                              \
        if (gid_) cui__cells_glyph(ui, f, gid_, pen_, by, px_size, color);                                         \
        else { cui_font gf_; int gi_; cui__find_glyph(ui, f, ch_, &gf_, &gi_);   /* the font lacks it: its fallbacks */ \
               if (gf_ >= 0 && gi_) cui__cells_glyph(ui, gf_, gi_, pen_, by, cui__glyph_size(ui, f, gf_, size) * s, color); } \
    } while (0)
    for (int i = 0; i < n;) {
        if (t[i] == ' ') { i++; continue; }
        int a = i, s0;
        bool shape = false;
        while (i < n && t[i] != ' ') { shape |= CUI__COV(i); i++; }
        if (!shape) { for (int k = a; k < i; k++) CUI__PLAIN(k); continue; }
        /* the word in pieces, unless one of them changes a neighbour: then as a whole. The pieces found are remembered
         * for the drawing below (a later piece of the same word may push one out of its set: then it is looked up again) */
        struct { const cui__cells_word *w; uint64_t key; } pc[16];
        int np = 0;
        bool pieces = true;
        for (int k = a; k < i && pieces;) {
            if (!CUI__COV(k)) { k++; continue; }
            int r0 = k;
            while (k < i && CUI__COV(k)) k++;
            const cui__cells_word *w = cui__cells_piece(ui, c, t, a, i, r0, k, &s0);
            pieces = w && w->ctx_ok;
            if (np < 16) { pc[np].w = w; pc[np].key = w ? w->key : 0; }
            np++;
        }
        if (!pieces) {
            const cui__cells_word *w = cui__cells_shaped(ui, c, t + a, i - a);
            if (w) for (int k = 0; k < w->n; k++)
                cui__cells_glyph(ui, f, w->g[k].gid, x + (float)(a + w->g[k].cell) * cw + half_track + (float)w->g[k].dx * em, by, px_size, color);
            else for (int k = a; k < i; k++) CUI__PLAIN(k);
            continue;
        }
        for (int k = a, j = 0; k < i; ) {
            if (!CUI__COV(k)) { CUI__PLAIN(k); k++; continue; }
            int r0 = k;
            while (k < i && CUI__COV(k)) k++;
            const cui__cells_word *w = j < 16 && pc[j].w && pc[j].w->key == pc[j].key && pc[j].w->text ? pc[j].w : NULL;
            j++;
            s0 = r0 > a ? r0 - 1 : r0;
            if (!w) w = cui__cells_piece(ui, c, t, a, i, r0, k, &s0);
            if (!w) { for (int q = r0; q < k; q++) CUI__PLAIN(q); continue; }
            for (int q = 0; q < w->n; q++) {
                int cell = s0 + w->g[q].cell;
                if (cell >= r0 && cell < k)
                    cui__cells_glyph(ui, f, w->g[q].gid, x + (float)cell * cw + half_track + (float)w->g[q].dx * em, by, px_size, color);
            }
        }
    }
#undef CUI__PLAIN
#undef CUI__COV
}

int cui_font_ligatures(cui_ctx *ui, cui_font font) {
    int f = ui ? cui__resolve_font(ui, font) : -1;
    if (f < 0) return 0;
    cui_font_data *fd = &ui->fonts[f];
    if (!fd->ligs) {
        static const char *const TAGS[] = { "rlig", "calt", "rclt", "liga", "clig" };
        static const char *const PROBE[] = { "->", "=>", "!=", "==", "===", "<=", ">=", "::", "&&", "||", "www", "<!--", "|>", "...", "++", "</", "<>", "//" };
        uint32_t tags[5];
        for (int k = 0; k < 5; k++) tags[k] = CUI__TAG(TAGS[k]);
        cui_shape_plan *plan = cui__alloc(ui, sizeof *plan);
        bool some = false;
        if (plan && cui__shape_plan(&fd->shaped, CUI__LATN, tags, 5, plan) > 0) {
            for (size_t p = 0; p < sizeof PROBE / sizeof *PROBE && !some; p++) {
                cui_shape_glyph g[16];
                int len = (int)strlen(PROBE[p]);
                for (int i = 0; i < len; i++) g[i] = (cui_shape_glyph){ (uint8_t)PROBE[p][i], 0, i, 0, 0, 0, 0, 0, 0 };
                int m = cui__shape_gsub(&fd->shaped, plan, g, len, 16);
                some = m >= 0 && m != len;
                for (int i = 0; i < m && !some; i++) some = g[i].id != cui__shape_map(&fd->shaped, (uint8_t)PROBE[p][g[i].cluster]);
            }
        }
        cui__free(ui, plan);
        fd->ligs = some ? 2 : 1;
    }
    return fd->ligs == 2;
}
#else
bool cui__cells_begin(cui_ctx *ui, cui_font font, bool ligatures, const char *features) {
    (void)ui; (void)font; (void)ligatures; (void)features;
    return false;
}
void cui__draw_cells(cui_ctx *ui, cui_font font, float size, float x, float y, float cw, cui_color color, const char *t, int n) {
    (void)cw;
    cui__draw_text_line(ui, font, size, x, y, color, t, n, true);
}
int cui_font_ligatures(cui_ctx *ui, cui_font font) { (void)ui; (void)font; return -1; }
#endif
