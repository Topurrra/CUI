/* Script fonts the host fetches on first use (cui_font_script_*), for platforms with no system fonts (the browser).
 *
 * The app registers, per range of code points, a font by URL (and a semibold one for the medium and display roles).
 * When a frame needs a character that no font of the app has and the character is in a registered range, the core
 * asks this file's hook (cui__find_glyph in cui_text.c, after the system fonts). The hook calls the app's loader
 * once for that URL and answers "no glyph" until the app hands the bytes over with cui_font_script_provide; the
 * font is then added (flagged is_sys, so only this hook reaches it and picks the weight), the layout caches are
 * dropped and a redraw is asked once (cui__fonts_changed). No timer and no polling: the app's own wake carries the
 * bytes in. Nothing is fetched for a script no text uses; nothing here runs for a character a font already has.
 *
 * A range's state per font: idle (never asked), loading (asked, bytes not here), loaded, failed (the host said so;
 * only cui_font_script_retry asks again). */
#include "cui_internal.h"

#define CUI__SCF_SLOTS 16
#define CUI__SCF_RANGES 24
#define CUI__SCF_URL 112

enum { CUI__SCF_IDLE = 0, CUI__SCF_LOADING = 1, CUI__SCF_LOADED = 2, CUI__SCF_FAILED = 3 };

typedef struct { char url[CUI__SCF_URL]; uint8_t state; int font; } cui__scf_slot;
typedef struct { uint32_t lo, hi; int regular, semibold; } cui__scf_range;   /* slot indices; semibold -1 for none */

typedef struct cui__scriptfont {
    void (*fetch)(void *user, const char *url);
    void *user;
    cui__scf_slot slot[CUI__SCF_SLOTS];
    int slots;
    cui__scf_range range[CUI__SCF_RANGES];
    int ranges;
    unsigned misses;   /* lookups of a character in a registered range that no font could answer (cui_font_script_misses) */
} cui__scriptfont;

static int cui__scf_slot_for(cui__scriptfont *sf, const char *url) {
    for (int i = 0; i < sf->slots; i++) if (!strcmp(sf->slot[i].url, url)) return i;
    return -1;
}

/* the slot of url, made when it is new; -1 when the table is full or the url is empty or too long */
static int cui__scf_slot_add(cui_ctx *ui, cui__scriptfont *sf, const char *url) {
    if (!url || !*url || strlen(url) >= CUI__SCF_URL) return -1;
    int i = cui__scf_slot_for(sf, url);
    if (i >= 0) return i;
    if (sf->slots >= CUI__SCF_SLOTS) return -1;
    if (!cui__fonts_reserve(ui, sf->slots + 1)) return -1;   /* room for every font of the table, so providing one never moves the array of fonts */
    cui__scf_slot *s = &sf->slot[sf->slots];
    memset(s, 0, sizeof *s);
    memcpy(s->url, url, strlen(url) + 1);
    s->font = -1;
    return sf->slots++;
}

/* asks the host for the slot's bytes the first time it is needed; true when it is loaded */
static bool cui__scf_need(cui__scriptfont *sf, int slot) {
    cui__scf_slot *s = &sf->slot[slot];
    if (s->state == CUI__SCF_LOADED) return true;
    if (s->state == CUI__SCF_IDLE && sf->fetch) {
        s->state = CUI__SCF_LOADING;
        sf->fetch(sf->user, s->url);
    }
    return false;
}

static int cui__scf_hook(cui_ctx *ui, int what, cui_font font, uint32_t cp, int *gi) {
    cui__scriptfont *sf = ui->scriptfont;
    if (what == 2) {
        cui__free(ui, sf);   /* the fonts themselves go with the font array */
        ui->scriptfont = NULL; ui->scriptfont_hook = NULL;
        return -1;
    }
    if (!sf || cp < 0x80) return -1;
    const cui__scf_range *r = NULL;
    for (int i = 0; i < sf->ranges; i++) if (cp >= sf->range[i].lo && cp <= sf->range[i].hi) { r = &sf->range[i]; break; }
    if (!r) return -1;
    bool heavy = font >= 0 && (font == ui->roles[CUI_FONT_MEDIUM] || font == ui->roles[CUI_FONT_DISPLAY]);
    /* the weight the text asked for first (asking the host for it), then the other one while it is not here */
    int order[2] = { r->regular, -1 };
    if (heavy && r->semibold >= 0) { order[0] = r->semibold; order[1] = r->regular; }
    for (int k = 0; k < 2; k++) {
        int slot = order[k];
        if (slot < 0 || !cui__scf_need(sf, slot)) continue;
        int g = cui__font_own_glyph(ui, sf->slot[slot].font, cp);
        if (g) { *gi = g; return sf->slot[slot].font; }
    }
    sf->misses++;
    return -1;
}

