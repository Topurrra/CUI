/* Virtual list with rows of any height (cui_vlist_*, cui.h): only the rows in or near the view are built. A row's height
 * is measured from the layout after it is built and kept by the row's key; a row never built counts with an estimate
 * (the mean of the measured rows). The place in the list is an anchor: the row at the top of the view and how far into it
 * the view starts. Rows added or removed above, or rows changing height, move the anchor row's place in the content but
 * not on screen: the layout puts the anchor row back where it was in the same frame (cui__scroll_resolve reads
 * cui_scroll_state.vl_anchor), so there is no frame of guessing and no second frame of correcting.
 *
 * Positions: a height per row (4 bytes) and a key (8 bytes), with sums per chunk of 1024 rows, so a row's place or the
 * row at a place costs at most n/1024 + 1024 additions (100 000 rows: about 1 100). Rows added or removed are found by
 * comparing the keys (common start, common end, a hash table for the middle): O(n) once per change, nothing when the
 * rows are unchanged (cui_vlist_opts.generation).
 *
 * Opt in: nothing else in CUI calls this file, so an app that does not use it does not link it. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")   /* a few dozen rows a frame and sums of at most ~1 100 heights: small over fast (code: 13.1 KB at -O3, 5.1 KB at -Os) */
#endif
#include "cui_internal.h"

#define CUI__VL_CHUNK 1024
#define CUI__VL_SALT 0x7615A11Cu
#define CUI__VL_SLOT 0x7615A110u   /* the lists being built in this frame, per context */

typedef struct cui__vl {
    int n, cap;
    uint64_t *keys;               /* the app's key of each row */
    float *h;                     /* its measured height, or the estimate it was given */
    uint8_t *known;               /* 1: measured */
    double *csum;                 /* the heights of each chunk of CUI__VL_CHUNK rows */
    int nchunk, chunk_cap;
    double msum;                  /* measured heights: their mean is the estimate for new rows */
    int mcount;
    uint32_t gen;
    bool gen_set;
    bool built;                   /* rows [bfirst, blast) were built in the list's latest frame */
    int bfirst, blast;
    /* this frame */
    cui_id id;
    int first, last;
    int anchor_row, anchor_node;  /* anchor_node: node index + 1 of the anchor row, 0: not built */
    float anchor_off, anchor_frac;
    float pad_top, pad_bottom;
    /* a jump asked with cui_vlist_scroll_to */
    bool jump_on, jump_keyed, jump_instant;
    int jump_row, jump_align;
    uint64_t jump_key;
    float jump_offset;
    /* what cui_vlist_get reports */
    int first_visible, last_visible, built_rows;
    bool at_end;
    float y, view_h, total;
} cui__vl;

typedef struct { cui__vl *stack[4]; int depth; } cui__vl_slot;

static void cui__vl_free(cui_ctx *ui, void *data) {
    cui__vl *v = data;
    cui__free(ui, v->keys);
    cui__free(ui, v->h);
    cui__free(ui, v->known);
    cui__free(ui, v->csum);
    v->keys = NULL; v->h = NULL; v->known = NULL; v->csum = NULL;
    v->n = v->cap = v->nchunk = v->chunk_cap = 0;
}

static cui__vl *cui__vl_state(cui_ctx *ui, cui_id id, bool want) {
    cui__vl *v = cui__state_lazy(ui, id ^ CUI__VL_SALT, sizeof(cui__vl), want);
    if (v && !v->id) {
        v->id = id;
        cui_state_on_free(ui, id ^ CUI__VL_SALT, cui__vl_free);
    }
    return v;
}

static cui_id cui__vl_row_id(const cui__vl *v, uint64_t key) { return cui__hash(&key, sizeof key, v->id ^ 0x5EEDu); }

static void cui__vl_sums(cui_ctx *ui, cui__vl *v) {
    int nc = (v->n + CUI__VL_CHUNK - 1) / CUI__VL_CHUNK;
    if (nc > v->chunk_cap) {
        v->chunk_cap = nc + 16;
        v->csum = cui__realloc(ui, v->csum, sizeof(double) * (size_t)v->chunk_cap);
    }
    v->nchunk = nc;
    for (int c = 0; c < nc; c++) {
        double s = 0;
        int e = CUI_MIN(v->n, (c + 1) * CUI__VL_CHUNK);
        for (int i = c * CUI__VL_CHUNK; i < e; i++) s += v->h[i];
        v->csum[c] = s;
    }
}

/* The heights of rows [0, i). */
static double cui__vl_prefix(const cui__vl *v, int i) {
    if (i <= 0) return 0;
    if (i > v->n) i = v->n;
    int c = i / CUI__VL_CHUNK;
    double s = 0;
    for (int k = 0; k < c; k++) s += v->csum[k];
    for (int j = c * CUI__VL_CHUNK; j < i; j++) s += v->h[j];
    return s;
}

/* The row whose span holds y (rows of no height are skipped): 0 above the first, the last below the end. */
static int cui__vl_find(const cui__vl *v, double y) {
    if (v->n <= 0) return 0;
    int c = 0;
    double s = 0;
    while (c < v->nchunk && s + v->csum[c] <= y) { s += v->csum[c]; c++; }
    if (c >= v->nchunk) return v->n - 1;
    int j = c * CUI__VL_CHUNK, e = CUI_MIN(v->n, j + CUI__VL_CHUNK);
    while (j < e - 1 && s + v->h[j] <= y) { s += v->h[j]; j++; }
    return j;
}

static void cui__vl_set_h(cui__vl *v, int i, float h) {
    if (v->known[i]) v->msum += h - v->h[i];
    else { v->known[i] = 1; v->msum += h; v->mcount++; }
    v->csum[i / CUI__VL_CHUNK] += (double)h - v->h[i];
    v->h[i] = h;
}

static float cui__vl_est(const cui__vl *v, float opt) {
    if (opt > 0) return opt;
    return v->mcount > 0 ? (float)(v->msum / v->mcount) : 48.0f;
}

static uint64_t cui__vl_key(const cui_vlist_opts *o, int i) { return o->key ? o->key(o->user, i) : (uint64_t)i; }

static uint32_t cui__vl_hash64(uint64_t k) {
    k ^= k >> 33; k *= 0xFF51AFD7ED558CCDull; k ^= k >> 33; k *= 0xC4CEB9FE1A85EC53ull; k ^= k >> 33;
    return (uint32_t)k;
}

/* The rows changed (count, generation or the keys at the ends): match the new keys to the old ones so measured heights
 * stay with their rows. Returns the new index of old row `track` (-1: gone, then *gone_at is the first new row after
 * the place it had). */
static int cui__vl_reconcile(cui_ctx *ui, cui__vl *v, const cui_vlist_opts *o, int count, float est, int track, int *gone_at) {
    int o_n = v->n;
    uint64_t *nk = count > 0 ? cui__alloc(ui, sizeof(uint64_t) * (size_t)count) : NULL;
    float *nh = count > 0 ? cui__alloc(ui, sizeof(float) * (size_t)count) : NULL;
    uint8_t *nkn = count > 0 ? cui__alloc(ui, (size_t)count) : NULL;
    for (int i = 0; i < count; i++) nk[i] = cui__vl_key(o, i);
    int mn = CUI_MIN(o_n, count);
    int p = 0, s = 0;
    while (p < mn && nk[p] == v->keys[p]) p++;
    while (s < mn - p && nk[count - 1 - s] == v->keys[o_n - 1 - s]) s++;
    for (int i = 0; i < p; i++) { nh[i] = v->h[i]; nkn[i] = v->known[i]; }
    for (int k = 0; k < s; k++) { nh[count - 1 - k] = v->h[o_n - 1 - k]; nkn[count - 1 - k] = v->known[o_n - 1 - k]; }
    int om0 = p, om1 = o_n - s, nm0 = p, nm1 = count - s;   /* the middles that differ: old [om0, om1), new [nm0, nm1) */
    int tracked = -1;
    if (track >= 0 && track < p) tracked = track;
    else if (track >= om1 && track < o_n) tracked = track + (count - o_n);
    if (nm1 > nm0 && om1 > om0) {
        int cap = 16;
        while (cap < (om1 - om0) * 2) cap <<= 1;
        int *tab = cui__alloc(ui, sizeof(int) * (size_t)cap);
        for (int i = 0; i < cap; i++) tab[i] = -1;
        for (int i = om0; i < om1; i++) {
            uint32_t b = cui__vl_hash64(v->keys[i]) & (uint32_t)(cap - 1);
            while (tab[b] >= 0) b = (b + 1) & (uint32_t)(cap - 1);
            tab[b] = i;
        }
        for (int i = nm0; i < nm1; i++) {
            uint32_t b = cui__vl_hash64(nk[i]) & (uint32_t)(cap - 1);
            int hit = -1;
            for (; tab[b] >= 0; b = (b + 1) & (uint32_t)(cap - 1))
                if (v->keys[tab[b]] == nk[i]) { hit = tab[b]; break; }
            if (hit >= 0) { nh[i] = v->h[hit]; nkn[i] = v->known[hit]; if (hit == track) tracked = i; }
            else { nh[i] = est; nkn[i] = 0; }
        }
        cui__free(ui, tab);
    } else {
        for (int i = nm0; i < nm1; i++) { nh[i] = est; nkn[i] = 0; }
    }
    if (tracked < 0) *gone_at = CUI_MIN(nm1, count - 1);
    cui__free(ui, v->keys);
    cui__free(ui, v->h);
    cui__free(ui, v->known);
    v->keys = nk; v->h = nh; v->known = nkn;
    v->n = v->cap = count;
    v->msum = 0; v->mcount = 0;
    for (int i = 0; i < count; i++) if (nkn[i]) { v->msum += nh[i]; v->mcount++; }
    cui__vl_sums(ui, v);
    return tracked;
}