static cui__scriptfont *cui__scf_get(cui_ctx *ui, bool create) {
    if (ui->scriptfont || !create) return ui->scriptfont;
    cui__scriptfont *sf = cui__alloc(ui, sizeof *sf);
    if (!sf) return NULL;
    memset(sf, 0, sizeof *sf);
    ui->scriptfont = sf;
    ui->scriptfont_hook = cui__scf_hook;
    return sf;
}

void cui_font_script_set_loader(cui_ctx *ui, void (*fetch)(void *user, const char *url), void *user) {
    if (!ui) return;
    cui__scriptfont *sf = cui__scf_get(ui, true);
    if (!sf) return;
    sf->fetch = fetch;
    sf->user = user;
}

bool cui_font_script_add(cui_ctx *ui, uint32_t lo, uint32_t hi, const char *regular_url, const char *semibold_url) {
    if (!ui || lo > hi || !regular_url) return false;
    cui__scriptfont *sf = cui__scf_get(ui, true);
    if (!sf || sf->ranges >= CUI__SCF_RANGES) return false;
    int reg = cui__scf_slot_add(ui, sf, regular_url);
    if (reg < 0) return false;
    int semi = semibold_url ? cui__scf_slot_add(ui, sf, semibold_url) : -1;
    sf->range[sf->ranges++] = (cui__scf_range){ lo, hi, reg, semi };
    cui__fonts_changed(ui);   /* text already drawn with holes is measured again */
    return true;
}

bool cui_font_script_provide(cui_ctx *ui, const char *url, const void *data, size_t size) {
    cui__scriptfont *sf = ui && url ? ui->scriptfont : NULL;
    int i = sf ? cui__scf_slot_for(sf, url) : -1;
    if (i < 0) return false;
    cui__scf_slot *s = &sf->slot[i];
    if (s->state == CUI__SCF_LOADED) return true;
    int id = -1;
    if (data && ui->font_count >= ui->font_cap) cui__fonts_reserve(ui, 2);   /* only if the app added many fonts since: outside a lookup, so the array may move */
    if (data && size >= 12 && ui->font_count < ui->font_cap) id = cui__font_add(ui, data, size, true, 0, true);
    if (id < 0) { s->state = CUI__SCF_FAILED; return false; }
    s->font = id;
    s->state = CUI__SCF_LOADED;
    cui__fonts_changed(ui);   /* layouts that were measured with a hole are dropped, one redraw is asked */
    return true;
}

void cui_font_script_retry(cui_ctx *ui) {
    cui__scriptfont *sf = ui ? ui->scriptfont : NULL;
    if (!sf) return;
    bool any = false;
    for (int i = 0; i < sf->slots; i++) if (sf->slot[i].state == CUI__SCF_FAILED) { sf->slot[i].state = CUI__SCF_IDLE; any = true; }
    if (any) cui__fonts_changed(ui);
}

int cui_font_script_state(cui_ctx *ui, const char *url) {
    cui__scriptfont *sf = ui && url ? ui->scriptfont : NULL;
    int i = sf ? cui__scf_slot_for(sf, url) : -1;
    return i < 0 ? -1 : sf->slot[i].state;
}

unsigned cui_font_script_misses(cui_ctx *ui, bool reset) {
    cui__scriptfont *sf = ui ? ui->scriptfont : NULL;
    if (!sf) return 0;
    unsigned n = sf->misses;
    if (reset) sf->misses = 0;
    return n;
}