static int cui__vl_index_of(const cui__vl *v, uint64_t key) {
    for (int i = v->n - 1; i >= 0; i--) if (v->keys[i] == key) return i;
    return -1;
}

cui_vlist_range cui_vlist_begin(cui_ctx *ui, const char *id_str, const cui_vlist_opts *o) {
    cui_vlist_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    cui_scroll_state *st = cui_state(ui, id, sizeof *st);
    cui__vl *v = cui__vl_state(ui, id, true);
    int count = CUI_MAX(0, o->count);
    float pad_top = CUI_MAX(0.0f, o->pad_top), pad_bottom = CUI_MAX(0.0f, o->pad_bottom);

    /* 1. the rows built last time have been laid out: their heights are measured. The heights before them did not
     * change, so from here on the list's positions are those of that layout, and st->y is a place in them. */
    if (v->built) {
        for (int i = v->bfirst; i < v->blast && i < v->n; i++) {
            cui_id rid = cui__vl_row_id(v, v->keys[i]);
            if (!cui__has_prev_rect(ui, rid)) continue;
            float h = cui__prev_rect(ui, rid).h;
            if (!v->known[i] || h != v->h[i]) cui__vl_set_h(v, i, h);
        }
    }
    float view_h = st->view_h > 0 ? st->view_h : cui_viewport_size(ui).y;

    /* 2. rows added, removed or replaced: the anchor row keeps its place on screen */
    bool changed;
    if (o->generation) changed = !v->gen_set || o->generation != v->gen || count != v->n;
    else changed = count != v->n || (count > 0 && (cui__vl_key(o, 0) != v->keys[0] || cui__vl_key(o, count - 1) != v->keys[count - 1]));
    if (changed) {
        /* at the end as the latest layout left it (st->unstuck is from before that layout) */
        bool stuck = st->stick && v->n > 0 && (st->pend ? st->pend_y >= st->content_h - st->view_h - 1 : st->ty >= st->content_h - st->view_h - 1);
        float rel = st->ty - st->y;
        int a = v->n > 0 ? cui__vl_find(v, st->y - v->pad_top) : -1;
        double off = a >= 0 ? st->y - v->pad_top - cui__vl_prefix(v, a) : 0;
        int gone_at = 0;
        int na = cui__vl_reconcile(ui, v, o, count, cui__vl_est(v, o->est_height), a, &gone_at);
        if (a >= 0 && na < 0) { na = gone_at; off = 0; }
        double total = pad_top + cui__vl_prefix(v, v->n) + pad_bottom;
        double max_y = CUI_MAX(0.0, total - view_h);
        if (stuck) st->y = (float)max_y;
        else if (na >= 0 && v->n > 0) st->y = (float)CUI_MIN(max_y, CUI_MAX(0.0, pad_top + cui__vl_prefix(v, na) + off));
        st->ty = stuck ? st->y : st->y + rel;
        st->content_h = (float)total;
        v->built = false;
        v->gen = o->generation;
        v->gen_set = true;
    }
    v->pad_top = pad_top;
    v->pad_bottom = pad_bottom;

    /* 3. a jump asked with cui_vlist_scroll_to */
    int jump_anchor = -1;
    double jump_off = 0, jump_frac = 0;
    if (v->jump_on) {
        int r = v->jump_keyed ? cui__vl_index_of(v, v->jump_key) : (v->jump_row >= 0 && v->jump_row < v->n ? v->jump_row : -1);
        if (r < 0) v->jump_on = false;
        else {
            v->jump_key = v->keys[r];
            v->jump_keyed = true;
            double top = pad_top + cui__vl_prefix(v, r), h = v->h[r];
            double total = pad_top + cui__vl_prefix(v, v->n) + pad_bottom, max_y = CUI_MAX(0.0, total - view_h);
            double want = st->y;
            if (v->jump_align == CUI_VLIST_TOP) want = top - v->jump_offset;
            else if (v->jump_align == CUI_VLIST_CENTER) want = top + h * 0.5 - view_h * 0.5 + v->jump_offset;   /* offset: the row higher */
            else if (top < st->y + v->jump_offset) want = top - v->jump_offset;
            else if (top + h > st->y + view_h) want = top + h - view_h;
            want = CUI_MIN(max_y, CUI_MAX(0.0, want));
            st->pend = false;
            if (v->jump_instant) {
                /* the layout places it exactly, with the row's real height (it may never have been built) */
                st->y = st->ty = (float)want;
                jump_anchor = r;
                jump_off = want - top;
                if (v->jump_align == CUI_VLIST_CENTER && want > 0 && want < max_y) { jump_off = -view_h * 0.5 + v->jump_offset; jump_frac = 0.5; }
                v->jump_on = false;
            } else {
                if (fabs(want - st->y) > view_h * 2) st->y = (float)(want + (want > st->y ? -view_h : view_h));   /* far: a short motion */
                st->ty = (float)want;
                /* done once the motion arrived with the row's own height known: then it is exactly there */
                if (v->known[r] && fabsf(st->y - st->ty) < 0.5f) v->jump_on = false;
                else cui_request_redraw(ui);
            }
            st->unstuck = want < max_y - 1;
        }
    }

    /* 4. the scroll area: the wheel, the bar and the motion work as in cui_scroll */
    st->stick = o->stick_to_bottom;
    cui_box b;
    memset(&b, 0, sizeof b);
    b.width = o->width.kind ? o->width : CUI_FILL;
    b.height = o->height.kind && o->height.kind != CUI_SIZE_FIT ? o->height : CUI_FILL;
    cui__scroll_begin_ex(ui, id, &b, false);

    /* 5. where the view is this frame, and the rows to build */
    double total = pad_top + cui__vl_prefix(v, v->n) + pad_bottom;
    double max_y = CUI_MAX(0.0, total - view_h), y;
    bool at_end = false;
    if (st->pend && st->pend_instant) y = CUI_MIN(max_y, (double)CUI_MAX(0.0f, st->pend_y));   /* cui_scroll_set: there in this layout */
    else if (st->pend) y = CUI_MIN(max_y, CUI_MAX(0.0, (double)st->y));                         /* an eased one starts from here */
    else if (st->stick && !st->unstuck) { y = max_y; at_end = true; }
    else y = CUI_MIN(max_y, CUI_MAX(0.0, (double)st->y));
    if (y >= max_y - 2) at_end = true;
    float over = o->overscan > 0 ? o->overscan : 400;
    int first = 0, last = 0;
    if (v->n > 0) {
        first = cui__vl_find(v, y - pad_top - over);
        last = cui__vl_find(v, y - pad_top + view_h + over) + 1;
        v->first_visible = cui__vl_find(v, y - pad_top + 0.25);   /* a row showing less than a quarter point (float y) is the next one's */
        v->last_visible = cui__vl_find(v, y - pad_top + view_h - 0.5);
    } else v->first_visible = v->last_visible = -1;
    v->anchor_row = jump_anchor >= 0 ? jump_anchor : v->first_visible;
    v->anchor_off = (float)(jump_anchor >= 0 ? jump_off : (v->n > 0 ? y - pad_top - cui__vl_prefix(v, v->anchor_row) : 0));
    v->anchor_frac = (float)jump_frac;
    if (jump_anchor >= 0) {   /* the jump's row is built even when the range above does not reach it */
        if (jump_anchor < first) first = jump_anchor;
        if (jump_anchor >= last) last = jump_anchor + 1;
    }
    v->anchor_node = 0;
    v->first = first;
    v->last = last;
    v->at_end = at_end;
    v->y = (float)y;
    v->view_h = view_h;
    v->total = (float)total;
    v->built_rows = last - first;
    double above = pad_top + cui__vl_prefix(v, first);
    if (above > 0) cui__leaf(ui, 0, CUI_FILL, CUI_PX((float)above));
    cui__vl_slot *slot = cui_state(ui, CUI__VL_SLOT, sizeof *slot);
    if (slot->depth < 4) slot->stack[slot->depth] = v;
    slot->depth++;
    cui_vlist_range r = { first, last };
    return r;
}

static cui__vl *cui__vl_top(cui_ctx *ui) {
    cui__vl_slot *slot = cui_state(ui, CUI__VL_SLOT, sizeof *slot);
    return slot->depth > 0 && slot->depth <= 4 ? slot->stack[slot->depth - 1] : NULL;
}

void cui_vlist_row_begin(cui_ctx *ui, int row) {
    cui__vl *v = cui__vl_top(ui);
    cui_id rid = v && row >= 0 && row < v->n ? cui__vl_row_id(v, v->keys[row]) : 0;
    int i = cui__node_new(ui, rid);
    ui->nodes[i].w = CUI_FILL;
    if (v && row == v->anchor_row) v->anchor_node = i + 1;
    cui__open(ui, i);
}

void cui_vlist_row_end(cui_ctx *ui) { cui__close(ui); }

void cui_vlist_end(cui_ctx *ui) {
    cui__vl_slot *slot = cui_state(ui, CUI__VL_SLOT, sizeof *slot);
    cui__vl *v = slot->depth > 0 && slot->depth <= 4 ? slot->stack[slot->depth - 1] : NULL;
    if (slot->depth > 0) slot->depth--;
    if (v) {
        double below = cui__vl_prefix(v, v->n) - cui__vl_prefix(v, v->last) + v->pad_bottom;
        if (below > 0) cui__leaf(ui, 0, CUI_FILL, CUI_PX((float)below));
        cui_scroll_state *st = cui_state(ui, v->id, sizeof *st);
        st->vl_anchor = v->anchor_node;
        st->vl_off = v->anchor_off;
        st->vl_frac = v->anchor_frac;
        v->bfirst = v->first;
        v->blast = v->last;
        v->built = true;
    }
    cui__scroll_end_ex(ui);
}

void cui_vlist_scroll_to(cui_ctx *ui, const char *id, int row, cui_vlist_align align, float offset, bool instant) {
    cui__vl *v = cui__vl_state(ui, cui_make_id(ui, id), true);
    v->jump_on = true;
    v->jump_keyed = false;
    v->jump_row = row;
    v->jump_align = (int)align;
    v->jump_offset = offset;
    v->jump_instant = instant;
    cui_request_redraw(ui);
}

void cui_vlist_scroll_to_end(cui_ctx *ui, const char *id, bool instant) {
    cui__vl *v = cui__vl_state(ui, cui_make_id(ui, id), false);
    if (v) v->jump_on = false;
    cui_scroll_set_bottom(ui, id, instant);
}

void cui_vlist_invalidate(cui_ctx *ui, const char *id) {
    cui__vl *v = cui__vl_state(ui, cui_make_id(ui, id), false);
    if (!v) return;
    memset(v->known, 0, (size_t)v->n);
    v->msum = 0;
    v->mcount = 0;
    cui_request_redraw(ui);
}

cui_vlist_info cui_vlist_get(cui_ctx *ui, const char *id) {
    cui_vlist_info r;
    memset(&r, 0, sizeof r);
    r.first_visible = r.last_visible = -1;
    cui__vl *v = cui__vl_state(ui, cui_make_id(ui, id), false);
    if (!v) return r;
    r.found = true;
    r.count = v->n;
    r.first_visible = v->first_visible;
    r.last_visible = v->last_visible;
    r.first_built = v->first;
    r.last_built = v->last;
    r.at_end = v->at_end;
    const cui_scroll_state *st = cui__state_lazy(ui, v->id, sizeof *st, false);   /* as the latest layout left it */
    r.y = st ? st->y : v->y;
    r.view_h = st && st->view_h > 0 ? st->view_h : v->view_h;
    r.content_h = st && st->content_h > 0 ? st->content_h : v->total;
    r.measured = v->mcount;
    r.jumping = v->jump_on;
    return r;
}

float cui_vlist_row_y(cui_ctx *ui, const char *id, int row) {
    cui__vl *v = cui__vl_state(ui, cui_make_id(ui, id), false);
    if (!v || row < 0 || row > v->n) return -1;
    return (float)(v->pad_top + cui__vl_prefix(v, row));
}
